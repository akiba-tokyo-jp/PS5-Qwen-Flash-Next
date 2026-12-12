// SPDX-License-Identifier: MIT
#pragma once
#include "direct_gpu_bundle_io.h"
#include "ple_precast_fusion.h"
#include "vk_prefill_pipeline.h"

#include "llama.h"
#include "llama-batch.h"
#include "llama_engine.h"

#include <algorithm>
#include <array>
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
    std::uint8_t * ser_ptr_ = nullptr;
    explicit PrefillGuard(std::size_t batch_tokens = 0) noexcept {
        in_prefill.store(true, std::memory_order_relaxed);
        if (batch_tokens >= 4) {
            if (auto * p = qwen_app::g_vk_serialize_submissions_ptr.load(std::memory_order_acquire)) {
                if (*p == 1u) {
                    *p = 0u;
                    ser_ptr_ = p;
                    qwen_app::g_vk_prefill_pipelined_batches.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
    }
    ~PrefillGuard() {
        if (ser_ptr_) *ser_ptr_ = 1u;
        in_prefill.store(false, std::memory_order_relaxed);
    }
    PrefillGuard(const PrefillGuard &) = delete;
    PrefillGuard & operator=(const PrefillGuard &) = delete;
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

    bool ensure(std::size_t needed, std::size_t min_direct_reserve = (1024u << 20)) noexcept {
        if (needed == 0) return false;
        const std::size_t target = (needed > (64u << 20)) ? std::max<std::size_t>(needed, 168u << 20) : needed;
        const std::size_t gran = (needed > (64u << 20)) ? (16u << 20) : (2u << 20);
        if (target > std::numeric_limits<std::size_t>::max() - gran) return false;
        const std::size_t aligned = ((target + gran - 1) / gran) * gran;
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
    bool canonical_32 = false;
    std::uint8_t kind = 0; // 1=shared_prefix, 2=full_prompt, 3=turn_end
    std::uint64_t last_used = 0;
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
        canonical_32 = false;
        kind = 0;
        last_used = 0;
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
    std::uint64_t turn_end_captures = 0;
    std::uint64_t turn_end_hits = 0;
    std::uint64_t total_reused_tokens = 0;
    std::uint32_t last_reused_tokens = 0;
    std::uint32_t last_hit_kind = 0; // 0=miss, 1=shared_prefix, 2=exact, 3=turn_end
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
    static constexpr std::size_t kMaxSlots = 6;
    static constexpr std::size_t kMinDirectReserveBytes = (1024u << 20);
    static constexpr std::size_t kMinSnapPrefixTokens = 32;
    static constexpr std::size_t kMinSnapAdvanceTokens = 16;
    static constexpr std::size_t kKpoolCompressRatio = 4;

    static constexpr bool is_kpool_aligned(std::size_t pos_len) noexcept {
        return pos_len > 0 && (pos_len % kKpoolCompressRatio) == 0;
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

    std::array<qwen_api_opt::PrefixSlot, kMaxSlots> slots_{};
    std::uint64_t lru_tick_ = 0;
    qwen_api_opt::PrefixCacheStats stats{};
    std::vector<llama_token> tmp_prefix_tokens;
    std::vector<llama_token> tmp_turn_tokens;
    int active_full_idx_ = -1;
    int active_turn_idx_ = -1;

    void clear() noexcept {
        for (auto & s : slots_) s.clear_all();
        lru_tick_ = 0;
        stats = {};
        active_full_idx_ = -1;
        active_turn_idx_ = -1;
    }

    std::uint64_t direct_mapped_bytes() const noexcept {
        std::uint64_t total = 0;
        for (const auto & s : slots_) {
            total += s.state_buf.capacity() + s.logits_buf.capacity();
        }
        return total;
    }

    std::size_t valid_slot_count() const noexcept {
        std::size_t n = 0;
        for (const auto & s : slots_) {
            if (s.valid) ++n;
        }
        return n;
    }

    std::size_t latest_slot_tokens_of_kind(std::uint8_t kind) const noexcept {
        const qwen_api_opt::PrefixSlot * best = nullptr;
        for (const auto & s : slots_) {
            if (s.valid && s.kind == kind) {
                if (!best || s.last_used > best->last_used) best = &s;
            }
        }
        return best ? best->tokens.size() : 0u;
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
        return (common >= kMinSnapPrefixTokens && common < engine.prompt_.size()) ? common : 0;
    }

    bool capture_into_slot(LlamaEngine & engine, qwen_api_opt::PrefixSlot & slot,
                           const llama_token * tok_ptr, std::size_t pos_len,
                           bool save_logits, std::uint8_t kind, bool canonical_32 = false) {
        const auto t0 = ProfileClock::now();
        if (!tok_ptr || pos_len == 0) {
            return false;
        }
        const std::size_t sz = llama_state_seq_get_size_ext(engine.context_, 0, LLAMA_STATE_SEQ_FLAGS_NONE);
        if (sz == 0) {
            return false;
        }
        slot.valid = false;
        slot.has_logits = false;
        slot.canonical_32 = false;
        slot.logits_count = 0;
        if (!slot.state_buf.ensure(sz, kMinDirectReserveBytes)) {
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
            if (!slot.logits_buf.ensure(lg_bytes, kMinDirectReserveBytes)) {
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
        slot.tokens.assign(tok_ptr, tok_ptr + pos_len);
        slot.canonical_32 = canonical_32;
        slot.kind = kind;
        slot.last_used = ++lru_tick_;
        slot.valid = true;
        ++stats.captures;
        if (kind == 3) ++stats.turn_end_captures;
        stats.last_capture_ms += double(profile_elapsed_ns(t0)) / 1e6;
        return true;
    }

    int upsert_slot(LlamaEngine & engine, const llama_token * tok_ptr, std::size_t pos_len,
                    bool save_logits, std::uint8_t kind, bool canonical_32 = false,
                    int avoid_idx = -1, int avoid_idx2 = -1, bool allow_evict_canonical = true) {
        if (!tok_ptr || pos_len == 0) return -1;

        for (std::size_t i = 0; i < kMaxSlots; ++i) {
            auto & s = slots_[i];
            if (s.valid && s.tokens.size() == pos_len &&
                std::equal(s.tokens.begin(), s.tokens.end(), tok_ptr)) {
                if ((!save_logits || s.has_logits) && (!canonical_32 || s.canonical_32)) {
                    s.last_used = ++lru_tick_;
                    if (kind == 3) s.kind = 3;
                    return static_cast<int>(i);
                }
                return capture_into_slot(engine, s, tok_ptr, pos_len, save_logits, kind, canonical_32)
                    ? static_cast<int>(i) : -1;
            }
        }

        for (std::size_t i = 0; i < kMaxSlots; ++i) {
            if (!slots_[i].valid && slots_[i].state_buf.capacity() > 0) {
                if (capture_into_slot(engine, slots_[i], tok_ptr, pos_len, save_logits, kind, canonical_32)) {
                    return static_cast<int>(i);
                }
            }
        }

        for (std::size_t i = 0; i < kMaxSlots; ++i) {
            if (!slots_[i].valid && slots_[i].state_buf.capacity() == 0) {
                if (capture_into_slot(engine, slots_[i], tok_ptr, pos_len, save_logits, kind, canonical_32)) {
                    return static_cast<int>(i);
                }
                break;
            }
        }

        int victim_idx = -1;
        for (std::size_t i = 0; i < kMaxSlots; ++i) {
            const int ii = static_cast<int>(i);
            if (!slots_[i].valid || ii == avoid_idx || ii == avoid_idx2 || slots_[i].canonical_32) continue;
            if (victim_idx < 0 || slots_[i].last_used < slots_[std::size_t(victim_idx)].last_used) {
                victim_idx = ii;
            }
        }
        if (victim_idx < 0 && allow_evict_canonical) {
            for (std::size_t i = 0; i < kMaxSlots; ++i) {
                const int ii = static_cast<int>(i);
                if (!slots_[i].valid || ii == avoid_idx || ii == avoid_idx2) continue;
                if (victim_idx < 0 || slots_[i].last_used < slots_[std::size_t(victim_idx)].last_used) {
                    victim_idx = ii;
                }
            }
        }
        if (victim_idx < 0 && allow_evict_canonical) {
            for (std::size_t i = 0; i < kMaxSlots; ++i) {
                if (!slots_[i].valid) continue;
                if (victim_idx < 0 || slots_[i].last_used < slots_[std::size_t(victim_idx)].last_used) {
                    victim_idx = static_cast<int>(i);
                }
            }
        }
        if (victim_idx >= 0) {
            if (victim_idx == active_full_idx_) active_full_idx_ = -1;
            if (victim_idx == active_turn_idx_) active_turn_idx_ = -1;
            if (capture_into_slot(engine, slots_[std::size_t(victim_idx)], tok_ptr, pos_len, save_logits, kind, canonical_32)) {
                return victim_idx;
            }
        }
        return -1;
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
        slot.last_used = ++lru_tick_;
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
        try {
            engine.guard();
            ScopedGpuBoundary boundary(engine.gpu_begin_, engine.gpu_complete_, engine.gpu_retain_);
            engine.stage("inference_before_prefill");
            stats.last_restore_ms = 0.0;
            stats.last_capture_ms = 0.0;

            const std::size_t prompt_len = engine.prompt_.size();
            const std::size_t raw_snap_pos = compute_snap_pos(engine, rendered_prefix);
            if (lru_tick_ == 0) {
                active_full_idx_ = -1;
                active_turn_idx_ = -1;
            }
            const int prev_active_full = active_full_idx_;
            const int prev_active_turn = active_turn_idx_;
            active_full_idx_ = -1;
            active_turn_idx_ = -1;

            // 1. Check exact full-prompt match first
            qwen_api_opt::PrefixSlot * exact_cand = nullptr;
            for (auto & s : slots_) {
                if (s.valid && s.has_logits && s.tokens == engine.prompt_) {
                    if (!exact_cand || s.last_used > exact_cand->last_used) {
                        exact_cand = &s;
                    }
                }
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
                    active_full_idx_ = static_cast<int>(exact_cand - slots_.data());
                    ++stats.exact_hits;
                    stats.total_reused_tokens += prompt_len;
                    stats.last_reused_tokens = std::uint32_t(prompt_len);
                    stats.last_hit_kind = 2;
                    boundary.complete();
                    engine.stage("inference_exact_prefix_prefill_restored_completed");
                    return;
                }
            }

            // 2. Check longest eligible kpool-aligned proper prefix match (< prompt_len).
            // Cross-session slots require canonical_32 batch lineage so hybrid Gated DeltaNet state
            // matches canonical 32-token prefill; consecutive active-session slots remain directly reusable.
            qwen_api_opt::PrefixSlot * part_cand = nullptr;
            for (std::size_t idx = 0; idx < kMaxSlots; ++idx) {
                auto & s = slots_[idx];
                const int ii = static_cast<int>(idx);
                const bool eligible = s.canonical_32 || (ii == prev_active_full) || (ii == prev_active_turn);
                if (eligible && s.valid && !s.tokens.empty() && s.tokens.size() < prompt_len &&
                    is_kpool_aligned(s.tokens.size())) {
                    if (std::equal(s.tokens.begin(), s.tokens.end(), engine.prompt_.begin())) {
                        if (!part_cand ||
                            s.tokens.size() > part_cand->tokens.size() ||
                            (s.tokens.size() == part_cand->tokens.size() && s.last_used > part_cand->last_used)) {
                            part_cand = &s;
                        }
                    }
                }
            }

            bool restored_partial = false;
            int restored_slot_idx = -1;
            if (part_cand && restore_slot(engine, *part_cand)) {
                restored_slot_idx = static_cast<int>(part_cand - slots_.data());
                const std::size_t reused_len = part_cand->tokens.size();
                engine.restored_logits_active_ = false;
                engine.position_ = llama_pos(reused_len);
                engine.pending_ = LLAMA_TOKEN_NULL;
                engine.ready_ = false;
                ++stats.partial_hits;
                if (part_cand->kind == 3) ++stats.turn_end_hits;
                stats.total_reused_tokens += reused_len;
                stats.last_reused_tokens = std::uint32_t(reused_len);
                stats.last_hit_kind = (part_cand->kind == 3) ? 3u : 1u;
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

            const std::size_t chunk = std::max<std::size_t>(1, engine.prefill_tokens_);
            const std::size_t cur_pos = std::size_t(engine.position_);
            const bool cur_canonical_32 = restored_partial
                ? (part_cand->canonical_32 && ((part_cand->tokens.size() % chunk) == 0))
                : true;

            std::size_t snap_pos = 0;
            if (cur_canonical_32 && raw_snap_pos >= kMinSnapPrefixTokens && raw_snap_pos < prompt_len) {
                const std::size_t cand_snap = (raw_snap_pos / chunk) * chunk;
                if (cand_snap >= cur_pos + kMinSnapAdvanceTokens && cand_snap >= kMinSnapPrefixTokens &&
                    cand_snap < prompt_len && is_kpool_aligned(cand_snap)) {
                    snap_pos = cand_snap;
                }
            }
            bool want_prefix_capture = (snap_pos > 0);
            int snap_slot_idx = restored_slot_idx;
            if (want_prefix_capture) {
                for (std::size_t i = 0; i < kMaxSlots; ++i) {
                    auto & s = slots_[i];
                    if (s.valid && s.canonical_32 && s.tokens.size() == snap_pos &&
                        std::equal(s.tokens.begin(), s.tokens.end(), engine.prompt_.begin())) {
                        s.last_used = ++lru_tick_;
                        snap_slot_idx = static_cast<int>(i);
                        want_prefix_capture = false;
                        break;
                    }
                }
            }

            std::size_t tail_canon_pos = 0;
            if (cur_canonical_32 && !rendered_prefix.empty() && prompt_len > chunk) {
                const std::size_t cand_tail = ((prompt_len - 1) / chunk) * chunk;
                if (cand_tail >= cur_pos + chunk && cand_tail >= kMinSnapPrefixTokens &&
                    cand_tail < prompt_len && cand_tail != snap_pos && is_kpool_aligned(cand_tail) &&
                    (snap_pos == 0 || cand_tail >= snap_pos + 2 * chunk)) {
                    tail_canon_pos = cand_tail;
                }
            }
            bool want_tail_capture = (tail_canon_pos > 0);
            int tail_slot_idx = -1;
            if (want_tail_capture) {
                for (std::size_t i = 0; i < kMaxSlots; ++i) {
                    auto & s = slots_[i];
                    if (s.valid && s.canonical_32 && s.tokens.size() == tail_canon_pos &&
                        std::equal(s.tokens.begin(), s.tokens.end(), engine.prompt_.begin())) {
                        s.last_used = ++lru_tick_;
                        tail_slot_idx = static_cast<int>(i);
                        want_tail_capture = false;
                        break;
                    }
                }
            }

            engine.inside_prefill_ = true;
            for (std::size_t i = std::size_t(engine.position_); i < prompt_len;) {
                std::size_t step_limit = prompt_len - i;
                if (want_prefix_capture && i < snap_pos && i + step_limit > snap_pos) {
                    step_limit = snap_pos - i;
                }
                if (want_tail_capture && i < tail_canon_pos && i + step_limit > tail_canon_pos) {
                    step_limit = tail_canon_pos - i;
                }
                const auto count = std::uint32_t(std::min<std::size_t>(engine.prefill_tokens_, step_limit));
                {
                    qwen_api_opt::PrefillGuard pg(count);
                    engine.process_batch(engine.prompt_.data() + i, count, engine.position_);
                }
                engine.position_ += count;
                i += count;
                if (want_prefix_capture && std::size_t(engine.position_) == snap_pos) {
                    snap_slot_idx = upsert_slot(engine, engine.prompt_.data(), snap_pos, false, 1, true, restored_slot_idx, tail_slot_idx);
                    want_prefix_capture = false;
                    engine.stage("inference_common_prefix_capture_completed");
                }
                if (want_tail_capture && std::size_t(engine.position_) == tail_canon_pos) {
                    tail_slot_idx = upsert_slot(engine, engine.prompt_.data(), tail_canon_pos, false, 1, true, restored_slot_idx, snap_slot_idx);
                    want_tail_capture = false;
                    engine.stage("inference_common_prefix_capture_completed");
                }
            }
            engine.inside_prefill_ = false;

            const bool full_canon_32 = cur_canonical_32 && ((prompt_len % chunk) == 0) && is_kpool_aligned(prompt_len);
            active_full_idx_ = upsert_slot(engine, engine.prompt_.data(), prompt_len, true, 2, full_canon_32, snap_slot_idx, tail_slot_idx);
            boundary.complete();
            engine.ready_ = true;
            engine.stage("inference_prefill_completed");
        } catch (...) {
            engine.inside_prefill_ = false;
            engine.failed_ = true;
            throw;
        }
    }

    bool capture_turn_end(LlamaEngine & engine, const std::vector<llama_token> & generated_ids,
                          std::uint32_t context_tokens) noexcept {
        try {
            if (engine.failed_ || !engine.ready_ || engine.prompt_.empty() || generated_ids.empty()) {
                return false;
            }
            const std::size_t prompt_len = engine.prompt_.size();
            const auto mem = llama_get_memory(engine.context_);
            const llama_pos pmin = llama_memory_seq_pos_min(mem, 0);
            const llama_pos pmax = llama_memory_seq_pos_max(mem, 0);
            if (pmin < 0 || pmax < pmin || pmax < llama_pos(prompt_len)) {
                return false;
            }
            const std::size_t total_len = std::size_t(pmax) + 1;
            if (total_len > std::size_t(engine.position_)) {
                return false;
            }
            const std::size_t in_mem_gen = total_len - prompt_len;
            if (in_mem_gen == 0 || in_mem_gen > generated_ids.size()) {
                return false;
            }
            if (total_len + 4 >= context_tokens || total_len > llama_n_ctx(engine.context_)) {
                return false;
            }
            if (!is_kpool_aligned(total_len)) {
                return false;
            }
            tmp_turn_tokens.clear();
            tmp_turn_tokens.reserve(total_len);
            tmp_turn_tokens.insert(tmp_turn_tokens.end(), engine.prompt_.begin(), engine.prompt_.end());
            tmp_turn_tokens.insert(tmp_turn_tokens.end(), generated_ids.begin(),
                                   generated_ids.begin() + static_cast<std::ptrdiff_t>(in_mem_gen));

            if (lru_tick_ == 0) {
                active_full_idx_ = -1;
                active_turn_idx_ = -1;
            }
            engine.guard();
            ScopedGpuBoundary boundary(engine.gpu_begin_, engine.gpu_complete_, engine.gpu_retain_);
            const int idx = upsert_slot(engine, tmp_turn_tokens.data(), total_len, false, 3, false, active_full_idx_, -1, false);
            boundary.complete();
            if (idx >= 0) {
                active_turn_idx_ = idx;
                engine.stage("inference_turn_end_checkpoint_capture_completed");
                return true;
            }
            return false;
        } catch (...) {
            return false;
        }
    }
};

} // namespace qwen_app
