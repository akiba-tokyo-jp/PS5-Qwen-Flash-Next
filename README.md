# PS5 Qwen Flash Next

Experimental **Qwen3.8-Flash-Next inference on a single PlayStation 5**, using
SSD-streamed experts and a bounded cache in shared CPU/GPU memory. Learned
inference runs on the console; the PC prepares data, builds the application
and collects results.

This research source repository includes a native Vulkan integration, a
standalone headless **OpenAI-compatible HTTP/SSE server**, a read-only monitor
and validation tools. Model weights, native executables, SDKs and private
hardware captures are supplied separately. Start with the
[documentation guide](docs/README.md).

## Project status

As of **2026-12-12**, the repository integrates a headless **OpenAI-compatible
HTTP/SSE server** (`native/app/openai_server.h`, `native/app/qwen_api_optim.h`,
`tools/build_openai_api_server.py`) targeting dedicated PS5 Title `PPSA99191`
(`qwen3.8-flash-next`, `n_ctx = 2048`) on top of the selected **R1 + P1**
runtime baseline:

* **Adopted (Stage 1, Stage 2, Stage 1A multi-slot, Stage 2A lightweight stage
  sync, Stage 2B all-hit layer fast-path, Stage 4C request-scoped GPU boundary,
  Phase R3B prefill-pipelined Vulkan submissions, Phase N2B QD=8 zero-copy
  GPU Direct `preadv` scatter DMA & Phase N4B rollback-slot elision + PLE
  pre-cast/joined-KV fusion)**: single-worker resident
  expert-cache retention with multi-token prefill logit cropping, a **6-slot PS5
  Direct-memory prefix/turn-end checkpoint cache with canonical 32-token boundary
  alignment** (`1a_turn_end_multislot`), **omission of per-token stage-journal
  `write`/`fsync` + boundary-memory probes** (`2a_light_stage_sync`),
  **lock-free inactive route-capture bypass plus all-cache-hit MoE layer
  fast-path** (`2b_all_hit_layer_fastpath`), **request-scoped driver boundary
  coalescing** (`4c_request_scoped_gpu_boundary`), **canary-verified pipelined
  Vulkan submissions during multi-token (`>= 4`) prefill batches**
  (`r3b_prefill_pipelined_vk`), **layer-wide QD=8 zero-copy `O_DIRECT`
  `preadv` scatter DMA directly from NVMe bundle descriptors into two-canary-verified
  `HostVisible | HostCoherent | DeviceLocal` Vulkan expert-cache banks**
  (`n2b_qd8_zero_copy_gpu_direct_preadv`, 93,593 / 93,593 zero-copy bundle
  transfers, 0 extra FDs, 0 extra Direct memory bytes), and **non-speculative
  recurrent rollback-slot elision (`n_rs_seq = 0`, freeing +112 MiB Direct VRAM
  and ~180 MB across 6 checkpoint slots) plus persistent F32 pre-transposed/pre-cast
  PLE depthwise conv1d tap weights and 1-token metadata-aliased `ple_key + ple_value`
  Q8_0 matvec fusion** (`n4b_ple_precast_and_joined_kv_fusion`). On the 17-case
  single-turn / interleaved 2-session multi-turn / post-long-prefill recovery
  suite with **17/17 exact greedy token parity**, multi-turn follow-up prefill
  drops from **43,810.9 ms to 18,092.8 ms** (**-58.70%**, reused tokens
  **524/1,344 to 876/1,344**), 761-token long prefill drops from **39,954.8 ms
  (19.05 tok/s) to 29,616.3 ms (25.70 tok/s, -25.88%)**, single-turn mean decode
  rises from **11.982 to 15.897 tok/s** (warm/exact mean **13.830 to
  19.053 tok/s**, exact-prefix `R2`/`R4` **21.795 / 21.846 tok/s** and
  **25.290 tok/s** once fully warm; multi-turn mean **10.987 to 14.131 tok/s**;
  post-long-prefill recovery `LP3`/`LP4` **10.841 / 11.595 to 13.828 /
  15.173 tok/s**), and total suite time drops from **183,169.0 ms to
  122,706.4 ms** (**-60,462.6 ms / -33.01%**).
