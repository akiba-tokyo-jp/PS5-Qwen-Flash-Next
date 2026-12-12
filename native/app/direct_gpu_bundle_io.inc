// SPDX-License-Identifier: MIT
// Layer-wide QD=8 zero-copy O_DIRECT preadv scatter-DMA engine for full Q2 expert bundles.
// Reuses the already-admitted read-only O_DIRECT bundle descriptors (part-000..065) and
// the existing 8 MiB (4 x 2 MiB, 16 KiB-aligned) Direct read window without opening extra
// file descriptors or allocating additional PS5 Direct memory.

#include "direct_gpu_bundle_io.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <errno.h>
#include <memory>
#include <mutex>
#include <thread>

#if defined(__unix__) || defined(__APPLE__)
#include <fcntl.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>
using qwen_io_off_t = off_t;
#else
#include <fcntl.h>
#include <sys/types.h>
#ifndef O_DIRECT
#define O_DIRECT 0x00010000
#endif
using qwen_io_off_t = std::int64_t;
struct iovec {
    void * iov_base;
    std::size_t iov_len;
};
extern "C" ssize_t qwen_host_preadv(int fd, const struct iovec * iov, int iovcnt, qwen_io_off_t offset);
#endif

extern "C" int __real_open(const char * path, int flags, ...);
extern "C" int __real_close(int fd);
extern "C" ssize_t __real_pread(int fd, void * buf, std::size_t nbyte, qwen_io_off_t offset);

extern "C" int __wrap_open(const char * path, int flags, ...);
extern "C" int __wrap_close(int fd);
extern "C" ssize_t __wrap_pread(int fd, void * buf, std::size_t nbyte, qwen_io_off_t offset);

