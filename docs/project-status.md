# Project status

Status date: **2026-12-14**. This is a source/evidence baseline, not a live
console-health report.

## Established results

Full text-model inference has executed on one physical PS5 with SSD-backed
expert delivery. The host prepares data, builds and observes; learned inference
runs on the console. Required text-model components, including PLE, remain present.

The completed eight-candidate campaign selected R1 completed-stage synchronization
reuse and P1 cold-prefill output selection. G1, Q1, Q2, Q3, I1 and S1 were not
selected after distinct comparisons/refinements. See [performance](performance.md).

| Area | Selected configuration |
| --- | --- |
| Target title / serving mode | Dedicated PS5 Title `PPSA99191` (`PS5 Qwen Flash Next`), headless OpenAI-compatible HTTP/SSE server (default port `8086`, model `qwen3.8-flash-next`, `n_ctx = 2048`) |
| Routed weights | Gate/Up Q2_K; Down Q2_0 MSE |
| Resident weights | Quantized deployment; BF16 data retained as reference |
| Activations and KV/recurrent state | Floating point; original F32 input policy |
| Routing | Six decode experts, cache-aware ranking in the latest observed requests |
| Active expert-cache slots | 3,968 (`+256` slots / `+384 MiB` across the 3 Direct-RAM banks, each `<= 1.987 GiB < 2.00 GiB`; retained across requests + persisted in `"QWMOER01"` `moe-residency.bin` and LBA-sorted `QD=8` zero-copy `preadv` pre-warmed `3,731 / 3,968` slots in `~1.87 s` at startup) |
| Sequence / prefix state cache | Self-sizing (4 active slots under `n_batch = 256, n_ubatch = 128`, up to 6 slots) PS5 Direct-memory `ModelCheckpoint` cache (strict 1 GiB OS Direct reserve floor, `1,038.9 MiB` free Direct memory and `419.0 MiB` free Flexible memory after 17 requests, 16 MiB large-snapshot granularity, canonical 32-token & `kpool`-aligned turn-end snapshots) backed by a 12-slot FNV-1a-verified `"QWPXSSD1"` NVMe SSD persistent/tiered prefix store (`canon_chunk = 128`, `100 ms` `on_server_idle` background persistence) |
| Steady-state serving path | `f1_f2_f4_wave64_fusion_ub128_async_uma64m` (25 SPIR-V-validated Wave64 shaders including 3 fused GDN Wave64 compute pipelines `ps5_gdn_inplace.comp`, `ps5_gdn_gates.comp`, and `ps5_rms_norm_gated128.comp` + Wave64 `Q4_0`/`Q2_0`/`Q2_K`/`F32`/`Q8_0` matvecs + layer-major `n_batch = 256, n_ubatch = 128` multi-chunk prefill with zero-node canonical-32 attention/matmul slicing and zero-intermediate-LM-head skip + single-submit async decode overlap + 64 MiB direct UMA non-temporal read + zero runtime FLOP splits + idle `slot_map` sync elision + startup-prewarmed `16,384`-set dual-partition persistent `VkDescriptorSet` cache + 3,968-slot Direct-RAM MoE SLRU pool, built on `a2_a3_persistent_desc_spinkick_moe3968`) |
| Demanded source scratch | Existing bounded 8 MiB (reused as fallback leases; zero-copy `preadv` adds 0 Direct bytes and 0 extra FDs) |
| Engine | Pinned llama.cpp `0a1ef309…` with application patches |
| Driver | `9c4bcc0e…`, selected `cumulative-compute-gl2-cache-fastwait` |
| Persistent shader/pipeline caches | Enabled by default only under Blake3 profile-scoped `RADV_PS5_PROFILE_CACHE_ID` (`cumulative-compute-gl2-cache-fastwait-d60e61b0912be4415c6a2574`, `MESA_DISK_CACHE_DATABASE_EXCLUSIVE=1`); hard-disabled whenever `shader_cache_enabled: false` or `RADV_PS5_PROFILE_CACHE_ID` is unset |