* **Evaluated and not adopted**: six Short-Tile shader (`1row`, `1or2`,
  2-module and 7-module) and Strata `ST3` cache-wait (`group`, `readback`)
  variants proved neutral or slower than `2_prefix_reuse`; decode hot-expert
  freezing during long prefill (`1b_decode_expert_freeze`, up to 56 experts/layer)
  starved 32-token prefill batches (**19.00 to 15.64 tok/s**, **+16.14 GB** SSD
  upload) for negligible recovery gain (**10.858 to 10.914 tok/s**); a
  zero-allocation 1-pass F32 CPU greedy sampler (`2a2_direct_greedy_sampler`),
  post-trunk `n_outputs = 0` short-circuit on non-final 32-token prefill chunks
  (`3c_zero_output_mid_prefill`), MoE `copy()` CPU lookup/timer micro-tuning
  (`4b_moe_copy_hotpath`), startup pre-warming of all 6 Direct-memory checkpoint
  buffers (`4d_prewarmed_lean_checkpoints`), PS5 winsys spin/backoff + CS chunk
  reuse (`r1a_winsys_wait_and_submit_fastpath`), and Mesa NIR vector half-select
  + ACO bounded two-use recompute (`r2_compiler_vector_half_recompute`) remained
  neutral within measurement noise (**-100.6 ms**, **+33.9 ms**, **-6.9 ms**,
  **+112.7 ms**, **+464.6 ms**, and **-23.8 ms** overall); SSD next-layer
  relative-offset prefetch (`3a_relative_pread_prefetch`, 0 hits across 138,770
  SSD reads) and AVX2 non-temporal streaming stores (`_mm256_stream_si256`) for
  >=256 KiB Q2 expert uploads (`4e_avx2_nt_expert_upload`, 290,482 calls /
  149.47 GB) regressed suite total by **+629.1 ms** and **+2,135.9 ms**;
  cost-gated cache-only compact-rollback width-2 speculative decode
  (`3b_cache_only_speculative`, 30/40 accepted drafts, `R2` **18.670 tok/s**)
  drifted greedy parity (**11/17**) while regressing suite time by **+1,587.4 ms**;
  and advancing canonical-32 chains across non-aligned multi-turn restores
  (`4a_canonical_chain_multiturn`, follow-up prefill **15,786.2 ms**, suite
  **147,212.7 ms**) or forcing `kpool`-aligned turn-end snapshots via 0..3
  ChatML boundary-token forward steps (`r4_pigeonhole_kpool_turn_end`, follow-up
  prefill **19,348.4 ms**, suite **143,534.5 ms**, partly reflecting fewer
  generated/prompt tokens after `MT3` truncated from 48 to 6 tokens via premature
  EOS) drifted stateful cache-aware routing / chained Gated DeltaNet recurrent
  state (**14/17** parity); and shifting decode router top-k + weight
  normalization onto CPU custom ops (`n1_fused_cpu_router_single_split`, **4/17**
  parity, **155,446.5 ms**) or unlatched per-layer GPU residency multiplies
  (`n1b_gpu_residency_rank_single_split`, **0/17** parity, exact-prefix `R2`/`R4`
  **16.130 / 15.721 tok/s**) regressed exact-prefix decode and drifted parity;
  and confidence-gated demotion of non-resident rank 5..6 tail experts
  (`n3a_confidence_gated_resident_tail_routing`, **17/17** parity, **+214.1 ms**
  neutral because 91.9% of decode layers already had resident ranks 5..6 under
  1.5x ranking) or reducing routed experts to `k = 4`
  (`n3b_k4_expert_routing_screen`, **0/17** parity, Cohort B **14.069 ->
  12.324 tok/s**, recovery **13.811 / 15.097 -> 9.818 / 12.322 tok/s**, plus `LP3`
  terminology hallucination) failed to improve decode without quality loss.

Committed execution and deployment flags in `config/development.json` remain
disabled, and private provenance inputs remain outside Git. See
[current status and limitations](docs/project-status.md) and
[performance and validation](docs/performance.md).

## Measured performance