namespace {

static std::atomic<int> g_direct_bundle_part_fd_plus1[66]{}; // 0 = unset, otherwise fd + 1
static std::atomic<void *> g_direct_bundle_shared_window{nullptr};
static std::atomic<std::uint64_t> g_direct_bundle_batches{0};
static std::atomic<std::uint64_t> g_direct_bundle_preadv_ok{0};
static std::atomic<std::uint64_t> g_direct_bundle_worker_parallel_ok{0};
static std::atomic<std::uint64_t> g_direct_bundle_fallback{0};
static std::atomic<std::int32_t> g_direct_bundle_first_preadv_errno{0};
// 0 = untested, 1 = preadv works for all slots, 2 = preadv only works on 16K-aligned slots, 3 = preadv rejected
static std::atomic<int> g_direct_bundle_preadv_mode{0};
static std::atomic<bool> g_direct_bundle_bank_ptrs_verified{false};

static inline ssize_t call_preadv_scatter(int fd, const struct iovec * iov, int iovcnt, qwen_io_off_t offset) noexcept {
#if defined(__unix__) || defined(__APPLE__)
    return ::preadv(fd, iov, iovcnt, offset);
#else
    return qwen_host_preadv(fd, iov, iovcnt, offset);
#endif
}

struct VkBufferStructPrefixMirror {
    std::uint64_t vk_buffer_handle;
    std::uint64_t vk_device_memory;
    std::uint32_t memory_property_flags;
    std::uint32_t pad0;
    void * ptr;
    std::size_t size;
};

struct VkBufferContextPrefixMirror {
    std::weak_ptr<void> device_ref;
    std::shared_ptr<VkBufferStructPrefixMirror> dev_buffer;
};

struct GgmlBackendBufferPrefixMirror {
    void * iface_fns[11];
    void * buft;
    void * context;
    std::size_t size;
};

struct VerifiedBankCacheEntry {
    ggml_tensor * tensor = nullptr;
    std::uint8_t * base = nullptr;
    std::size_t avail = 0;
};
static std::array<VerifiedBankCacheEntry, 4> g_verified_direct_banks{};

static std::uint8_t * resolve_vk_direct_bank_base(ggml_tensor * tensor, std::size_t * out_avail_bytes) noexcept {
    if (!tensor || tensor->view_src || tensor->view_offs || !tensor->buffer) {
        return nullptr;
    }
    const auto * raw_buf = reinterpret_cast<const GgmlBackendBufferPrefixMirror *>(tensor->buffer);
    if (!raw_buf->context) {
        return nullptr;
    }
    for (const auto & e : g_verified_direct_banks) {
        if (e.tensor == tensor) {
            if (out_avail_bytes) *out_avail_bytes = e.avail;
            return e.base;
        }
    }
    const char * bname = ggml_backend_buffer_name(tensor->buffer);
    if (!bname || std::strncmp(bname, "Vulkan", 6) != 0) {
        return nullptr;
    }
    const auto * bctx = static_cast<const VkBufferContextPrefixMirror *>(raw_buf->context);
    const auto & lease = bctx->dev_buffer;
    constexpr std::uint32_t kReqFlags = 0x1u | 0x2u | 0x4u; // DeviceLocal | HostVisible | HostCoherent
    if (!lease || !lease->ptr || (lease->memory_property_flags & kReqFlags) != kReqFlags) {
        return nullptr;
    }
    const auto raw_tptr = reinterpret_cast<std::uintptr_t>(tensor->data);
    if (raw_tptr < 0x1000u) return nullptr;
    const std::size_t toff = static_cast<std::size_t>(raw_tptr - 0x1000u);
    const std::size_t tbytes = ggml_nbytes(tensor);
    if (toff >= lease->size || tbytes > lease->size - toff || tbytes < 64u) {
        return nullptr;
    }
    std::uint8_t * candidate = static_cast<std::uint8_t *>(lease->ptr) + toff;

    // Two-pattern bidirectional canary check at the unused sentinel tail slot (g.n_slots * bank->nb[2]).
    const std::size_t canary_off = tbytes - 16u;
    std::uint64_t saved = 0;
    ggml_backend_tensor_get(tensor, &saved, canary_off, sizeof(saved));
    const std::uint64_t c1 = 0x51a7e29bc40d83f1ULL;
    const std::uint64_t c2 = 0xa93e1d640bf752c8ULL;
    ggml_backend_tensor_set(tensor, &c1, canary_off, sizeof(c1));
    std::uint64_t obs1 = 0;
    std::memcpy(&obs1, candidate + canary_off, sizeof(obs1));
    ggml_backend_tensor_set(tensor, &c2, canary_off, sizeof(c2));
    std::uint64_t obs2 = 0;
    std::memcpy(&obs2, candidate + canary_off, sizeof(obs2));
    ggml_backend_tensor_set(tensor, &saved, canary_off, sizeof(saved));

    if (obs1 != c1 || obs2 != c2) {
        return nullptr;
    }
    const std::size_t avail = tbytes;
    for (auto & e : g_verified_direct_banks) {
        if (e.tensor == nullptr) {
            e.tensor = tensor;
            e.base = candidate;
            e.avail = avail;
            break;
        }
    }
    g_direct_bundle_bank_ptrs_verified.store(true, std::memory_order_relaxed);
    if (out_avail_bytes) *out_avail_bytes = avail;
    return candidate;
}

static int parse_full_bundle_part_index(const char * path) noexcept {
    if (!path) return -1;
    if (!std::strstr(path, "qwen-full-bundles-")) return -1;
    const char * p = std::strstr(path, "/part-");
    if (!p) return -1;
    p += 6;
    if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9' || p[2] < '0' || p[2] > '9') return -1;
    if (std::strcmp(p + 3, ".bin") != 0) return -1;
    const int idx = (p[0] - '0') * 100 + (p[1] - '0') * 10 + (p[2] - '0');
    return (idx >= 0 && idx < 66) ? idx : -1;
}

struct DirectBundleJob {
    int fd;
    int slot;
    std::uint64_t file_offset;
    std::uint8_t * dst0;
    std::uint8_t * dst1;
    std::uint8_t * dst2;
};

class DirectGpuBundlePool {
    static constexpr unsigned kWorkers = 8; // Matches PS5 8 physical Zen 2 cores (measured optimum vs QD=4/QD=12)
    static constexpr std::size_t kBundleStride = 1540096;
    static constexpr std::size_t kBundlePayload = 1536000;
    static constexpr std::size_t kGateBytes = 537600;
    static constexpr std::size_t kUpBytes = 537600;
    static constexpr std::size_t kDownBytes = 460800;
    static constexpr std::size_t kLeaseStride = 2u << 20;

