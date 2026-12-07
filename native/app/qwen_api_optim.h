// SPDX-License-Identifier: MIT
#pragma once

#include "llama.h"
#include "llama-batch.h"
#include "llama_engine.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(__PROSPERO__) || defined(__ORBIS__) || __has_include(<ps5platform/kernel.h>)
#define QWEN_API_HAS_PS5_DIRECT_MEMORY 1
#include <ps5platform/kernel.h>
#else
#define QWEN_API_HAS_PS5_DIRECT_MEMORY 0
#endif

namespace qwen_api_opt {

inline std::atomic<bool> in_prefill{false};

struct PrefillGuard {
    PrefillGuard() { in_prefill.store(true, std::memory_order_relaxed); }
    ~PrefillGuard() { in_prefill.store(false, std::memory_order_relaxed); }
};

inline std::uint64_t query_available_direct_bytes() noexcept {
#if QWEN_API_HAS_PS5_DIRECT_MEMORY
    const auto pool = sceKernelGetDirectMemorySize();
    std::int64_t start = -1;
    std::size_t avail = 0;
    return (pool > 0 && sceKernelAvailableDirectMemorySize(
        0, pool, PS5_KERNEL_DIRECT_ALIGNMENT, &start, &avail) == 0) ? avail : 0u;
#else
    return 0u;
#endif
}

inline std::uint64_t query_available_flexible_bytes() noexcept {
#if QWEN_API_HAS_PS5_DIRECT_MEMORY
    std::size_t avail = 0;
    return sceKernelAvailableFlexibleMemorySize(&avail) == 0 ? avail : 0u;
#else
    return 0u;
#endif
}

class DirectBuffer {
#if QWEN_API_HAS_PS5_DIRECT_MEMORY
    std::uint8_t * ptr_ = nullptr;
    std::int64_t phys_ = -1;
    std::size_t capacity_ = 0;
#else
    std::vector<std::uint8_t> host_storage_;
#endif
public:
    DirectBuffer() = default;
    ~DirectBuffer() { reset(); }
    DirectBuffer(const DirectBuffer &) = delete;
    DirectBuffer & operator=(const DirectBuffer &) = delete;

    void reset() noexcept {
#if QWEN_API_HAS_PS5_DIRECT_MEMORY
        if (ptr_ && capacity_) {
            (void)sceKernelMunmap(ptr_, capacity_);
        }
        if (phys_ >= 0 && capacity_) {
            (void)sceKernelReleaseDirectMemory(phys_, capacity_);
        }
        ptr_ = nullptr;
        phys_ = -1;
        capacity_ = 0;
#else
        std::vector<std::uint8_t>().swap(host_storage_);
#endif
    }

    bool ensure(std::size_t needed, std::size_t min_direct_reserve = (384u << 20)) noexcept {
        if (needed == 0) return false;
        constexpr std::size_t kGran = 2u << 20;
        if (needed > std::numeric_limits<std::size_t>::max() - kGran) return false;
        const std::size_t aligned = ((needed + kGran - 1) / kGran) * kGran;
#if QWEN_API_HAS_PS5_DIRECT_MEMORY
        if (ptr_ && needed <= capacity_) return true;
        const std::int64_t pool = sceKernelGetDirectMemorySize();
        if (pool <= 0) return false;
        std::int64_t avail_start = -1;
        std::size_t avail = 0;
        if (sceKernelAvailableDirectMemorySize(0, pool, PS5_KERNEL_DIRECT_ALIGNMENT, &avail_start, &avail) < 0) {
            return false;
        }
        if (avail + capacity_ < aligned + min_direct_reserve) return false;
        reset();
        std::int64_t phys = -1;
        if (sceKernelAllocateDirectMemory(0, pool, aligned, PS5_KERNEL_DIRECT_ALIGNMENT,
                                          PS5_KERNEL_DIRECT_TYPE_CPU, &phys) != 0 || phys < 0) {
            return false;
        }
        void * addr = nullptr;
        if (sceKernelMapDirectMemory(&addr, aligned,
                                     PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE,
                                     0, phys, PS5_KERNEL_DIRECT_ALIGNMENT) != 0 || !addr) {
            (void)sceKernelReleaseDirectMemory(phys, aligned);
            return false;
        }
        ptr_ = static_cast<std::uint8_t *>(addr);
        phys_ = phys;
        capacity_ = aligned;
        return true;
#else
        (void)min_direct_reserve;
        if (needed <= host_storage_.size()) return true;
        try {
            host_storage_.resize(aligned);
            return true;
        } catch (...) {
            reset();
            return false;
        }
#endif
    }