### OpenAI-compatible HTTP/SSE server (`n4b_ple_precast_and_joined_kv_fusion`, 2026-12-12)

On dedicated PS5 Title `PPSA99191` (`qwen3.8-flash-next`, `n_ctx = 2048`,
17-request live HTTP suite with **17/17 exact greedy token parity** against
the `2_prefix_reuse` control):

| Workload regime | Prompt / reuse | Prefill | Decode rate / suite total |
| --- | --- | ---: | ---: |
| Cold application cache (`R0_cold`) | 67 tok (0 reused) | **4,989.2 ms** | **11.264 tok/s** |
| Retained expert cache (`R1` / `R3_long`) | 44 / 246 tok (0 reused) | **1,933.3 / 10,439.6 ms** | **14.080 / 12.878 tok/s** |
| Exact-prefix checkpoint hit (`R2` / `R4_long`) | 44 / 246 tok (100% reused) | **19.2 / 20.1 ms** | **21.795 / 21.846 tok/s** |
| Shared-prefix checkpoint hit (`R5_long_shared_prefix`) | 241 tok (192 reused) | **2,030.4 ms** | **13.517 tok/s** |
| Single-turn 6-case mean / warm-exact mean | 6 single-turn cases | — | **15.897 / 19.053 tok/s** |
| Interleaved 2-session multi-turn (4 follow-ups, 6 turns) | 876 / 1,344 follow-up tok reused | **18,092.8 ms** (-58.7%) | **14.131 tok/s** |
| 761-token long-prefill shock (`LP2`) & recovery (`LP3` / `LP4`) | 761 tok shock -> 49 / 50 tok | **29,616.3 ms** (**25.70 tok/s**) | **13.828 / 15.173 tok/s** |
| Full 17-request HTTP suite total | 17 requests | — | **122,706.4 ms** (-33.01%) |

### Underlying R1 + P1 engine baseline (2026-11-02)

Before the OpenAI HTTP/SSE server and multi-slot `ModelCheckpoint` layer, the
underlying engine/driver selection (`R1 + P1`) reported the following matched
short-task native validation means:

| Request condition | Selected R1 + P1 decode rate |
| --- | ---: |
| Cold application cache | **10.437 tok/s** |
| Retained expert weights, reset request state | **12.173 tok/s** |
| Exact-prefix reuse | **13.218 tok/s** |

These cohorts are bounded validation measurements on one console, not a general
benchmark or sustained-service guarantee. The primary decode metric is
`(generated_tokens - 1) * 1000 / decode_ms`; prefill, TTFT and whole-request time
are separate, and cache conditions are not interchangeable. P1 improved cold
decode by **2.704%** and retained decode by **0.649%** against its R1 control
(**-0.357%** exact-prefix; percentages from separate controls must not be
multiplied). See [performance and validation](docs/performance.md) for controls,
numerical differences and rejected candidates.

## OpenAI-compatible HTTP/SSE interface

The headless server runs without a DualSense controller or local chat UI
(default port `8086`) and exposes standard OpenAI-compatible text endpoints:

* `GET /health` — liveness, active `model`, `n_ctx`, `pid` and queue state
* `GET /api/status` — `runtime.arm`, 6-slot `prefix_cache` and `expert_cache` counters
* `GET /v1/models` — OpenAI model list (`qwen3.8-flash-next`)
* `POST /v1/chat/completions` & `POST /v1/completions` — non-streaming JSON
  (with `usage` and `timings`) and `stream: true` UTF-8-safe SSE chunks
* `POST /api/cancel` — cooperative cancellation at a synchronous token boundary

```bash
curl http://<ps5-host>:8086/v1/chat/completions \
  -H "Content-Type: application/json" \
  -d '{
    "model": "qwen3.8-flash-next",
    "messages": [{"role": "user", "content": "Explain unified memory in one sentence."}],
    "temperature": 0,
    "max_tokens": 64,
    "stream": false
  }'
```

See [application and monitor](docs/application.md) for request queueing, SSE
framing and builder contracts.

## How it works

1. Authenticate and convert the pinned checkpoint on the PC.
2. Keep complete text-model data on the console SSD and read actual expert
   misses into bounded, owned staging windows.