    std::mutex mtx_;
    std::condition_variable cv_work_;
    std::condition_variable cv_done_;
    std::array<std::thread, kWorkers> threads_{};
    bool started_ = false;
    bool stop_ = false;

    const DirectBundleJob * jobs_ = nullptr;
    unsigned job_count_ = 0;
    std::uint8_t * window_base_ = nullptr;
    std::atomic<unsigned> cursor_{0};
    std::atomic<unsigned> finished_workers_{0};
    std::atomic<bool> batch_error_{false};
    std::uint64_t epoch_ = 0;

    void worker_loop(unsigned lane) noexcept {
        std::uint64_t seen_epoch = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lk(mtx_);
                cv_work_.wait(lk, [&] { return stop_ || epoch_ != seen_epoch; });
                if (stop_) return;
                seen_epoch = epoch_;
            }

            std::uint8_t * lease = (lane < 4u) ? (window_base_ + static_cast<std::size_t>(lane) * kLeaseStride) : nullptr;
            for (;;) {
                if (!lease && g_direct_bundle_preadv_mode.load(std::memory_order_relaxed) == 3) {
                    break;
                }
                const unsigned idx = cursor_.fetch_add(1, std::memory_order_relaxed);
                if (idx >= job_count_) break;
                if (batch_error_.load(std::memory_order_relaxed)) break;

                const DirectBundleJob & j = jobs_[idx];
                bool done = false;

                const int pmode = g_direct_bundle_preadv_mode.load(std::memory_order_relaxed);
                const bool aligned_16k =
                    ((reinterpret_cast<std::uintptr_t>(j.dst0) & 16383u) == 0u) &&
                    ((reinterpret_cast<std::uintptr_t>(j.dst1) & 16383u) == 0u) &&
                    ((reinterpret_cast<std::uintptr_t>(j.dst2) & 16383u) == 0u);
                if (pmode == 0 || pmode == 1 || (pmode == 2 && aligned_16k)) {
                    struct iovec iov[3];
                    iov[0].iov_base = j.dst0;
                    iov[0].iov_len = kGateBytes;
                    iov[1].iov_base = j.dst1;
                    iov[1].iov_len = kUpBytes;
                    iov[2].iov_base = j.dst2;
                    iov[2].iov_len = kDownBytes;
                    const ssize_t got_v = call_preadv_scatter(j.fd, iov, 3, static_cast<qwen_io_off_t>(j.file_offset));
                    if (got_v == static_cast<ssize_t>(kBundlePayload)) {
                        if (pmode == 0 && !aligned_16k) {
                            g_direct_bundle_preadv_mode.store(1, std::memory_order_relaxed);
                        }
                        g_direct_bundle_preadv_ok.fetch_add(1, std::memory_order_relaxed);
                        done = true;
                    } else {
                        const int err = errno;
                        std::int32_t expected_err = 0;
                        g_direct_bundle_first_preadv_errno.compare_exchange_strong(expected_err, err ? err : -1);
                        if (aligned_16k) {
                            g_direct_bundle_preadv_mode.store(3, std::memory_order_relaxed);
                        } else if (pmode == 0) {
                            g_direct_bundle_preadv_mode.store(2, std::memory_order_relaxed);
                        }
                    }
                }

                if (!done) {
                    if (!lease) {
                        batch_error_.store(true, std::memory_order_relaxed);
                        break;
                    }
                    const ssize_t got = __real_pread(j.fd, lease, kBundleStride, static_cast<qwen_io_off_t>(j.file_offset));
                    if (got != static_cast<ssize_t>(kBundleStride)) {
                        batch_error_.store(true, std::memory_order_relaxed);
                        break;
                    }
                    std::memcpy(j.dst0, lease, kGateBytes);
                    std::memcpy(j.dst1, lease + kGateBytes, kUpBytes);
                    std::memcpy(j.dst2, lease + kGateBytes + kUpBytes, kDownBytes);
                    g_direct_bundle_worker_parallel_ok.fetch_add(1, std::memory_order_relaxed);
                }
            }