    std::uint8_t * data() noexcept {
#if QWEN_API_HAS_PS5_DIRECT_MEMORY
        return ptr_;
#else
        return host_storage_.empty() ? nullptr : host_storage_.data();
#endif
    }

    const std::uint8_t * data() const noexcept {
#if QWEN_API_HAS_PS5_DIRECT_MEMORY
        return ptr_;
#else
        return host_storage_.empty() ? nullptr : host_storage_.data();
#endif
    }

    std::size_t capacity() const noexcept {
#if QWEN_API_HAS_PS5_DIRECT_MEMORY
        return capacity_;
#else
        return host_storage_.size();
#endif
    }
};

struct PrefixSlot {
    bool valid = false;
    bool has_logits = false;
    std::vector<llama_token> tokens;
    DirectBuffer state_buf;
    std::size_t state_size = 0;
    DirectBuffer logits_buf;
    std::size_t logits_count = 0;
    llama_pos min_pos = -1;
    llama_pos max_pos = -1;

    void invalidate() noexcept {
        valid = false;
        has_logits = false;
        tokens.clear();
        state_size = 0;
        logits_count = 0;
        min_pos = -1;
        max_pos = -1;
    }

    void clear_all() noexcept {
        invalidate();
        state_buf.reset();
        logits_buf.reset();
    }
};

struct PrefixCacheStats {
    std::uint64_t exact_hits = 0;
    std::uint64_t partial_hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t captures = 0;
    std::uint64_t total_reused_tokens = 0;
    std::uint32_t last_reused_tokens = 0;
    std::uint32_t last_hit_kind = 0; // 0=miss, 1=shared_prefix, 2=exact
    double last_restore_ms = 0.0;
    double last_capture_ms = 0.0;
};

} // namespace qwen_api_opt

#ifndef QWEN_API_OPTIM_NO_WRAP
extern "C" int32_t __real_llama_process(llama_context *, llama_process_type, llama_batch_ext *);

extern "C" int32_t __wrap_llama_process(llama_context * ctx, llama_process_type type, llama_batch_ext * batch) {
    if (type != LLAMA_PROCESS_TYPE_DECODE || !qwen_api_opt::in_prefill.load(std::memory_order_relaxed) ||
        !batch || batch->tokens.size() <= 1) {
        return __real_llama_process(ctx, type, batch);
    }
    const std::size_t count = batch->tokens.size();
    for (std::size_t i = 0; i < count; ++i) {
        if (!llama_batch_ext_set_output_logits(batch, int32_t(i), i + 1 == count)) {
            throw std::runtime_error("Prefill output selection failed");
        }
    }
    const auto restore = [&]() {
        for (std::size_t i = 0; i < count; ++i) {
            (void)llama_batch_ext_set_output_logits(batch, int32_t(i), true);
        }
    };
    int32_t rc = 0;
    try {
        rc = __real_llama_process(ctx, type, batch);
    } catch (...) {
        restore();
        throw;
    }
    restore();
    return rc;
}
#endif

namespace qwen_app {

struct PrefixCacheHelper {
    qwen_api_opt::PrefixSlot prefix_slot;
    qwen_api_opt::PrefixSlot full_slot;
    qwen_api_opt::PrefixCacheStats stats;
    std::vector<llama_token> tmp_prefix_tokens;