Historical Top2, smaller-cache and original-BF16 profiles are research controls.
Their settings must not replace actual latest request observations. The lock
file describes source pins and original preparation; deployment receipts describe
later optimized profiles.

## OpenAI-compatible server integration (2026-12-07 to 2026-12-14)

A standalone headless OpenAI-compatible HTTP/SSE server (`native/app/openai_server.h`,
`native/app/qwen_api_optim.h`, `native/app/qwen_api_tail.inc` and
`tools/build_openai_api_server.py`) was qualified on dedicated PS5 Title
`PPSA99191` (`PS5 Qwen Flash Next`, fixed model `qwen3.8-flash-next`,
`n_ctx = 2048`). Single-worker resident expert-cache retention with prefill
logit cropping (Stage 1), `ModelCheckpoint` sequence-state prefix reuse
(Stage 2, `2_prefix_reuse`, extended on 2026-12-12 to the 6-slot canonical-32
and `kpool`-aligned turn-end cache `1a_turn_end_multislot`), lightweight
steady-state stage synchronization omitting validation-only per-token stage
journal `write`/`fsync` + boundary-memory probes (`2a_light_stage_sync`),
lock-free inactive route-capture bypass plus all-cache-hit MoE layer fast-path
(`2b_all_hit_layer_fastpath`), request-scoped `DriverLifecycle`
idle/retire/journal-`fsync` boundary coalescing
(`4c_request_scoped_gpu_boundary`), canary-verified pipelined Vulkan
submissions during multi-token (`>= 4`) prefill batches
(`r3b_prefill_pipelined_vk`), layer-wide QD=8 zero-copy `O_DIRECT` `preadv`
scatter DMA directly into two-canary-verified GPU Direct expert-cache banks
(`n2b_qd8_zero_copy_gpu_direct_preadv`), and non-speculative recurrent
rollback-slot elision (`n_rs_seq = 0`, +112 MiB Direct VRAM freed) combined with
persistent F32 pre-cast PLE conv1d tap weights and 1-token `ple_key + ple_value`
matvec fusion (`n4b_ple_precast_and_joined_kv_fusion`), RADV non-graphics
compute queue CB/DB EOP wait elision & barrier `GL2` retention combined with
Blake3 profile-isolated persistent shader/pipeline caching
(`d3b2_d2_radv_compute_gl2_and_shader_cache`), PS5 `gfx1013` sparse-tile
`matmul_id` active-column culling + Wave64 `Q8_0` `mul_mat_vec` compute shaders
(`s1b_ps5_q80_vec_and_matmul_id_active_col_cull`), idle-GPU AVX2
`VMOVNTDQA` zero-submit UMA MoE synchronization (`m2a`) combined with 0-ULP
`ggml_view_2d` single-split GPU decode routing and serialized FLOPs-cap reset
(`m2b2_zero_split_exact_gpu_router`), and a 12-slot FNV-1a-verified `"QWPXSSD1"`
NVMe SSD persistent/tiered prefix checkpoint store (`p3_ssd_prefix_store`,
persisting canonical-32 and `>= 96`-token checkpoints asynchronously via
`100 ms` `on_server_idle` ticks) combined with `"QWMOER01"` hot-expert SLRU
residency persistence and startup LBA-sorted sequential `QD=8` zero-copy
`preadv` pre-warm + single-upload `SchedulerSlotMaps::prime_from_sources()`
(`p4b_slots3712_hot_prewarm`, merged as `p3_p4b_ssd_prefix_and_hot_moe_prewarm`),
followed by dual-exact 0-ULP Wave64 `topk_moe_f32` router fusion (`C2B`),
single-sentinel `(n_kv + 1)` QSA mask simplification (`C3`), 144-pair zero-copy
resident `Q8_0`/`Q4_0` decode projection joining (`C4B`), Wave64
`rms_norm`/`l2_norm`/`sum_rows` compute shaders (`C5`, 18 total PS5 shaders),
and 69-FD 100% zero-copy `preadv` across primary hot-expert probes with
selective worker wakeup and contiguous-LBA striping (`C6`, merged as
`c2_c6_wave64_router_qsa_pairs_primary_preadv`), plus in-place self-targeted
`build_rs` Gated DeltaNet recurrent/conv state `ggml_view_2d` aliasing (`G1`,
saving ~235 MiB/token GDDR6 state copies and 109 `get_rows` dispatches) and
decode zero-copy `GGML_OP_CONT` elision across `build_hc_mix`, `build_ple`, and
`build_qsa_sel` (`G4`, saving 444 `CPY` dispatches/token, merged as
`g1_g4_inplace_rs_and_zero_copy_views`), persistent `VkDescriptorSet` caching +
AGC spin-kick + 3,968-slot Direct-RAM MoE SLRU expansion (`A2` + `A3`, merged as
`a2_a3_persistent_desc_spinkick_moe3968`), and finally 3 fused Wave64 Gated
DeltaNet compute pipelines (`ps5_gdn_inplace.comp` eliminating ~225 MiB/token GDN
recurrent-state copy + 36 `CPY` dispatches, `ps5_gdn_gates.comp`, and
`ps5_rms_norm_gated128.comp`) + Wave64 `Q4_0`/`Q2_0`/`Q2_K`/`F32` matvec shaders
(`F1`, 25 total PS5 Wave64 shaders), layer-major `n_batch = 256, n_ubatch = 128`
multi-chunk prefill with zero-node canonical-32 in-place slice dispatch and
zero-intermediate-LM-head skip (`F2`, cutting MoE routing/SSD barrier transitions
4x on long prompts while preserving 0-ULP canonical-32 precision), and
single-submit async decode overlap + 64 MiB UMA direct non-temporal read + zero
runtime FLOP splits + idle `slot_map` sync elision + `16,384` persistent
`VkDescriptorSet`s (`F4`, merged as `f1_f2_f4_wave64_fusion_ub128_async_uma64m`)
were adopted after demonstrating post-restart cold-RAM exact-prefix recovery in
**84.6-88.2 ms vs 9,915.9-10,209.9 ms (~115-120x faster)**, cold-SSD-prefix
`R0_cold` prefill reduction (**4,073.6 -> 2,683.9-2,698.0 ms**, **-34.1%**, startup
pre-warm **3,728-3,731 / 3,968 slots = 5.47 GiB in ~1.83 s** with
`fallback_bundles = 0`), 246-token `R3_long_retained` prefill reduction
(**9,537.7 -> 8,300.0-8,339.2 ms**, **-12.6% to -13.0%**), 761-token `LP2` prefill
acceleration (**27,308.4 -> 21,877.0-21,903.9 ms / 34.74-34.79 tok/s**, **+24.6% to
+24.8%**), Cohort B cold-SSD follow-up prefill reduction (**16,375.0 ->
14,454.0-14,460.3 ms**, **-11.7%**; steady-state warm-SSD **6,121.1 ms**), and
**34.428-34.664 / 32.578-33.035 tok/s** Direct-RAM exact-prefix decode (`R2` / `R4`,
**39.861 / 38.891 tok/s** 0-miss warm, single-turn mean **22.537-22.617 tok/s**,
warm/exact mean **28.146-28.335 tok/s**, multi-turn mean **18.472-18.568 tok/s**,
suite total **95,061.6-95,101.9 ms** cold SSD prefix [**`-9,848.3 to -9,888.7 ms /
-9.38% to -9.42%`** vs `a2_a3`] / **81,911.1 ms** steady-state warm SSD prefix
[**`-5,052.9 ms / -5.81%`** vs `a2_a3`])
with **17/17** exact greedy token parity, `137 / 137` warm RADV shader hits (`0`
misses), `0` runtime `vk_flop_splits`, and clean in-place restart stability.
Six Short-Tile shader and Strata `ST3` cache-wait variants, decode hot-expert
freezing during long prefill (`1b_decode_expert_freeze`), a zero-allocation
1-pass CPU greedy sampler (`2a2_direct_greedy_sampler`), SSD next-layer
relative-offset prefetch (`3a_relative_pread_prefetch`), cost-gated cache-only
compact-rollback width-2 speculative decode (`3b_cache_only_speculative`),
post-trunk `n_outputs = 0` short-circuit on non-final prefill chunks
(`3c_zero_output_mid_prefill`), canonical-32 multi-turn restore advancement
(`4a_canonical_chain_multiturn`), MoE `copy()` CPU lookup/timer micro-tuning
(`4b_moe_copy_hotpath`), startup Direct-memory checkpoint pre-warming
(`4d_prewarmed_lean_checkpoints`), AVX2 non-temporal streaming Q2 expert uploads
(`4e_avx2_nt_expert_upload`), PS5 winsys spin/backoff + CS chunk reuse
(`r1a_winsys_wait_and_submit_fastpath`), Mesa NIR vector half-select + ACO
bounded two-use recompute (`r2_compiler_vector_half_recompute`), forced
`kpool`-aligned ChatML boundary turn-end capture (`r4_pigeonhole_kpool_turn_end`),
CPU/GPU decode router-split rewrites (`n1_fused_cpu_router_single_split`,
`n1b_gpu_residency_rank_single_split`, and fused `topk_moe.comp`
`m2b_fused_topk_moe_single_split_decode` whose 1-ULP `1.0f / wt_sum` reciprocal
multiply drifted to `6/17` before `m2b2` restored `17/17` via `ggml_view_2d`),
1-token MoE `Q2_K`/`Q2_0` Wave64 vector shader rewrites
(`s1a_ps5_wave64_moe_q2k_q20_vec_shaders`, DRAM-bandwidth bound),
confidence-gated tail demotion / `k = 4` expert-count reduction
(`n3a_confidence_gated_resident_tail_routing`, `n3b_k4_expert_routing_screen`),
prefill sub-batch widening beyond 32 tokens (`p1_ubatch64`, `p1_ubatch128` —
Gated DeltaNet recurrent-state bleed across requests and multi-turn premature
EOS), intra-layer GPU `shexp` compute + NVMe SSD `preadv` overlap
(`p2_shexp_ssd_overlap`, `+5,891.1 ms` extra split/fence + `GL2` invalidation +
UMA contention regression), and monolithic MoE bank expansion beyond 3,712 slots
(`p4a_slots3968`, exceeding the ~2.26 GB second post-load physical Direct extent
under the 512 MiB Direct reserve floor), cross-session multi-turn snapshot
advancement beyond `pos = 224` (`c7a`, `c7b`, `c7c` — 1-ULP GDN drift vs
`0_baseline`'s `MT2 = 236` / `MT5 = canonical_32` split), and `n_batch = 256`
macro-batching / unified `n_ubatch = 64` prefill (`c1a_macro_batch256_ubatch32`
neutral `-16.8 MB` Direct RAM; `c1b_unified_ubatch64` multi-turn early EOS and
Cohort B/C regressions), QSA sparse FlashAttention KV row compaction at
`n_ctx = 2048` (`g2_qsa_kv_row_list_fa`), LDS-tiled `[32, 10240]` transpose
concat (`g3_tiled_transpose_concat`), 1D-flattened Lightning Indexer LDS
indexing (`g5_lightning_indexer_1d_lds`), Wave64 Gated DeltaNet state update
(`g6_wave64_gdn_kernel`, 118 MiB state-bandwidth bound), multi-range 2 MiB
Direct-memory MoE expansion (`d7`, only `7.56 MiB` / `<= 4` slots remaining
above the 7,374-page OS Direct reserve floor after the 6-slot RAM prefix cache),
elision of initial `/40` prefill mid-layer FLOP splits
(`d8_zero_prefill_midlayer_flop_splits`), unrolled `59.9 KiB` `topk_moe` SPIR-V
exceeding RDNA2's 32 KiB SQC I-cache (`d9_spillfree_topk_and_wave64_q4_0_vec`),
near-tie resident logit bias (`r10_neartie_logit_bias_and_commit_skip`,
`< 15` parity-safe swaps at `99.4-99.5%` SLRU hit rate), PM4 `PKT3_COND_EXEC`
48-layer zero-split GPU speculative MoE chaining (`a1_cond_exec_zero_split_gpu_moe`,
`+19,600.0 ms` from `~12.0` miss bailouts/token and per-layer CP sync stalls),
Flexible-memory prefix offloading + 2-group 24+24-layer 6-bank 4,096-slot MoE
partitioning (`f3_flex_compact_6bank_moe4096`, `+7,107.0 ms` vs `F2` from split
SLRU pools and `4 -> 3` Direct RAM prefix slots), 3-way sub-bundle `preadv`
splitting + 7-worker `PAUSE` spin-wait (`f5_subbundle_qd_spinkick_io`, `+1,199.2 ms`
vs `F4` from single-FD FreeBSD vnode lock contention and 7-core Zen 2 CPU/L3 spin
contention), and width-2 self-speculative decode with slot-1 GDN recurrent
snapshot + n-gram drafter (`f6_selfspec_w2_ngram`, `44.16-45.26 tok/s` on 0-miss
`R2`/`R4` but `2/8` smoke parity from `N=2` vs `N=1` unfused `MUL_MAT_ID_MUL` /
`gallocr` 1-2 ULP drift and `+126.9 ms` `LP1_warm_1` regression even at `100%`
acceptance because `ggml_vk_mul_mat_vec_id` loops `expert_i1 = 0..1` without
sharing MoE GDDR6 bandwidth)
were benchmarked on live HTTP workloads and
excluded because none added consistent net speedup with 17/17 exact greedy
parity and uncompromised multi-turn generation quality. See
[performance](performance.md) and [application](application.md).

## Historical 2026-11-05 Strata console session record

In the earlier 2026-11-05 single-request Strata session, both `ST3` cache-wait
refinements matched all 69 full-vocabulary F32 hashes, ordered routes, tokens
and output bytes against the selected P1 reference. Their numerical cases and
the first timing control closed and restored normally, whereas transport was
lost while collecting the ordinary-close receipt of the subsequent timed run
(leaving that 2026-11-05 session's close confirmation recorded as historical
`checkpoint65611` in [strata-validation-20261105.md](strata-validation-20261105.md)).

Subsequent December 2026 work moved live serving and optimization benchmarks to
dedicated PS5 Title `PPSA99191` (`PS5 Qwen Flash Next`) and evaluated both `ST3`
cache-wait variants (`3b_st3_readback` and `3b_st3_group`) end-to-end over HTTP,
where both proved neutral against `2_prefix_reuse` and were not adopted.

## Remaining boundaries and future work

| Item | Status |
| --- | --- |
| ST1: existing Q8_1 input-image sharing | Ineligible under the selected floating-activation policy |
| ST2: SwiGLU plus existing Q8_1 conversion | Ineligible in selected decode/prefill paths |
| ST3: `group` and `readback` cache-local wait refinements | Numerical equivalence passed (2026-11-05); live HTTP timing evaluated on `PPSA99191` (2026-12) and excluded as neutral vs `2_prefix_reuse` |
| Historical 2026-11-05 `checkpoint65611` close receipt | Preserved as an immutable historical record; superseded for live serving by dedicated Title `PPSA99191` |
| Context windows beyond `n_ctx = 2048` and multi-hour soak | Not qualified by the bounded 17-request HTTP benchmark suite |
| Broad task quality vs original BF16 checkpoint | Not established by greedy parity against the quantized `R1 + P1` baseline |
| Clean-checkout binary reproduction without private provenance | Not supplied by tracked source files alone |

A rejection applies to its tested configuration, not every future refinement.
See [performance](performance.md) and
[the historical Strata record](strata-validation-20261105.md).

## Repository defaults

Committed execution/deployment flags remain disabled in
[development.json](../config/development.json). Historical and experimental
providers coexist with selected mechanisms. A source merge, host check or
component GPU result does not qualify a whole model or authorize console use.

This is a research source release, not a packaged consumer application. Private
captures and retained native inputs remain outside Git. Public preparation
does not change device state or establish a completed binary release.