            if (finished_workers_.fetch_add(1, std::memory_order_acq_rel) + 1 == kWorkers) {
                std::lock_guard<std::mutex> lk(mtx_);
                cv_done_.notify_one();
            }
        }
    }

    void ensure_started() {
        if (started_) return;
        for (unsigned i = 0; i < kWorkers; ++i) {
            threads_[i] = std::thread([this, i] { worker_loop(i); });
        }
        started_ = true;
    }

public:
    DirectGpuBundlePool() = default;
    ~DirectGpuBundlePool() {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (!started_) return;
            stop_ = true;
        }
        cv_work_.notify_all();
        for (auto & t : threads_) {
            if (t.joinable()) t.join();
        }
    }

    bool execute_batch(const DirectBundleJob * jobs, unsigned count, std::uint8_t * shared_window) {
        if (!jobs || count == 0 || !shared_window) return false;
        if (count == 1) {
            const DirectBundleJob & j = jobs[0];
            const int pmode = g_direct_bundle_preadv_mode.load(std::memory_order_relaxed);
            const bool aligned_16k =
                ((reinterpret_cast<std::uintptr_t>(j.dst0) & 16383u) == 0u) &&
                ((reinterpret_cast<std::uintptr_t>(j.dst1) & 16383u) == 0u) &&
                ((reinterpret_cast<std::uintptr_t>(j.dst2) & 16383u) == 0u);
            if (pmode == 0 || pmode == 1 || (pmode == 2 && aligned_16k)) {
                struct iovec iov[3] = {
                    { j.dst0, kGateBytes },
                    { j.dst1, kUpBytes },
                    { j.dst2, kDownBytes },
                };
                const ssize_t got_v = call_preadv_scatter(j.fd, iov, 3, static_cast<qwen_io_off_t>(j.file_offset));
                if (got_v == static_cast<ssize_t>(kBundlePayload)) {
                    if (pmode == 0 && !aligned_16k) {
                        g_direct_bundle_preadv_mode.store(1, std::memory_order_relaxed);
                    }
                    g_direct_bundle_preadv_ok.fetch_add(1, std::memory_order_relaxed);
                    g_direct_bundle_batches.fetch_add(1, std::memory_order_relaxed);
                    return true;
                }
                const int err = errno;
                std::int32_t expected_err = 0;
                g_direct_bundle_first_preadv_errno.compare_exchange_strong(expected_err, err ? err : -1);
                if (aligned_16k) g_direct_bundle_preadv_mode.store(3, std::memory_order_relaxed);
                else if (pmode == 0) g_direct_bundle_preadv_mode.store(2, std::memory_order_relaxed);
            }
            const ssize_t got = __real_pread(j.fd, shared_window, kBundleStride, static_cast<qwen_io_off_t>(j.file_offset));
            if (got != static_cast<ssize_t>(kBundleStride)) return false;
            std::memcpy(j.dst0, shared_window, kGateBytes);
            std::memcpy(j.dst1, shared_window + kGateBytes, kUpBytes);
            std::memcpy(j.dst2, shared_window + kGateBytes + kUpBytes, kDownBytes);
            g_direct_bundle_worker_parallel_ok.fetch_add(1, std::memory_order_relaxed);
            g_direct_bundle_batches.fetch_add(1, std::memory_order_relaxed);
            return true;
        }

        std::unique_lock<std::mutex> lk(mtx_);
        ensure_started();
        jobs_ = jobs;
        job_count_ = count;
        window_base_ = shared_window;
        cursor_.store(0, std::memory_order_relaxed);
        finished_workers_.store(0, std::memory_order_relaxed);
        batch_error_.store(false, std::memory_order_relaxed);
        ++epoch_;
        lk.unlock();

        cv_work_.notify_all();

        lk.lock();
        cv_done_.wait(lk, [&] { return finished_workers_.load(std::memory_order_acquire) == kWorkers; });
        const bool ok = !batch_error_.load(std::memory_order_relaxed);
        jobs_ = nullptr;
        job_count_ = 0;
        lk.unlock();

        if (ok) {
            g_direct_bundle_batches.fetch_add(1, std::memory_order_relaxed);
        }
        return ok;
    }
};