    void clear() noexcept {
        prefix_slot.clear_all();
        full_slot.clear_all();
        stats = {};
    }

    std::uint64_t direct_mapped_bytes() const noexcept {
        return prefix_slot.state_buf.capacity() + prefix_slot.logits_buf.capacity() +
               full_slot.state_buf.capacity() + full_slot.logits_buf.capacity();
    }

    std::size_t compute_snap_pos(const LlamaEngine & engine, const std::string & rendered_prefix) {
        if (rendered_prefix.empty() || rendered_prefix.size() > std::size_t(std::numeric_limits<int>::max())) {
            return 0;
        }
        const int len = static_cast<int>(rendered_prefix.size());
        const int rc = llama_tokenize(engine.vocabulary_, rendered_prefix.data(), len, nullptr, 0, true, true);
        if (rc >= 0 || rc == std::numeric_limits<int>::min()) return 0;
        const std::size_t need = std::size_t(-rc);
        if (need == 0) return 0;
        tmp_prefix_tokens.resize(need);
        const int n = llama_tokenize(engine.vocabulary_, rendered_prefix.data(), len,
                                     tmp_prefix_tokens.data(), int(tmp_prefix_tokens.size()), true, true);
        if (n <= 0) return 0;
        tmp_prefix_tokens.resize(std::size_t(n));
        const std::size_t lim = std::min(tmp_prefix_tokens.size(), engine.prompt_.size());
        std::size_t common = 0;
        while (common < lim && tmp_prefix_tokens[common] == engine.prompt_[common]) ++common;
        if (common >= engine.prompt_.size()) {
            common = engine.prompt_.size() > 1 ? engine.prompt_.size() - 1 : 0;
        }
        const std::size_t chunk = std::max<std::size_t>(1, engine.prefill_tokens_);
        if (common >= chunk) {
            const std::size_t snapped = (common / chunk) * chunk;
            return (snapped > 0 && snapped < engine.prompt_.size()) ? snapped : 0;
        }
        return 0;
    }

    bool capture_slot(LlamaEngine & engine, qwen_api_opt::PrefixSlot & slot, std::size_t pos_len, bool save_logits) {
        const auto t0 = ProfileClock::now();
        slot.valid = false;
        slot.has_logits = false;
        slot.logits_count = 0;
        if (pos_len == 0 || pos_len > engine.prompt_.size()) {
            slot.invalidate();
            return false;
        }
        const std::size_t sz = llama_state_seq_get_size_ext(engine.context_, 0, LLAMA_STATE_SEQ_FLAGS_NONE);
        if (sz == 0 || !slot.state_buf.ensure(sz)) {
            slot.invalidate();
            return false;
        }
        if (save_logits) {
            const int vocab_i = llama_vocab_n_tokens(engine.vocabulary_);
            const float * lg = engine.effective_logits();
            if (vocab_i <= 0 || !lg) {
                slot.invalidate();
                return false;
            }
            const std::size_t lg_bytes = std::size_t(vocab_i) * sizeof(float);
            if (!slot.logits_buf.ensure(lg_bytes)) {
                slot.invalidate();
                return false;
            }
            for (int i = 0; i < vocab_i; ++i) {
                if (!std::isfinite(lg[i])) {
                    slot.invalidate();
                    return false;
                }
            }
            std::memcpy(slot.logits_buf.data(), lg, lg_bytes);
            slot.logits_count = std::size_t(vocab_i);
            slot.has_logits = true;
        } else {
            slot.has_logits = false;
            slot.logits_count = 0;
        }
        const auto mem = llama_get_memory(engine.context_);
        const llama_pos pmin = llama_memory_seq_pos_min(mem, 0);
        const llama_pos pmax = llama_memory_seq_pos_max(mem, 0);
        if (pmin < 0 || pmax < pmin || pmax != llama_pos(pos_len - 1)) {
            slot.invalidate();
            return false;
        }
        const std::size_t got = llama_state_seq_get_data_ext(
            engine.context_, slot.state_buf.data(), sz, 0, LLAMA_STATE_SEQ_FLAGS_NONE);
        llama_synchronize(engine.context_);
        if (engine.gpu_checkpoint_) engine.gpu_checkpoint_();
        engine.guard();
        if (got != sz) {
            slot.invalidate();
            return false;
        }
        slot.state_size = sz;
        slot.min_pos = pmin;
        slot.max_pos = pmax;
        slot.tokens.assign(engine.prompt_.begin(), engine.prompt_.begin() + pos_len);
        slot.valid = true;
        ++stats.captures;
        stats.last_capture_ms += double(profile_elapsed_ns(t0)) / 1e6;
        return true;
    }

