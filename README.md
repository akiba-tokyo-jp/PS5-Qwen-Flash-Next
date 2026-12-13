# PS5 Qwen Flash Next

**[English](#english) | [日本語](#日本語)**

---

## English

Experimental **Qwen3.8-Flash-Next** inference on a single **PlayStation 5** using NVMe SSD-streamed MoE experts, a bounded 3,712-slot unified-memory cache, and a standalone headless **OpenAI-compatible HTTP/SSE server** (Title `PPSA99191`, port `8086`, `n_ctx = 2048`).

Learned inference runs natively on the console via a pinned `llama.cpp`/GGML Vulkan backend and PS5 RADV driver; the host PC prepares quantized weights, builds the SELF executable, and runs verification suites. Model weights, native binaries, SDKs, and private provenance inputs are supplied separately, and committed console execution/deployment flags in [`config/development.json`](config/development.json) remain disabled. Start with the [documentation guide](docs/README.md).

### Key Optimizations (`c2_c6_wave64_router_qsa_pairs_primary_preadv`)

* **0-ULP fused Wave64 `topk_moe` router, QSA single-sentinel mask, 144-pair decode weight joining, Wave64 norm/reduction shaders & 100% zero-copy primary+part `preadv` I/O** (`native/app/ps5_topk_moe_exact.comp`, `native/app/ps5_rms_norm.comp`, `native/app/ps5_l2_norm.comp`, `native/app/ps5_sum_rows.comp`, `native/app/direct_gpu_bundle_io.inc`, `native/app/qwen_api_tail.inc`, `tools/build_openai_api_server.py`):
  * **Dual-exact fused `topk_moe_f32` (`C2B`)**: tags unlatched decode router clamps with `FLT_MAX` (`0x7F7FFFFFu`) vs prefill `+INF` (`0x7F800000u`) so `ps5_topk_moe_exact.comp` fuses 48 per-token 4-kernel router chains (`soft_max_f32 -> argsort_f32 -> sum_rows_f32 -> div_f32`, `-192` dispatches/token, `-6` pipelines) with **0-ULP** tree-shuffle + single-`OpFDiv` parity (`113,025.8 -> 112,394.3 ms`).
  * **QSA single-sentinel `(n_kv + 1)` mask scatter (`C3`)**: replaces the 18-node `cumsum`/`dump`/`cast` dead-slot scatter chain across all 12 QSA full-attention layers with a 6-node `(n_kv + 1)` single-sentinel `ggml_set_rows` scatter (`-144` graph nodes/step, `-12` pipelines -> `139` total warm RADV hits, `111,925.4 ms`).
  * **Zero-copy 144-pair resident `Q8_0`/`Q4_0` decode projection joining (`C4B`)**: aliases 5 byte-adjacent same-input resident weight pairs at `n_tokens == 1` (`36x wqkv+wqkv_gate`, `36x ssm_alpha+ssm_beta`, `12x index_q_proj+index_k_proj`, `12x wq+wv`, `48x ffn_gate_shexp+ffn_up_shexp` -> single `ggml_swiglu`; `0` extra VRAM bytes), eliminating 144 matvec dispatches + barriers per decode token (`156`/token including `ple_key+ple_value`) and pushing both `R2` and `R4` above **30.2 tok/s** (`111,817.8 ms`).
  * **PS5 `gfx1013` Wave64 norm & row-reduction shaders (`C5`)**: specializes `rms_norm_f32` and `rms_norm_mul_add_f32` for `ncols <= 128` (`2` barriers vs `11`) and `ncols == 2560` (exact 5-block unroll, `4` barriers vs `11`, VGPR reuse eliminating the second VRAM pass, and **3x smaller SPIR-V** `72,244 -> 24,416` bytes fitting inside RDNA2's 32 KiB SQC I-cache), plus Wave64 `l2_norm_f32` (`72` GDN Q/K norms/step) and 0-LDS/0-barrier `sum_rows_f32` (`111,590.7 ms`).
  * **100% zero-copy `preadv` across primary hot-expert probes, selective worker wakeup & contiguous-LBA striping (`C6`)**: captures all 69 bundle descriptors (`part-000..065` + all 3 primary `Q2` hot-expert probe files covering layers `45..47`, **`fallback_bundles: 0`** across 95,050+ transfers and **3,491 / 3,712** pre-warmed slots = **5.11 GiB in `1.71 s` at `~3.07 GB/s`**) while executing stripe 0 on the calling thread and waking only `min(count - 1, 7)` dedicated per-worker condition variables (`<= 8` active threads matching PS5's 8 Zen 2 cores) with contiguous-LBA stripe partitioning — cutting 761-token `LP2` prefill by **`-752.4 ms`** (`28,954.6 -> 28,202.2 ms` / **`26.98 tok/s`**), lifting Direct-RAM exact decode `R2`/`R4` to **`30.443–30.958 / 30.218 tok/s`** (`34.162 tok/s` when all routed experts are cache-resident), and lowering matched cold-SSD-prefix 17-request suite total by **`-3,340.5 ms`** to **`109,685.2 ms`** (**`80,611.8 ms`** with all 12 `"QWPXSSD1"` SSD prefix slots populated) with **17/17** exact greedy parity.
* **12-slot NVMe SSD persistent/tiered prefix checkpoint store & hot-expert SLRU startup pre-warm** (`native/app/qwen_api_optim.h`, `native/app/moe_residency_codec.h`, `native/app/openai_server.h`, `native/app/scheduler_slot_maps.h`, `native/app/qwen_api_tail.inc`, `tools/build_openai_api_server.py`): extends the 6-slot Direct-RAM `ModelCheckpoint` cache with a 12-slot FNV-1a-verified `"QWPXSSD1"` NVMe SSD tier (`/app0/qwen-runtime/prefix-cache/px-00..11.bin`, persisted asynchronously during `100 ms` `on_server_idle` ticks with `0 ms` burst write overhead) that restores 246-token post-restart cold-RAM exact prefixes in **`84.1–86.2 ms` vs `9,915.9–10,209.9 ms` (`~115–121x` faster)** and promotes evicted canonical checkpoints back into Direct RAM, while persisting the live 3,712-slot SLRU expert table (`"QWMOER01"` `moe-residency.bin`) and priming all 48 `SchedulerSlotMaps` in one upload at startup.
* **Zero-submit UMA MoE synchronization & 0-ULP single-split GPU decode router** (`native/app/uma_stream_read.h`, `native/app/completed_expert_routes.cpp`, `native/app/scheduler_slot_maps.h`, `tools/build_openai_api_server.py`): eliminates 97–145 redundant `vkQueueSubmit + waitForFences` staging round-trips per decode token via idle-GPU 32-byte-aligned AVX2 `_mm256_stream_load_si256` (`VMOVNTDQA`) non-temporal UMA cache-line burst reads + synchronous `sel` / `slot_map` UMA transfers (`M2A`, `115,338.1 ms`, `-1,964.6 ms` vs `S1B`), elides all 48 per-token unlatched identity CPU `qwen_cache_rank` scheduler splits (`97 -> 49` GPU splits/token, `-26,708` graph splits across the 17-request suite) via a zero-cost `ggml_view_2d` alias preserving bit-identical 0-ULP GPU `soft_max_f32 -> argsort_f32 -> div_f32` router reductions, and resets `vk_ctx->last_total_flops = 0` across serialized decode split boundaries so merged ~100-node decode layer splits execute in 1 unbroken command buffer instead of shattering into ~480 FLOP-capped sub-submits/token — lifting exact-prefix decode `R2`/`R4` to **27.932 / 27.739 tok/s**, single-turn mean / warm-exact decode to **19.363 / 23.747 tok/s**, multi-turn mean decode to **16.488 tok/s**, and cutting 17-request suite total by **`-3,293.5 ms`** vs `S1B` (**`-4,412.2 ms`** vs `D3B2+D2`) to **`114,009.3 ms`** with **17/17** exact greedy parity.
* **PS5 `gfx1013` sparse-tile `matmul_id` active-column culling & Wave64 `Q8_0` compute shaders** (`native/app/ps5_q8_0_vec.comp`, `native/app/ps5_compute_shader_provider.cpp`, `tools/build_openai_api_server.py`): guards non-`COOPMAT` `MUL_MAT_ID` shared-memory loads and `dot_product_v2` VALU loops in `mul_mm.comp` (`matmul_id_quant_f32_f16acc`) against inactive token columns (`>= _ne1`, skipping ~85–95% of wasted inner-loop LDS reads/VALU during 32-token MoE prefill where 6 routed experts across 512 average ~1.4 tokens/expert vs `BN=32..64` tiles) and replaces dense trunk/shared-expert/LM-head `Q8_0` `mul_mat_vec` with a uniform-Wave64 single-tail kernel, accelerating all 15 non-zero prefills (`LP2` `29,534.7 -> 29,053.5 ms` / **26.19 tok/s**, multi-turn follow-up `17,910.2 -> 17,662.0 ms`) and cutting 17-request suite total by **`-1,118.7 ms`** (`118,421.4 -> 117,302.7 ms`) with **17/17** exact greedy parity.
* **Non-graphics compute queue CB/DB EOP wait elision & barrier `GL2` retention** (`cumulative-compute-gl2-cache`): detects non-graphics compute/transfer queues (`queue_family_index != 0` mapped onto `RADV_QUEUE_GENERAL` on PS5) to omit ~2,000 per-token unreachable 16-RB CB/DB metadata flushes, `CACHE_FLUSH_AND_INV_TS_EVENT` DRAM EOP polling stalls, and 4 MiB shared `GL2` wipes across GPU-internal compute barriers (lifting exact-prefix decode `R2`/`R4` to **24.534 / 24.747 tok/s**), on top of `cumulative-gl2-mid-split` light `BOTTOM_OF_PIPE_TS` completion `GCR` + mid-chain preamble `GL2` retention.
* **Blake3 profile-isolated persistent shader/pipeline cache** (`RADV_PS5_PROFILE_CACHE_ID`, `MESA_DISK_CACHE_DATABASE_EXCLUSIVE=1`): derives profile-scoped `disk_cache` and `VkPipelineCache` UUIDs (`befa611ec46791b8bc7c31ac6b95ed8d` for `cumulative-compute-gl2-cache-ace6badbb04ad1aa67730b11`, `0` cross-profile hits), achieving **157/157 (100%)** warm restart pipeline hits and cutting first-request `R0_cold` prefill/TTFT from `4,989.2 ms` to **`4,153.5 ms` (`-835.7 ms` / `-16.75%`)** while keeping un-scoped caches disabled when `shader_cache_enabled: false`.
* **QD=8 zero-copy NVMe -> GPU Direct scatter DMA** (`native/app/direct_gpu_bundle_io.inc`): dispatches layer-wide `O_DIRECT` `preadv` scatter reads across 8 workers directly into canary-verified `HostVisible | HostCoherent | DeviceLocal` Vulkan expert-cache banks (0 extra FDs, 0 extra Direct memory bytes).
* **6-slot PS5 Direct-memory prefix/turn-end cache** (`native/app/qwen_api_optim.h`): reuses canonical 32-token and `kpool`-aligned sequence checkpoints while preserving a 1 GiB Direct-memory reserve floor.
* **Pipelined Vulkan prefill submissions** (`native/app/vk_prefill_pipeline.h`): overlaps CPU command recording with GPU execution on multi-token (`>= 4`) prefill batches while keeping 1-token decode serialized.
* **Request-scoped GPU boundaries & all-hit fast-paths** (`native/app/qwen_api_tail.inc`, `native/app/scheduler_slot_maps.h`, `native/app/completed_expert_routes.cpp`): coalesces driver idle/retire/journal-`fsync` barriers to once per HTTP request, omits per-token stage observers, and skips unchanged 512-entry slot-map uploads on all-hit MoE layers.
* **Rollback-slot elision & PLE fusion** (`native/app/ple_precast_fusion.inc`): sets `n_rs_seq = 0` on the non-speculative server context (+112 MiB Direct VRAM freed), pre-casts immutable PLE `conv1d` tap weights to persistent F32 Vulkan weights, and fuses 1-token adjacent `ple_key + ple_value` Q8_0 matvecs.

Full stage-by-stage benchmark history and excluded candidates are recorded in [performance and validation](docs/performance.md) and [project status](docs/project-status.md).

### Measured Performance

#### OpenAI-compatible HTTP/SSE server (`2026-12-13`, `qwen3.8-flash-next`, `n_ctx = 2048`)

17-request live HTTP suite on one PS5 with **17/17 exact greedy token parity** against the `2_prefix_reuse` control (`0_baseline`):

| Workload regime | Prompt / reuse | Prefill | Decode rate / suite total |
| --- | --- | ---: | ---: |
| First request after restart (`R0_cold`, pre-warmed MoE + warm shader cache) | 67 tok (0 reused) | **3,121.8 ms** (-23.4% vs `M2B2`, -68.5% vs `0_baseline`) | **14.598 tok/s** |
| Retained expert cache (`R1` / `R3_long`) | 44 / 246 tok (0 reused) | **1,823.3 / 9,915.9 ms** | **17.390 / 15.564 tok/s** |
| Exact-prefix hit in Direct RAM (`R2` / `R4_long`) | 44 / 246 tok (100% reused) | **19.1 / 20.1 ms** | **30.443–30.958 / 30.218 tok/s** (**34.162 tok/s** 0-miss warm) |
| Post-restart cold-RAM NVMe SSD prefix hit (`R3`/`R4_long`) | 246 tok (100% SSD restored) | **84.1–86.2 ms** (**~115–121x faster** vs `9,915.9–10,209.9 ms`) | **30.2–34.2 tok/s** |
| Shared-prefix hit (`R5_long_shared_prefix`) | 241 tok (192 reused) | **1,930.0 ms** | **16.234 tok/s** |
| Single-turn mean / warm-exact mean (cold SSD prefix) | 6 single-turn cases | — | **20.741 / 25.632 tok/s** (**21.293 / 27.157 tok/s** warm 12-slot SSD) |
| Interleaved 2-session multi-turn (6 turns, cold SSD / warm 12-slot SSD) | 876 / 1,344 reused (1,216 warm 12-slot SSD) | **17,108.6 ms** (**5,130.8 ms** warm 12-slot SSD) | **17.217–17.503 tok/s** |
| 761-token long prefill (`LP2`) & recovery (`LP3` / `LP4`) | 761 tok -> 49 / 50 tok | **28,202.2 ms** (**26.98 tok/s**) | **16.670 / 18.603 tok/s** |
| Full 17-request HTTP suite total (cold SSD prefix / warm 12-slot SSD prefix) | 17 requests | — | **109,685.2 ms** (**-40.12%** vs `183,169.0 ms`, **`-3,340.5 ms`** vs `P3+P4B` cold SSD) / **80,611.8 ms** (warm 12-slot SSD) |

#### Underlying R1 + P1 engine baseline (`2026-11-02`, pre-OpenAI server)

| Request condition | Selected R1 + P1 decode rate |
| --- | ---: |
| Cold application cache | **10.437 tok/s** |
| Retained expert weights, reset request state | **12.173 tok/s** |
| Exact-prefix reuse | **13.218 tok/s** |

> **Measurement notes:** Decode rate is `(generated_tokens - 1) * 1000 / decode_ms`; prefill, TTFT, and whole-request latency are separate metrics, and cache regimes are not interchangeable. The runtime profile uses quantized weights (`Q2_K`/`Q2_0` routed experts and quantized resident weights) with floating-point activations/KV/recurrent state and 6-expert cache-aware routing (not unmodified BF16 inference). These cohorts are bounded single-console measurements, not a general quality or sustained-service guarantee.

### OpenAI-Compatible API & Host Checks

Headless endpoints (no DualSense controller or local TV chat UI required; details in [application and monitor](docs/application.md)):

* `GET /health` & `GET /api/status` — readiness, `n_ctx`, queue state, prefix/expert/shader cache, startup timings, zero-copy I/O, and PLE fusion telemetry
* `GET /v1/models` — lists `qwen3.8-flash-next`
* `POST /v1/chat/completions` & `POST /v1/completions` — JSON (`usage` + `timings`) and UTF-8-safe `stream: true` SSE
* `POST /api/cancel` — cooperative cancellation at a token boundary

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

Host-only policy and builder tests (Python 3.11+, zero console traffic; C++20 contract probes run automatically when `clang++` is present):

```powershell
python -B -m unittest discover -s tests -p test_development_policy.py -v
python -B -m unittest discover -s tests -p test_driver_inputs.py -v
python -B -m unittest discover -s tests -p test_openai_api_server.py -v
```

See [getting started](docs/getting-started.md) and [architecture](docs/architecture.md) for toolchain layout, `tools/build_openai_api_server.py`, and ownership boundaries.

### Source Pins, Repository Map & License

| Component | Selected reference |
| --- | --- |
| Model | `Qwen/Qwen3.8-Flash-Next` (`de4b8e4d43b917e7706784d8bb445c9af86a3540`) |
| llama.cpp / GGML | `0a1ef309cdbb9f2024f58a38fb4c42352c5db569` |
| PS5 Vulkan driver | `akiba-tokyo-jp/PS5-Vulkan-Inference` (`d03eaf7e66a2595517e17b1b7bbc02823625d8b0`, profile `cumulative-compute-gl2-cache`, opt-in Blake3 `RADV_PS5_PROFILE_CACHE_ID`-isolated persistent shader cache) |

Full lock metadata: [`native/qwen_flash_next/dependencies.lock.json`](native/qwen_flash_next/dependencies.lock.json) · Driver contract: [driver integration](docs/driver-integration.md) · Maintenance: [branch policy](docs/repository-maintenance.md).

* [`native/app/`](native/app/) — Headless OpenAI server, inference engine, prefix/expert caches, zero-copy bundle I/O, Vulkan prefill pipeline, PLE fusion, and monitor
* [`native/qwen_flash_next/`](native/qwen_flash_next/) & [`patches/llama/`](patches/llama/) — Startup/identity/lifecycle contracts and engine patches
* [`tools/`](tools/) & [`tests/`](tests/) — `build_openai_api_server.py`, validation tools, and host/C++20 unit tests
* [`config/`](config/), [`web/`](web/) & [`docs/`](docs/README.md) — Guarded defaults, read-only browser monitor, and maintained technical documentation

Project-authored code is [MIT licensed](LICENSE); model weights follow separate Qwen terms, and third-party components retain their notices ([dependencies and licenses](docs/dependencies-and-licenses.md)). Unofficial community research project, unaffiliated with Sony or Qwen. See [CONTRIBUTING.md](CONTRIBUTING.md).

---

## 日本語

1台の **PlayStation 5** 上で **Qwen3.8-Flash-Next** をネイティブ実行する実験的推論ランタイムおよびヘッドレス **OpenAI互換 HTTP/SSE APIサーバー**（Title `PPSA99191`、デフォルトポート `8086`、`n_ctx = 2048`）です。

NVMe SSDからのMoE Expertストリーミングと共有メモリ上の3,712スロット常駐キャッシュを組み合わせ、PS5本体上の `llama.cpp`/GGML VulkanバックエンドおよびPS5 RADVドライバで推論を実行します。モデル重み・実行バイナリ・SDK・非公開provenance入力は本リポジトリに含まれず、[`config/development.json`](config/development.json) の実機実行・デプロイフラグは無効のまま維持されています。詳細は [ドキュメント案内](docs/README.md) を参照してください。

### 主な最適化構成（`c2_c6_wave64_router_qsa_pairs_primary_preadv`）

* **0-ULP 融合 Wave64 `topk_moe` ルーター・QSA単一番兵マスク・常駐144ペア重み結合・Wave64 正規化シェーダ群・プライマリ＋パート100%ゼロコピー `preadv` I/O**（`native/app/ps5_topk_moe_exact.comp`, `native/app/ps5_rms_norm.comp`, `native/app/ps5_l2_norm.comp`, `native/app/ps5_sum_rows.comp`, `native/app/direct_gpu_bundle_io.inc`, `native/app/qwen_api_tail.inc`, `tools/build_openai_api_server.py`）：
  * **デュアル完全一致 `topk_moe_f32` 融合（`C2B`）**：ラッチ未発火Decode時のクランプ上限を `FLT_MAX`（`0x7F7FFFFFu`、Prefill時は `+INF` = `0x7F800000u`）でタグ付けし、`ps5_topk_moe_exact.comp` 内でツリーシャッフルSoftmax・ツリー `sum_rows`・単一 `OpFDiv` を0-ULP再現することで、48層の4カーネルDecodeルーター連鎖（トークンあたり `-192` ディスパッチ、パイプライン `-6` 本）を単一カーネルへ融合（`113,025.8 -> 112,394.3 ms`）。
  * **QSA 単一番兵 `(n_kv + 1)` マスク散布（`C3`）**：全12層のQSAフルアテンション選択マスク生成を18ノードの `cumsum`/`dump`/`cast` 連鎖から単一番兵行 `(n_kv + 1)` への6ノード `ggml_set_rows` 散布へ簡約（ステップあたり `-144` ノード、パイプライン `-12` 本 -> 計 `139` 本でウォームヒット100%、`111,925.4 ms`）。
  * **常駐 `Q8_0`/`Q4_0` 5種144ペア Decode ゼロコピー結合（`C4B`）**：同一入力かつメモリ隣接の常駐重み5ペア（`36層 wqkv+wqkv_gate`、`36層 ssm_alpha+ssm_beta`、`12層 index_q_proj+index_k_proj`、`12層 wq+wv`、`48層 ffn_gate_shexp+ffn_up_shexp` -> 単一 `ggml_swiglu`、追加VRAM `0 B`）を `n_tokens == 1` で結合し、`ple_key+ple_value` と合わせトークンあたり **156回** の行列ベクトル積ディスパッチとバリアを削減（`R2`/`R4` ともに **30.2 tok/s超**、`111,817.8 ms`）。
  * **PS5 `gfx1013` Wave64 正規化＆行縮約シェーダ（`C5`）**：`rms_norm_f32`／`rms_norm_mul_add_f32` の `ncols <= 128`（バリア `11 -> 2` 回）および `ncols == 2560`（正確な5ブロック展開・バリア `11 -> 4` 回・VGPR再利用による2パス目VRAM読み出し撤廃・SPIR-Vサイズ `72,244 -> 24,416 B` でRDNA2 32 KiB SQC命令キャッシュ内収容）、Gated DeltaNet Q/K向け `l2_norm_f32`、0-LDS／0-バリア `sum_rows_f32` を追加（PS5専用シェーダ計18本、`111,590.7 ms`）。
  * **プライマリホットExpertプローブを含む全69 FDゼロコピー `preadv`・選択的ワーカー起床・連続LBAストライピング（`C6`）**：層 `45..47` の最頻出Expertを担う3本のプライマリ `Q2` プローブファイル（FDスロット `66..68`）を含む全69 FDを捕捉して起動時プリウォーム（**3,491 / 3,712スロット = 5.11 GiB を `1.71秒`・`約3.07 GB/s`** で並列転送）と実行時ミス（95,050件超）の双方で **`fallback_bundles: 0`** の100%ゼロコピー `preadv` 散布DMAを達成。さらにメインスレッド自身でストライプ0を即時実行し必要最小限 `min(count - 1, 7)` 個の個別CVのみを起床（合計最大8スレッド＝PS5物理8コア一致）する連続LBAストライプ分割により、**17/17 Greedyトークン完全一致**のまま761トークン `LP2` Prefillを **`-752.4 ms` 短縮（`28,954.6 -> 28,202.2 ms` / `26.98 tok/s`）**、Direct RAM Exact-prefix Decode `R2`/`R4` を **`30.443〜30.958 / 30.218 tok/s`（ミス0ウォーム時 `34.162 tok/s`）** へ引き上げ、同一再利用条件（SSD Prefix空）の17リクエスト総時間を **`-3,340.5 ms` 短縮して `109,685.2 ms`**（12スロット `"QWPXSSD1"` SSD Prefix全ウォーム時 **`80,611.8 ms`**）を達成。
* **12スロット NVMe SSD 階層化／永続Prefixキャッシュ＆ホットExpert SLRU起動プリウォーム**（`native/app/qwen_api_optim.h`, `native/app/moe_residency_codec.h`, `native/app/openai_server.h`, `native/app/scheduler_slot_maps.h`, `native/app/qwen_api_tail.inc`, `tools/build_openai_api_server.py`）：6スロットPS5 Directメモリ `ModelCheckpoint` キャッシュの下位にFNV-1a 64bit検証付き12スロット `"QWPXSSD1"` NVMe SSDストア（`/app0/qwen-runtime/prefix-cache/px-00..11.bin`、`100 ms` `on_server_idle` 非同期永続化）を備え、再起動直後（Direct RAM空）の246トークンExact-prefix復元を **`84.1〜86.2 ms`（`約115〜121倍` 高速化）** で完了するとともに、`"QWMOER01"` `moe-residency.bin` と単一転送 `SchedulerSlotMaps::prime_from_sources()` により起動直後からウォーム状態のMoEキャッシュを復元。
* **ゼロSubmit UMA MoE同期＆0-ULP単一Split GPU Decodeルーター**（`native/app/uma_stream_read.h`, `native/app/completed_expert_routes.cpp`, `native/app/scheduler_slot_maps.h`, `tools/build_openai_api_server.py`）：GPU完了後の32B境界AVX2 `_mm256_stream_load_si256`（`VMOVNTDQA`）非時間的UMAキャッシュラインバースト読み出しおよび `sel`／`slot_map` の直接UMA転送により1トークンあたり97〜145回の `vkQueueSubmit + waitForFences` ステージング往復を除去（`M2A` `115,338.1 ms`、`S1B` 比 `-1,964.6 ms`）し、さらにラッチ未発火時に恒等写像となる48層すべてのCPU `qwen_cache_rank` グラフ分割をゼロコスト `ggml_view_2d` エイリアスに置換（`97 -> 49` GPU splits/token、スイート全体で `-26,708` 回のCPU↔GPU分割と `ffn_moe_probs` 読み戻しを削減しつつGPU側の0-ULP `soft_max_f32 -> argsort_f32 -> div_f32` 演算を完全維持）したうえで、直列Decode分割境界の `vk_ctx->last_total_flops = 0` リセットにより約100ノードの層グラフがFLOP上限で約480回へ細分化される歴史的ボトルネックを解消。**17/17 Greedyトークン完全一致**のままExact-prefix Decode `R2`/`R4` を **27.932 / 27.739 tok/s**、単発平均／Warm・Exact平均を **19.363 / 23.747 tok/s**、マルチターン平均を **16.488 tok/s** へ引き上げ、スイート総時間を `S1B` 比 **`-3,293.5 ms`**（`D3B2+D2` 比 **`-4,412.2 ms`**）短縮して **114,009.3 ms** を達成。
* **PS5 `gfx1013` 疎タイル `matmul_id` 非アクティブ列カリング＆Wave64 `Q8_0` コンピュートシェーダ**（`native/app/ps5_q8_0_vec.comp`, `native/app/ps5_compute_shader_provider.cpp`, `tools/build_openai_api_server.py`）：32トークンMoE Prefill（512 Expert中6選択・1 Expert平均約1.4トークンに対し `BN=32..64` タイル）で非 `COOPMAT` パスの非アクティブ列（`>= _ne1`）が実行していた無駄なLDS読み出しと `dot_product_v2` VALU演算の85〜95%をスキップし、さらにTrunk／共有Expert／LMヘッド向け `Q8_0` `mul_mat_vec` を均一Wave64ループ化することで全15件の非ゼロPrefillを高速化（`LP2` `29,534.7 -> 29,053.5 ms` / **26.19 tok/s**、マルチターン追従Prefill `17,910.2 -> 17,662.0 ms`、**17/17一致**のままスイート総時間を **`-1,118.7 ms`** 短縮して **117,302.7 ms** を達成）。
* **非グラフィックスComputeキュー CB/DB EOP待機省略＆バリア間 `GL2` 保持**（`cumulative-compute-gl2-cache`）：PS5で `RADV_QUEUE_GENERAL` にマップされる非グラフィックスComputeキュー（`queue_family_index != 0`）を正確に判定し、トークンあたり約2,000回発生していた不要な16-RB CB/DBメタデータフラッシュ・`CACHE_FLUSH_AND_INV_TS_EVENT` DRAM EOPポーリング待機・4 MiB共有 `GL2` 全破棄を除去（Exact-prefix Decode `R2`/`R4` **24.534 / 24.747 tok/s**、`cumulative-gl2-mid-split` の軽量 `BOTTOM_OF_PIPE_TS` 完了 `GCR` ＋中間プリアンブル `GL2` 保持を含む）。
* **Blake3 プロファイル分離型永続シェーダ／パイプラインキャッシュ**（`RADV_PS5_PROFILE_CACHE_ID`、`MESA_DISK_CACHE_DATABASE_EXCLUSIVE=1`）：ロック済みドライバプロファイルID（`cumulative-compute-gl2-cache-ace6badbb04ad1aa67730b11` -> `scoped_driver_id: befa611ec46791b8bc7c31ac6b95ed8d`）から `disk_cache` と `VkPipelineCache` UUIDを分離導出（異プロファイル衝突0件）し、ウォーム再起動時に **157/157（100%）** ヒットを達成して初回 `R0_cold` Prefill/TTFTを `4,989.2 ms` -> **`4,153.5 ms`（`-835.7 ms` / `-16.75%`）** へ短縮（`shader_cache_enabled: false` 指定時は完全無効化）。
* **QD=8 ゼロコピー NVMe -> GPU Direct 散布DMA**（`native/app/direct_gpu_bundle_io.inc`）：PS5の物理8コアに合わせた8並列 `O_DIRECT` `preadv` により、SSD上のExpertバンドルからGPU Direct上のVulkanキャッシュバンクへ直接ゼロコピー転送（追加FDゼロ・追加Directメモリ消費ゼロ）。
* **6スロット PS5 Directメモリ Prefix / Turn-end キャッシュ**（`native/app/qwen_api_optim.h`）：1 GiBのDirectメモリ予備領域を保持しつつ、32トークンカノニカル境界および `kpool` 境界のシーケンス状態を高速再利用。
* **マルチトークンPrefillのVulkan非同期パイプライン化**（`native/app/vk_prefill_pipeline.h`）：4トークン以上のPrefillバッチ中のみCPUコマンド記録とGPU実行を非同期オーバーラップさせ、1トークンDecodeは直列1-submitを維持。
* **リクエスト単位GPU境界集約と全ヒット層高速パス**（`native/app/qwen_api_tail.inc`, `native/app/scheduler_slot_maps.h`, `native/app/completed_expert_routes.cpp`）：ドライバ完了同期・ジャーナル `fsync` をリクエストあたり1回に集約し、全キャッシュヒット層の512要素 `slot_map` 再転送を省略。
* **未使用ロールバックスロット撤廃とPLE重み融合**（`native/app/ple_precast_fusion.inc`）：非投機サーバーで未使用の `n_rs_seq` を `0` にしてDirect VRAMを **+112 MiB** 解放し、不変のPLE `conv1d` 重みの永続F32事前変換キャッシュおよび1トークンDecode時の隣接 `ple_key + ple_value` Q8_0行列積融合を実行。

全検証ステージの比較データおよび不採用候補の詳細は [performance and validation](docs/performance.md) と [project status](docs/project-status.md) に記録されています。

### 実測パフォーマンス

#### OpenAI互換 HTTP/SSE サーバー（`2026-12-13`、`qwen3.8-flash-next`、`n_ctx = 2048`）

PS5実機1台における17リクエストHTTPベンチマーク（基準 `2_prefix_reuse` = `0_baseline` に対し **17/17 Greedyトークン完全一致**）：

| ワークロード条件 | プロンプト / 再利用トークン | Prefill 時間 | Decode 速度 / スイート総時間 |
| --- | --- | ---: | ---: |
| 起動直後初回リクエスト（`R0_cold`、MoEプリウォーム＋ウォームシェーダキャッシュ） | 67 tok（再利用 0） | **3,121.8 ms**（`M2B2` 比 **-23.4%**、初期比 **-68.5%**） | **14.598 tok/s** |
| Retained（Expert保持・新規質問 `R1` / `R3_long`） | 44 / 246 tok（再利用 0） | **1,823.3 / 9,915.9 ms** | **17.390 / 15.564 tok/s** |
| Direct RAM Exact-prefix ヒット（`R2` / `R4_long`） | 44 / 246 tok（100% 再利用） | **19.1 / 20.1 ms** | **30.443〜30.958 / 30.218 tok/s**（ミス0時 **34.162 tok/s**） |
| 再起動直後（Direct RAM空）NVMe SSD Prefix復元ヒット（`R3`/`R4_long`） | 246 tok（SSD 100% 復元） | **84.1〜86.2 ms**（`9,915.9〜10,209.9 ms` 比 **約115〜121倍高速**） | **30.2〜34.2 tok/s** |
| Shared-prefix ヒット（`R5_long_shared_prefix`） | 241 tok（192 再利用） | **1,930.0 ms** | **16.234 tok/s** |
| 単発6条件 平均 / Warm・Exact 平均（SSD Prefix空） | 単発 6 ケース | — | **20.741 / 25.632 tok/s**（12スロットSSDウォーム時 **21.293 / 27.157 tok/s**） |
| 2セッション交互マルチターン（計6ターン、SSD空 / 12スロットSSDウォーム） | 追従 876 / 1,344 tok 再利用（SSDウォーム時 1,216） | **17,108.6 ms**（SSDウォーム時 **5,130.8 ms**） | **17.217〜17.503 tok/s** |
| 761トークン長文Prefill（`LP2`）＆ 回復（`LP3` / `LP4`） | 761 tok -> 49 / 50 tok | **28,202.2 ms**（**26.98 tok/s**） | **16.670 / 18.603 tok/s** |
| 17リクエスト HTTPスイート総実行時間（SSD Prefix空 / 12スロットSSDウォーム） | 全 17 リクエスト | — | **109,685.2 ms**（初期 `183,169.0 ms` 比 **-40.12%**、`P3+P4B` SSD空比 **`-3,340.5 ms`**） / **80,611.8 ms**（12スロットSSDウォーム） |

#### 基盤エンジン基準値 `R1 + P1`（`2026-11-02`、OpenAIサーバー統合前）

| リクエスト条件 | R1 + P1 Decode 速度 |
| --- | ---: |
| Cold（空キャッシュ） | **10.437 tok/s** |
| Retained（Expert保持・状態リセット） | **12.173 tok/s** |
| Exact-prefix 再利用 | **13.218 tok/s** |

> **計測に関する注記：** Decode速度は `(generated_tokens - 1) * 1000 / decode_ms` で算出しており、Prefill・TTFT・リクエスト総時間とは分離して計測しています（キャッシュ条件の異なる数値は混同できません）。本プロファイルは量子化重み（`Q2_K`/`Q2_0` Expertおよび量子化常駐重み、活性化・KV・再帰状態は浮動小数点）およびキャッシュ認識6-Expertルーティングを使用しており、無変更の元BF16精度推論ではありません。数値はPS5実機1台での限定条件下の検証値であり、汎用的な応答品質や常時稼働サービスを保証するものではありません。

### OpenAI互換API・ホスト検証コマンド

コントローラやローカルチャットUI不要のヘッドレスAPIを提供します（仕様詳細は [application and monitor](docs/application.md)）：

* `GET /health`・`GET /api/status` — 稼働状態、`n_ctx`、Prefix/Expert/Shaderキャッシュ統計、起動フェーズ時間、ゼロコピーI/O・PLE融合テレメトリ
* `GET /v1/models` — モデル一覧（`qwen3.8-flash-next`）
* `POST /v1/chat/completions`・`POST /v1/completions` — 非ストリーミングJSON（`usage`・`timings` 付き）およびUTF-8境界保護 `stream: true` SSE
* `POST /api/cancel` — トークン境界での協調的キャンセル

ホストPC単体で実行可能なポリシー・ビルダー検証テスト（Python 3.11+、PS5実機への通信なし、`clang++` 環境ではC++20契約テストも自動実行）：

```powershell
python -B -m unittest discover -s tests -p test_development_policy.py -v
python -B -m unittest discover -s tests -p test_driver_inputs.py -v
python -B -m unittest discover -s tests -p test_openai_api_server.py -v
```

ツールチェーン構成や `tools/build_openai_api_server.py` のビルド手順は [getting started](docs/getting-started.md) および [architecture](docs/architecture.md) を参照してください。

### 依存バージョン・ディレクトリ構成・ライセンス

* **モデル**：`Qwen/Qwen3.8-Flash-Next`（`de4b8e4d43b917e7706784d8bb445c9af86a3540`）
* **llama.cpp / GGML**：`0a1ef309cdbb9f2024f58a38fb4c42352c5db569`
* **PS5 Vulkan ドライバ**：`akiba-tokyo-jp/PS5-Vulkan-Inference`（`d03eaf7e66a2595517e17b1b7bbc02823625d8b0`、`cumulative-compute-gl2-cache`、`RADV_PS5_PROFILE_CACHE_ID` によるBlake3プロファイル分離型永続シェーダキャッシュ対応）— 詳細は [`dependencies.lock.json`](native/qwen_flash_next/dependencies.lock.json) と [driver integration](docs/driver-integration.md) を参照
* **主要ディレクトリ**：[`native/app/`](native/app/)（OpenAIサーバー・エンジン・各種キャッシュ/高速パス）、[`native/qwen_flash_next/`](native/qwen_flash_next/)・[`patches/llama/`](patches/llama/)（起動/整合性契約・エンジンパッチ）、[`tools/`](tools/)・[`tests/`](tests/)（ビルダー・単体テスト）、[`config/`](config/)・[`web/`](web/)・[`docs/`](docs/README.md)（設定・読み取り専用モニタ・技術文書、[ブランチ運用方針](docs/repository-maintenance.md)）
* **ライセンス**：本プロジェクト作成コードは [MIT License](LICENSE)、モデル重みはQwenライセンス規約、サードパーティ製コンポーネントは各ライセンスに従います（[dependencies and licenses](docs/dependencies-and-licenses.md)）。SonyおよびQwenとは無関係の非公式コミュニティ研究プロジェクトです（[CONTRIBUTING.md](CONTRIBUTING.md)）。