3. Upload demanded experts to a bounded 3,712-slot resident cache, reuse
   canonical 32-token and `kpool`-aligned turn-end sequence checkpoints across
   a 6-slot PS5 Direct-memory pool, and execute the model on a single worker
   thread through the pinned llama.cpp/GGML Vulkan backend and PS5 driver.
4. Preserve request ownership, output durability and positive resource
   completion before ordinary application close.

The original BF16 checkpoint remains the reference. The selected optimized
profile uses quantized expert/resident weights and an application routing
policy; it must not be described as unchanged original-precision inference.
Activations and KV/recurrent state remain floating point. Read the
[architecture](docs/architecture.md) for model, cache and ownership boundaries.

## Getting started

For a fresh checkout, begin with the host-only policy and builder checks. They
use Python 3.11+ and do not contact a console (optional C++20 host probes in
`test_openai_api_server.py` run automatically when `clang++` is available and
skip cleanly otherwise):

```powershell
git clone https://github.com/akiba-tokyo-jp/PS5-Qwen-Flash-Next.git
cd PS5-Qwen-Flash-Next
python -B -m unittest discover -s tests -p test_development_policy.py -v
python -B -m unittest discover -s tests -p test_driver_inputs.py -v
python -B -m unittest discover -s tests -p test_openai_api_server.py -v
```

[Getting started](docs/getting-started.md) describes checkpoint acquisition,
engine sources, the Windows toolchain layout, the preview, `build_openai_api_server.py`
and native build boundaries. Tracked tools are not a one-command reproduction of
privately retained provenance inputs. Console execution requires its own current
prerequisites; committed deployment and execution flags remain off.

## Source and dependency pins

| Component | Selected reference |
| --- | --- |
| Model | `Qwen/Qwen3.8-Flash-Next` at `de4b8e4d43b917e7706784d8bb445c9af86a3540` |
| llama.cpp / GGML | `0a1ef309cdbb9f2024f58a38fb4c42352c5db569` |
| PS5 Vulkan driver | `akiba-tokyo-jp/PS5-Vulkan-Inference` at `872cc1264ad8ba5d6b888b092968fa5858a38c58`, profile `cumulative-idle` |
| Persistent shader/pipeline caches | Disabled |

Full identities are in the [dependency lock](native/qwen_flash_next/dependencies.lock.json).
Original BF16 preparation and the optimized runtime profile are distinct.
Read [driver provenance](docs/driver-integration.md) before building a driver;
a newer driver revision is not automatically qualified.

## Repository map

| Path | Purpose |
| --- | --- |
| [`native/app/`](native/app/) | Headless OpenAI HTTP/SSE server (`openai_server.h`, `qwen_api_optim.h`, `qwen_api_tail.inc`), session, engine, expert/prefix caches, route-capture/slot-map fast-paths and monitor |
| [`native/qwen_flash_next/`](native/qwen_flash_next/) | Startup, identity, source and lifecycle contracts |
| [`patches/llama/`](patches/llama/) | Patches to the pinned engine |
| [`tools/`](tools/) | Preparation, `build_openai_api_server.py`, native builders, analysis and scoped validation tools |
| [`tests/`](tests/) | Host policy, driver-input, OpenAI server builder and C++ contract tests |
| [`config/`](config/) | Guarded defaults and recorded profile metadata |
| [`web/`](web/) | Read-only browser monitor |
| [`docs/`](docs/README.md) | Maintained guides, benchmark dispositions and dated research records |

`main` is the maintained source/documentation baseline; see the
[branch policy](docs/repository-maintenance.md). Experimental providers are not
enabled merely by being present in the tree.

## License and acknowledgments

Project-authored code is [MIT licensed](LICENSE). Model weights have separate
Qwen model terms. llama.cpp/GGML, the PS5 driver lineage, Strata, Project Maya
and bundled helpers retain their notices. See
[dependencies and licenses](docs/dependencies-and-licenses.md).

This is an unofficial community project, unaffiliated with Sony or Qwen.
Contributions should follow [CONTRIBUTING.md](CONTRIBUTING.md), particularly the
separation between host checks, native evidence and adoption claims.