    bool restore_slot(LlamaEngine & engine, qwen_api_opt::PrefixSlot & slot) {
        const auto t0 = ProfileClock::now();
        if (!slot.valid || slot.tokens.empty() || slot.state_size == 0 || !slot.state_buf.data()) {
            return false;
        }
        const auto mem = llama_get_memory(engine.context_);
        llama_memory_clear(mem, true);
        llama_sampler_reset(engine.sampler_);
        const std::size_t got = llama_state_seq_set_data_ext(
            engine.context_, slot.state_buf.data(), slot.state_size, 0, LLAMA_STATE_SEQ_FLAGS_NONE);
        llama_synchronize(engine.context_);
        if (engine.gpu_checkpoint_) engine.gpu_checkpoint_();
        engine.guard();
        if (got != slot.state_size ||
            llama_memory_seq_pos_min(mem, 0) != slot.min_pos ||
            llama_memory_seq_pos_max(mem, 0) != slot.max_pos) {
            slot.invalidate();
            llama_memory_clear(mem, true);
            llama_sampler_reset(engine.sampler_);
            return false;
        }
        stats.last_restore_ms = double(profile_elapsed_ns(t0)) / 1e6;
        return true;
    }

    void prefill_cached(LlamaEngine & engine, std::uint32_t context_tokens, const std::string & rendered_prefix) {
        engine.require_healthy();
        if (engine.speculative_stats_.enabled && (engine.ready_ || engine.speculative_bonus_ready_)) {
            throw std::invalid_argument("A speculative request cannot prefill again before cleanup");
        }
        if (engine.prompt_.empty() || engine.prompt_.size() >= context_tokens || context_tokens > llama_n_ctx(engine.context_)) {
            throw std::invalid_argument("Invalid context admission");
        }
        struct ScopedGpuBoundary {
            void (*complete_)();
            void (*retain_)();
            bool completed_ = false;
            ScopedGpuBoundary(void (*b)(), void (*c)(), void (*r)()) : complete_(c), retain_(r) {
                if (b) b();
            }
            void complete() {
                if (complete_) complete_();
                completed_ = true;
            }
            ~ScopedGpuBoundary() {
                if (!completed_ && retain_) retain_();
            }
        };
        try {
            engine.guard();
            ScopedGpuBoundary boundary(engine.gpu_begin_, engine.gpu_complete_, engine.gpu_retain_);
            engine.stage("inference_before_prefill");
            stats.last_restore_ms = 0.0;
            stats.last_capture_ms = 0.0;

            const std::size_t prompt_len = engine.prompt_.size();
            const std::size_t snap_pos = compute_snap_pos(engine, rendered_prefix);

            // 1. Check exact full-prompt match first
            qwen_api_opt::PrefixSlot * exact_cand = nullptr;
            if (full_slot.valid && full_slot.has_logits && full_slot.tokens == engine.prompt_) {
                exact_cand = &full_slot;
            } else if (prefix_slot.valid && prefix_slot.has_logits && prefix_slot.tokens == engine.prompt_) {
                exact_cand = &prefix_slot;
            }
            if (exact_cand) {
                const std::size_t vocab_n = std::size_t(llama_vocab_n_tokens(engine.vocabulary_));
                if (exact_cand->logits_count == vocab_n && restore_slot(engine, *exact_cand)) {
                    const float * saved_lg = reinterpret_cast<const float *>(exact_cand->logits_buf.data());
                    engine.restored_logits_.assign(saved_lg, saved_lg + vocab_n);
                    engine.restored_logits_active_ = true;
                    engine.position_ = llama_pos(prompt_len);
                    engine.pending_ = LLAMA_TOKEN_NULL;
                    engine.ready_ = true;
                    ++stats.exact_hits;
                    stats.total_reused_tokens += prompt_len;
                    stats.last_reused_tokens = std::uint32_t(prompt_len);
                    stats.last_hit_kind = 2;
                    boundary.complete();
                    engine.stage("inference_exact_prefix_prefill_restored_completed");
                    return;
                }
            }

            // 2. Check longest proper shared-prefix match (< prompt_len)
            qwen_api_opt::PrefixSlot * part_cand = nullptr;
            for (qwen_api_opt::PrefixSlot * cand : {&prefix_slot, &full_slot}) {
                if (cand->valid && !cand->tokens.empty() && cand->tokens.size() < prompt_len) {
                    if (std::equal(cand->tokens.begin(), cand->tokens.end(), engine.prompt_.begin())) {
                        if (!part_cand || cand->tokens.size() > part_cand->tokens.size()) {
                            part_cand = cand;
                        }
                    }
                }
            }

            bool restored_partial = false;
            if (part_cand && restore_slot(engine, *part_cand)) {
                const std::size_t reused_len = part_cand->tokens.size();
                engine.restored_logits_active_ = false;
                engine.position_ = llama_pos(reused_len);
                engine.pending_ = LLAMA_TOKEN_NULL;
                engine.ready_ = false;
                ++stats.partial_hits;
                stats.total_reused_tokens += reused_len;
                stats.last_reused_tokens = std::uint32_t(reused_len);
                stats.last_hit_kind = 1;
                restored_partial = true;
                engine.stage("inference_common_prefix_restored_completed");
            }

            if (!restored_partial) {
                llama_memory_clear(llama_get_memory(engine.context_), true);
                llama_sampler_reset(engine.sampler_);
                engine.restored_logits_active_ = false;
                engine.position_ = 0;
                engine.pending_ = LLAMA_TOKEN_NULL;
                engine.ready_ = false;
                ++stats.misses;
                stats.last_reused_tokens = 0;
                stats.last_hit_kind = 0;
            }

            bool want_prefix_capture = (snap_pos > std::size_t(engine.position_) && snap_pos < prompt_len);
            if (want_prefix_capture && prefix_slot.valid && prefix_slot.tokens.size() == snap_pos &&
                std::equal(prefix_slot.tokens.begin(), prefix_slot.tokens.end(), engine.prompt_.begin())) {
                want_prefix_capture = false;
            }

            engine.inside_prefill_ = true;
            for (std::size_t i = std::size_t(engine.position_); i < prompt_len;) {
                std::size_t step_limit = prompt_len - i;
                if (want_prefix_capture && i < snap_pos && i + step_limit > snap_pos) {
                    step_limit = snap_pos - i;
                }
                const auto count = std::uint32_t(std::min<std::size_t>(engine.prefill_tokens_, step_limit));
                {
                    qwen_api_opt::PrefillGuard pg;
                    engine.process_batch(engine.prompt_.data() + i, count, engine.position_);
                }
                engine.position_ += count;
                i += count;
                if (want_prefix_capture && std::size_t(engine.position_) == snap_pos) {
                    (void)capture_slot(engine, prefix_slot, snap_pos, false);
                    want_prefix_capture = false;
                    engine.stage("inference_common_prefix_capture_completed");
                }
            }
            engine.inside_prefill_ = false;

            (void)capture_slot(engine, full_slot, prompt_len, true);
            boundary.complete();
            engine.ready_ = true;
            engine.stage("inference_prefill_completed");
        } catch (...) {
            engine.inside_prefill_ = false;
            engine.failed_ = true;
            throw;
        }
    }
};

} // namespace qwen_app