static DirectGpuBundlePool g_direct_bundle_pool;

} // namespace

extern "C" int __wrap_open(const char * path, int flags, ...) {
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = static_cast<mode_t>(va_arg(ap, int));
        va_end(ap);
    }
    const int fd = __real_open(path, flags, mode);
    if (fd >= 0) {
        const int part = parse_full_bundle_part_index(path);
        // Keep only the first persistent O_DIRECT descriptor (admit_throughput_bundles
        // temporarily opens and closes a second descriptor to verify named inode identity).
        if (part >= 0 && (flags & O_DIRECT)) {
            int expected = 0;
            g_direct_bundle_part_fd_plus1[part].compare_exchange_strong(expected, fd + 1, std::memory_order_acq_rel);
        }
    }
    return fd;
}

extern "C" int __wrap_close(int fd) {
    if (fd >= 0) {
        for (int i = 0; i < 66; ++i) {
            int expected = fd + 1;
            g_direct_bundle_part_fd_plus1[i].compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
        }
    }
    return __real_close(fd);
}

extern "C" ssize_t __wrap_pread(int fd, void * buf, std::size_t nbyte, qwen_io_off_t offset) {
    if (g_direct_bundle_shared_window.load(std::memory_order_relaxed) == nullptr &&
        buf != nullptr && nbyte == 16384u && fd >= 0 &&
        (reinterpret_cast<std::uintptr_t>(buf) & 16383u) == 0u) {
        const int p0_plus1 = g_direct_bundle_part_fd_plus1[0].load(std::memory_order_acquire);
        if (p0_plus1 > 0 && fd == p0_plus1 - 1) {
            void * expected = nullptr;
            g_direct_bundle_shared_window.compare_exchange_strong(expected, buf, std::memory_order_acq_rel);
        }
    }
    return __real_pread(fd, buf, nbyte, offset);
}

extern "C" void qwen_direct_bundle_io_stats(QwenDirectBundleIoStats * out) {
    if (!out) return;
    out->batches = g_direct_bundle_batches.load(std::memory_order_relaxed);
    out->preadv_zero_copy_bundles = g_direct_bundle_preadv_ok.load(std::memory_order_relaxed);
    out->worker_parallel_bundles = g_direct_bundle_worker_parallel_ok.load(std::memory_order_relaxed);
    out->fallback_bundles = g_direct_bundle_fallback.load(std::memory_order_relaxed);
    out->first_preadv_errno = g_direct_bundle_first_preadv_errno.load(std::memory_order_relaxed);
    std::uint32_t fds = 0;
    for (int i = 0; i < 66; ++i) {
        if (g_direct_bundle_part_fd_plus1[i].load(std::memory_order_relaxed) > 0) ++fds;
    }
    out->captured_fds = fds;
    out->has_shared_window = (g_direct_bundle_shared_window.load(std::memory_order_relaxed) != nullptr);
    out->bank_ptrs_verified = g_direct_bundle_bank_ptrs_verified.load(std::memory_order_relaxed);
}
