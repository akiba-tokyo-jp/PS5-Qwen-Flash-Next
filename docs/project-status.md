# Project status

Status date: **2026-12-13**. This is a source/evidence baseline, not a live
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
| Active expert-cache slots | 3,712 (physical 3-bank Direct-extent ceiling; retained across requests + persisted in `"QWMOER01"` `moe-residency.bin` and LBA-sorted `QD=8` zero-copy `preadv` pre-warmed at startup) |
| Sequence / prefix state cache | 6-slot PS5 Direct-memory `ModelCheckpoint` cache (1 GiB Direct reserve floor, 16 MiB large-snapshot granularity, canonical 32-token & `kpool`-aligned turn-end snapshots) backed by a 12-slot FNV-1a-verified `"QWPXSSD1"` NVMe SSD persistent/tiered prefix store (`100 ms` `on_server_idle` background persistence) |
| Steady-state serving path | `g1_g4_inplace_rs_and_zero_copy_views` (self-targeted in-place `ggml_view_2d` `build_rs` Gated DeltaNet recurrent/conv state aliasing saving ~235 MiB/token GDDR6 copies and 109 `get_rows` dispatches + elision of 444 `GGML_OP_CONT` copies per decode token across `build_hc_mix`, `build_ple` and `build_qsa_sel`, built on `c2_c6_wave64_router_qsa_pairs_primary_preadv`, `p3_p4b_ssd_prefix_and_hot_moe_prewarm` and `m2b2_zero_split_exact_gpu_router`: dual-exact 0-ULP Wave64 `ps5_topk_moe_exact.comp` fused router + 6-node `(n_kv + 1)` single-sentinel QSA selection mask + 5-pair / 144-projection-per-token zero-copy resident `Q8_0`/`Q4_0` decode joining + 18-shader PS5 `gfx1013` Wave64 norm/reduction suite `ps5_rms_norm.comp`/`ps5_l2_norm.comp`/`ps5_sum_rows.comp` + 69-FD 100% zero-copy `preadv` covering `part-000..065` and all 3 primary `Q2` hot-expert probe files with selective `<= 8`-lane worker wakeup and contiguous-LBA striping, 12-slot `"QWPXSSD1"` NVMe SSD tiered/persistent prefix store with `100 ms` idle persistence, `"QWMOER01"` hot-expert SLRU residency save & sequential-LBA startup pre-warm + single-upload `SchedulerSlotMaps::prime_from_sources()`, 1-row prefill logit cropping, omitted per-token stage observer, lock-free inactive route-capture bypass, all-cache-hit MoE layer slot-map skip, request-scoped driver idle/retire/journal-fsync boundary, canary-verified pipelined Vulkan prefill submissions, `n_rs_seq = 0` rollback-slot elision freeing +112 MiB Direct VRAM, persistent F32 PLE conv1d tap cache + 1-token `ple_key + ple_value` matvec fusion, RADV `cumulative-compute-gl2-cache` non-graphics compute CB/DB EOP wait elision & barrier `GL2` retention + Blake3 `RADV_PS5_PROFILE_CACHE_ID`-isolated persistent shader/pipeline cache, PS5 `gfx1013` sparse-tile `matmul_id` active-column culling + Wave64 `Q8_0` `mul_mat_vec`, and idle-GPU AVX2 `VMOVNTDQA` zero-submit UMA MoE synchronization with serialized FLOPs-cap reset) |
| Demanded source scratch | Existing bounded 8 MiB (reused as fallback leases; zero-copy `preadv` adds 0 Direct bytes and 0 extra FDs) |
| Engine | Pinned llama.cpp `0a1ef309…` with application patches |
| Driver | `d03eaf7e…`, selected `cumulative-compute-gl2-cache` |
| Persistent shader/pipeline caches | Enabled by default only under Blake3 profile-scoped `RADV_PS5_PROFILE_CACHE_ID` (`cumulative-compute-gl2-cache-ace6badbb04ad1aa67730b11`, `MESA_DISK_CACHE_DATABASE_EXCLUSIVE=1`); hard-disabled whenever `shader_cache_enabled: false` or `RADV_PS5_PROFILE_CACHE_ID` is unset |

Historical Top2, smaller-cache and original-BF16 profiles are research controls.
Their settings must not replace actual latest request observations. The lock
file describes source pins and original preparation; deployment receipts describe
later optimized profiles.

## OpenAI-compatible server integration (2026-12-07 to 2026-12-13)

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
`g1_g4_inplace_rs_and_zero_copy_views`)
were adopted after demonstrating post-restart cold-RAM exact-prefix recovery in
**84.6-88.2 ms vs 9,915.9-10,209.9 ms (~115-120x faster)**, cold-SSD-prefix
`R0_cold` prefill reduction (**4,073.6 -> 3,122.1-3,124.8 ms**, **-23.3%**, startup
pre-warm **3,491 / 3,712 slots = 5.11 GiB in 1.71 s at ~3.07 GB/s** with
`fallback_bundles = 0`), 761-token `LP2` prefill acceleration (**28,208.4 ms /
26.98 tok/s**), and ~108-140% exact-prefix decode throughput gains over
`2_prefix_reuse` (Direct-RAM exact-prefix **32.445-32.723 / 31.573 tok/s**,
0-miss warm **36.082-36.434 tok/s**, single-turn mean **21.537-22.273 tok/s**,
warm/exact mean **26.845-28.657 tok/s**, multi-turn mean **17.677-18.036 tok/s**
with **3,663.6-3,671.1 ms** steady-state 12-slot SSD follow-up prefill, suite
total **108,722.1 ms** cold SSD prefix / **86,900.3 ms** steady-state 12-slot
warm SSD prefix)
with **17/17** exact greedy token parity and clean in-place restart stability.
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
and near-tie resident logit bias (`r10_neartie_logit_bias_and_commit_skip`,
`< 15` parity-safe swaps at `99.4-99.5%` SLRU hit rate)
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
