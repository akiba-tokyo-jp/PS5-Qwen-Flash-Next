# Project status

Status date: **2026-12-12**. This is a source/evidence baseline, not a live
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
| Routed weights | Gate/Up Q2_K; Down Q2_0 MSE |
| Resident weights | Quantized deployment; BF16 data retained as reference |
| Activations and KV/recurrent state | Floating point; original F32 input policy |
| Routing | Six decode experts, cache-aware ranking in the latest observed requests |
| Active expert-cache slots | 3,712 |
| Demanded source scratch | Existing bounded 8 MiB, four source lanes |
| Engine | Pinned llama.cpp `0a1ef309…` with application patches |
| Driver | `872cc126…`, selected `cumulative-idle` |
| Persistent shader/pipeline caches | Disabled |

Historical Top2, smaller-cache and original-BF16 profiles are research controls.
Their settings must not replace actual latest request observations. The lock
file describes source pins and original preparation; deployment receipts describe
later optimized profiles.

## OpenAI-compatible server integration (2026-12-07 to 2026-12-12)

A standalone headless OpenAI-compatible HTTP/SSE server (`native/app/openai_server.h`,
`native/app/qwen_api_optim.h`, `native/app/qwen_api_tail.inc` and
`tools/build_openai_api_server.py`) was qualified on dedicated PS5 Title
`PPSA99191` (`PS5 Qwen Flash Next`, fixed model `qwen3.8-flash-next`,
`n_ctx = 2048`). Single-worker resident expert-cache retention with prefill
logit cropping (Stage 1), `ModelCheckpoint` sequence-state prefix reuse
(Stage 2, `2_prefix_reuse`, extended on 2026-12-12 to the 6-slot canonical-32
and `kpool`-aligned turn-end cache `1a_turn_end_multislot`), lightweight
steady-state stage synchronization omitting validation-only per-token stage
journal `write`/`fsync` + boundary-memory probes (`2a_light_stage_sync`), and
lock-free inactive route-capture bypass plus all-cache-hit MoE layer fast-path
(`2b_all_hit_layer_fastpath`) were adopted after demonstrating exact-prefix,
shared-prefix and interleaved multi-turn prefill/TTFT reductions plus ~11-13%
decode throughput gains with **17/17** exact greedy token parity and clean
in-place restart stability. Six Short-Tile shader and Strata `ST3` cache-wait
variants, decode hot-expert freezing during long prefill
(`1b_decode_expert_freeze`), a zero-allocation 1-pass CPU greedy sampler
(`2a2_direct_greedy_sampler`), SSD next-layer relative-offset prefetch
(`3a_relative_pread_prefetch`), cost-gated cache-only compact-rollback width-2
speculative decode (`3b_cache_only_speculative`), and post-trunk `n_outputs = 0`
short-circuit on non-final prefill chunks (`3c_zero_output_mid_prefill`) were
benchmarked on live HTTP workloads and excluded because none added consistent
net speedup with 17/17 exact greedy parity. See [performance](performance.md)
and [application](application.md).

## Historical 2026-11-05 Strata console session record

Both Strata cache-wait refinements match all 69 full-vocabulary F32 hashes,
ordered routes, tokens and output bytes against the selected P1 reference.
Their numerical cases normally closed and restored the selected files. The
first timing control also normally closed and restored.

The next timed candidate completed three requests and positively retired model,
source and device resources with zero live device bytes. Communication was then
lost while collecting an already submitted ordinary close. The OS close result
and original-file restoration are **unconfirmed**.

The last authenticated installed console image was a timing candidate; the host
still selects R1+P1. Do not claim matching deployments, an idle console or a
running service. No reboot, initializer replay, model replay or second close was
submitted. Cause and power state are unknown. No console work is part of this
documentation/publication cleanup.

## Remaining work

| Item | Status |
| --- | --- |
| ST1: existing Q8_1 input-image sharing | Ineligible under the selected floating-activation policy |
| ST2: SwiGLU plus existing Q8_1 conversion | Ineligible in selected decode/prefill paths |
| ST3: two cache-local wait refinements | Numerical checks pass; speed comparison incomplete; no adoption |
| Existing ordinary-close result and restoration | Unconfirmed; resolve before another model operation |
| Readback-refinement timing and final control | Pending; completed cases must be reused |
| Broader prompts, long contexts and sustained service | Not qualified by the short reported cohorts |
| Portable reproduction of the selected executable | Not supplied by a clean checkout alone |

An unavailable or incomplete comparison is not a measured slowdown. A rejection
applies to its tested configuration, not every future refinement. See
[the Strata record](strata-validation-20261105.md).

## Repository defaults

Committed execution/deployment flags remain disabled in
[development.json](../config/development.json). Historical and experimental
providers coexist with selected mechanisms. A source merge, host check or
component GPU result does not qualify a whole model or authorize console use.

This is a research source release, not a packaged consumer application. Private
captures and retained native inputs remain outside Git. Public preparation
does not change device state or establish a completed binary release.
