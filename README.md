# PS5 Qwen Flash Next

**[English](#english) | [日本語](#日本語)**

---

## English

Experimental **Qwen3.8-Flash-Next** inference runtime and standalone headless **OpenAI-compatible HTTP/SSE server** running natively on a single **PlayStation 5** (Title `PPSA99191`, port `8086`, `n_ctx = 2048`).

Inference runs directly on the console via a pinned `llama.cpp` / GGML Vulkan backend and PS5 RADV driver, combining NVMe SSD zero-copy MoE expert streaming with a 3,968-slot GDDR6 unified-memory expert cache and a tiered Direct-RAM + NVMe SSD prefix cache. Model weights, native binaries, SDKs, and private provenance inputs are supplied separately, and committed console execution/deployment flags in [`config/development.json`](config/development.json) remain disabled. Start with the [documentation guide](docs/README.md).

### Current Runtime Architecture (`f1_f2_f4_wave64_fusion_ub128_async_uma64m`)

* **100% Zero-Copy NVMe -> GDDR6 MoE Streaming & 3,968-Slot SLRU Pre-Warm** (`native/app/direct_gpu_bundle_io.inc`, `native/app/moe_residency_codec.h`, `native/app/scheduler_slot_maps.h`, `native/app/resident_output_q8_cache_reset.h`): holds `3,968` active routed-expert slots (`5.68 GiB` total across 3 Direct-RAM banks, each `<= 1.987 GiB < 2.00 GiB`) and streams `Q2_K`/`Q2_0` routed experts across all 69 bundle descriptors (`part-000..065` + 3 primary hot-expert files, `fallback_bundles = 0`) directly into canary-verified `HostVisible | HostCoherent | DeviceLocal` Vulkan cache banks via `O_DIRECT` `preadv` scatter-DMA, using main-thread stripe execution, selective `<= 8`-core per-worker wakeups, and contiguous-LBA striping. Persists hot SLRU residency (`moe-residency.bin`) and pre-warms **3,728–3,731 / 3,968 slots (5.47 GiB) in ~1.83 s (~3.07 GB/s)** at startup with single-upload `SchedulerSlotMaps` priming and idle-GPU sync skip on unchanged slot maps.
* **Layer-Major `n_ubatch = 128` Canonical-32 Multi-Chunk Prefill & Tiered Direct-RAM + 12-Slot NVMe SSD Prefix Cache** (`native/app/qwen_vk_fused_hooks.inc`, `native/app/qwen_api_optim.h`, `native/app/qwen_api_tail.inc`, `native/app/openai_server.h`): executes prompts with `n_batch = 256, n_ubatch = 128` (4x fewer MoE routing/SSD barrier transitions on long prompts, **34.74–34.85 tok/s** on 761-token `LP2`, **`+24.8%`**) while zero-node link-time wrappers slice `mul_mat` / `mul_mat_id` / `flash_attn` dispatches into 0-ULP canonical 32-token tiles in-place and skip the 248,320-row LM-head projection on intermediate chunks (`n_outputs == 0`). Self-sizes up to 6 Direct-RAM `ModelCheckpoint` slots (`4` active slots under `n_batch = 256`, `1,038.9 MiB` free Direct memory and `419.0 MiB` free Flexible memory after 17 requests above strict `1,024 MiB` / `264 MiB` OS floors) backed by an FNV-1a-verified 12-slot NVMe SSD tier (`px-00..11.bin`, `canon_chunk = 128`, persisted asynchronously on `100 ms` idle ticks with `0 ms` burst overhead).
* **PS5 `gfx1013` Wave64 Compute Shaders & Fused Gated DeltaNet Execution** (`native/app/ps5_*.comp`, `native/app/qwen_vk_fused_hooks.inc`, `native/app/ple_precast_fusion.inc`, `tools/build_openai_api_server.py`):
  * **25 SPIR-V-validated Wave64 shaders**: 3 fused Wave64 Gated DeltaNet pipelines (`ps5_gdn_inplace.comp` eliminating ~225 MiB/token GDN recurrent-state copy + 36 `CPY` dispatches, `ps5_gdn_gates.comp` fusing the 5-node decay/beta gate chain, and 2-barrier `ps5_rms_norm_gated128.comp` fusing `rms_norm(128) * silu(gate)`), 0-ULP dual-exact fused `topk_moe_f32` router, sparse-tile `matmul_id` active-column culling, uniform-Wave64 `Q8_0`/`Q4_0`/`Q2_0`/`Q2_K`/`F32` `mul_mat_vec` kernels, specialized `ncols <= 128` and `ncols == 2560` (24 KiB SPIR-V fitting RDNA2's 32 KiB SQC I-cache) `rms_norm`, `l2_norm`, and 0-barrier `sum_rows`.
  * **Graph & memory optimizations**: zero-copy in-place `build_rs` recurrent/conv state aliasing (`~235 MiB`/token GDDR6 copy traffic and 109 `get_rows` dispatches saved), 444 fewer `GGML_OP_CONT` (`CPY`) dispatches per decode token across `build_hc_mix`, `build_ple`, and `build_qsa_sel`, 6-node `(n_kv + 1)` single-sentinel QSA selection mask across all 12 full-attention layers, zero-copy `n_tokens == 1` joining of 6 adjacent resident `Q8_0`/`Q4_0` projection pairs (156 matvecs saved/token, 0 extra VRAM bytes), persistent F32 PLE `conv1d` tap cache, 1-row/0-row prefill logit cropping, and `n_rs_seq = 0` (+112 MiB Direct VRAM freed).
* **Async Decode Tail Overlap, 64 MiB Direct UMA Read, Zero Runtime FLOP Splits & `16,384`-Set `VkDescriptorSet` Cache** (`native/app/uma_stream_read.h`, `native/app/vk_prefill_pipeline.h`, `native/driver/kick_impl32.c`, `tools/build_openai_api_server.py`, `native/app/qwen_api_tail.inc`): pre-allocates a `16,384`-set dual-partition `VkDescriptorSet` table (`Decode [0..4095]`, `Prefill [4096..16383]`) preserving `descriptor_set_idx` across all 49 intra-pass splits, overlaps single-submit decode tail GPU execution with CPU sampling/bookkeeping via `DecodeAsyncGuard` fence spin-polling, raises direct AVX2 `VMOVNTDQA` non-temporal UMA reads to `64 MiB` (`0` runtime checkpoint staging copies), eliminates all runtime FLOP-budget splits (`0` runtime `vk_flop_splits`), and pairs `1.0 ms` unlocked atomic AGC kick-thread spin-polling with pipelined multi-token prefill submissions.
* **PS5 RADV Compute Queue, Paced Micro-Sleep Fence Wait & Profile-Scoped Shader Cache** (`cumulative-compute-gl2-cache-fastwait`): paces initial `1.5 ms` fence-wait spin polling with `32x pause` and `50 us` post-spin micro-sleeps, omits non-graphics compute queue CB/DB EOP waits and retains shared 4 MiB `GL2` across GPU-internal compute barriers, uses lightweight `BOTTOM_OF_PIPE_TS` completion `GCR`, and isolates persistent shader/pipeline caches by Blake3 `RADV_PS5_PROFILE_CACHE_ID` (**137 / 137** warm hits, `0` misses).

Historical optimization stages, benchmark progression, and excluded trials are documented in [performance and validation](docs/performance.md) and [project status](docs/project-status.md).

### Current Performance

Measured on a single PS5 (`qwen3.8-flash-next`, `n_ctx = 2048`, 17-request HTTP benchmark suite, **17/17 exact greedy token parity**):

| Workload regime | Prompt / reuse | Prefill | Decode rate / suite total |
| --- | --- | ---: | ---: |
| First request after restart (`R0_cold`, pre-warmed MoE + warm shader cache) | 67 tok (0 reused) | **2,683.9–2,701.0 ms** | **15.033–15.191 tok/s** |
| Retained expert cache (`R1` / `R3_long`) | 44 / 246 tok (0 reused) | **1,761.9–1,788.7 / 8,300.0–8,339.2 ms** | **18.885–18.961 / 16.693–16.736 tok/s** |
| Exact-prefix hit in Direct RAM (`R2` / `R4_long`) | 44 / 246 tok (100% reused) | **18.5–18.7 / 20.1–20.2 ms** | **34.428–34.664 / 32.578–33.035 tok/s** (**39.861 / 38.891 tok/s** 0-miss warm) |
| Post-restart cold-RAM NVMe SSD prefix hit (canonical `128–224` / exact `246` tok) | 138–461 tok (`ssd_load_ms ~62.9 ms`) | **84.6–160.2 ms** (exact / +1 tok) | **32.6–39.9 tok/s** |
| Shared-prefix hit (`R5_long_shared_prefix`) | 241 tok (192 reused) | **1,802.5–1,816.2 ms** | **17.531–17.630 tok/s** |
| Single-turn mean / warm-exact mean | 6 single-turn cases | — | **22.537–22.616 / 28.146–28.322 tok/s** (cold SSD) · **22.617 / 28.335 tok/s** (warm SSD) |
| Interleaved 2-session multi-turn (6 turns) | 876 / 1,344 reused (1,164 warm SSD) | **14,454.0–14,460.3 ms** (**6,121.1 ms** warm SSD) | **18.472–18.568 tok/s** |
| 761-token long prefill (`LP2`) & recovery (`LP3` / `LP4`) | 761 tok -> 49 / 50 tok | **21,877.0–21,903.9 ms** (**34.74–34.79 tok/s**, **`+24.8%`**) | **17.946–18.118 / 19.417–19.485 tok/s** |
| Full 17-request HTTP suite total | 17 requests | — | **95,061.6–95,101.9 ms** (cold SSD, **`-9,848.3 to -9,888.7 ms / -9.4%`**) · **81,911.1 ms** (warm SSD, **`-5,052.9 ms / -5.8%`**) |

> **Measurement notes:** Decode rate is `(generated_tokens - 1) * 1000 / decode_ms`; prefill, TTFT, and whole-request latency are separate metrics, and cache regimes are not interchangeable. The runtime profile uses quantized weights (`Q2_K`/`Q2_0` routed experts and quantized resident weights) with floating-point activations/KV/recurrent state and 6-expert cache-aware routing (not unmodified BF16 inference). These cohorts are bounded single-console measurements, not a general quality or sustained-service guarantee.

### OpenAI-Compatible API & Host Checks

Headless endpoints (no DualSense controller or local TV chat UI required; details in [application and monitor](docs/application.md)):

* `GET /health` & `GET /api/status` — readiness, `n_ctx`, queue state, prefix/expert/shader cache, startup timings, zero-copy I/O, and Wave64 shader/fusion telemetry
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
| PS5 Vulkan driver | `akiba-tokyo-jp/PS5-Vulkan-Inference` (`9c4bcc0e56b4473007485488831e12e3cc5ac7d3`, profile `cumulative-compute-gl2-cache-fastwait`, Blake3 `RADV_PS5_PROFILE_CACHE_ID`-isolated persistent shader cache) |

Full lock metadata: [`native/qwen_flash_next/dependencies.lock.json`](native/qwen_flash_next/dependencies.lock.json) · Driver contract: [driver integration](docs/driver-integration.md) · Maintenance: [branch policy](docs/repository-maintenance.md).

* [`native/app/`](native/app/) — Headless OpenAI server, inference engine, Wave64 compute shaders, tiered prefix/expert caches, zero-copy bundle I/O, Vulkan prefill pipeline, PLE fusion, and monitor
* [`native/qwen_flash_next/`](native/qwen_flash_next/) & [`patches/llama/`](patches/llama/) — Startup/identity/lifecycle contracts and engine patches
* [`tools/`](tools/) & [`tests/`](tests/) — `build_openai_api_server.py`, validation tools, and host/C++20 unit tests
* [`config/`](config/), [`web/`](web/) & [`docs/`](docs/README.md) — Guarded defaults, read-only browser monitor, and maintained technical documentation

Project-authored code is [MIT licensed](LICENSE); model weights follow separate Qwen terms, and third-party components retain their notices ([dependencies and licenses](docs/dependencies-and-licenses.md)). Unofficial community research project, unaffiliated with Sony or Qwen. See [CONTRIBUTING.md](CONTRIBUTING.md).

---

## 日本語

1台の **PlayStation 5** 上で **Qwen3.8-Flash-Next** をネイティブ実行する実験的推論ランタイムおよびヘッドレス **OpenAI互換 HTTP/SSE APIサーバー**（Title `PPSA99191`、デフォルトポート `8086`、`n_ctx = 2048`）です。

NVMe SSDからのゼロコピーMoE Expertストリーミング、GDDR6共有メモリ上の3,968スロット常駐キャッシュ、およびDirect RAM＋NVMe SSDの2階層Prefixキャッシュを組み合わせ、PS5本体上の `llama.cpp` / GGML VulkanバックエンドとPS5 RADVドライバで推論を実行します。モデル重み・実行バイナリ・SDK・非公開provenance入力は本リポジトリに含まれず、[`config/development.json`](config/development.json) の実機実行・デプロイフラグは無効のまま維持されています。詳細は [ドキュメント案内](docs/README.md) を参照してください。

### 現在のランタイム構成（`f1_f2_f4_wave64_fusion_ub128_async_uma64m`）

* **100% ゼロコピー NVMe -> GDDR6 MoEストリーミング＆3,968スロットSLRU起動プリウォーム**（`native/app/direct_gpu_bundle_io.inc`, `native/app/moe_residency_codec.h`, `native/app/scheduler_slot_maps.h`, `native/app/resident_output_q8_cache_reset.h`）：3バンク構成のDirect-RAM MoEキャッシュ `3,968` スロット（合計 `5.68 GiB`、各バンク `<= 1.987 GiB < 2.00 GiB`）に `part-000..065` とプライマリホットExpertファイル3本の全69 FDを捕捉（`fallback_bundles = 0`）し、`O_DIRECT` `preadv` 散布DMAで `HostVisible | HostCoherent | DeviceLocal` Vulkanキャッシュバンクへ直接転送します。メインスレッド自身のストライプ0実行・個別CV起床（最大8並列）・連続LBAストライピングに加え、稼働中のSLRUテーブル（`moe-residency.bin`）から起動時に **3,728〜3,731 / 3,968スロット（5.47 GiB）を約1.83秒（約3.07 GB/s）** で一括プリウォームし、`SchedulerSlotMaps` の単一転送初期化およびGPUアイドル時における未変更スロットマップ同期スキップを行います。
* **レイヤメジャー `n_ubatch = 128` カノニカル32分割Prefill ＆ 動的枠制御 Direct RAM ＋ 12スロット NVMe SSD 階層化Prefixキャッシュ**（`native/app/qwen_vk_fused_hooks.inc`, `native/app/qwen_api_optim.h`, `native/app/qwen_api_tail.inc`, `native/app/openai_server.h`）：`n_batch = 256, n_ubatch = 128` により長文Prefill時の48層MoEルーティング・SSDバリア遷移回数を1/4に削減（761トークン `LP2` で **34.74〜34.85 tok/s**、**`+24.8%`** 高速化）しつつ、ゼロノードのリンク時ラッパで `mul_mat` / `mul_mat_id` / `flash_attn` を32トークンカノニカル単位にインプレーススライス実行し、中間チャンク（`n_outputs == 0`）の248,320行LM-head射影を完全スキップします。1 GiB Direct / 264 MiB FlexibleのOS予備領域を厳守してRAMスロット数を自動確保（`n_batch = 256` 下で4スロット確保、17リクエスト完走後も `1,038.9 MiB` Direct / `419.0 MiB` Flexible空き維持）し、下位のFNV-1a検証付き12スロットNVMe SSDストア（`px-00..11.bin`、`canon_chunk = 128`、`100 ms` アイドル時非同期保存・推論中オーバーヘッド `0 ms`）と連携します。
* **PS5 `gfx1013` Wave64 専用シェーダ群（全25本）＆融合Gated DeltaNet実行**（`native/app/ps5_*.comp`, `native/app/qwen_vk_fused_hooks.inc`, `native/app/ple_precast_fusion.inc`, `tools/build_openai_api_server.py`）：
  * **SPIR-V検証済みWave64シェーダ25本**：全36層GDNの再帰状態更新をインプレース融合する `ps5_gdn_inplace.comp`（約225 MiB/トークンのGDDR6状態コピーと36回の `CPY` を削減）、5ノードのGDN減衰・βゲート計算を1ディスパッチ化する `ps5_gdn_gates.comp`、2バリア `rms_norm(128) * silu(gate)` 融合 `ps5_rms_norm_gated128.comp` の3種GDN融合パイプラインに加え、0-ULPデュアル完全一致 `topk_moe_f32` 融合ルーター、疎タイル `matmul_id` 非アクティブ列カリング、均一Wave64 `Q8_0`/`Q4_0`/`Q2_0`/`Q2_K`/`F32` `mul_mat_vec`、`ncols <= 128` および `ncols == 2560`（RDNA2 32 KiB SQC命令キャッシュに収まる24 KiB SPIR-V）特化 `rms_norm`、`l2_norm`、0バリア `sum_rows`。
  * **グラフ＆メモリ最適化**：`build_rs` における再帰・畳み込み状態のゼロコピーインプレースView化（約235 MiB/トークンのGDDR6コピーと109回の `get_rows` を削減）、`build_hc_mix` / `build_ple` / `build_qsa_sel` にわたるDecode時冗長 `GGML_OP_CONT`（`CPY`）444回/トークン除去、全12層QSAフルアテンションの6ノード単一番兵 `(n_kv + 1)` マスク散布、同一入力・隣接常駐 `Q8_0`/`Q4_0` 重み6種（156ペア/トークン、追加VRAM `0 B`）のDecode時ゼロコピー結合、PLE `conv1d` 重みの永続F32キャッシュ、1行/0行Prefillロジットクロッピング、未使用 `n_rs_seq = 0` によるDirect VRAM **+112 MiB** 解放。
* **非同期Decode末尾オーバーラップ・64 MiB直接UMA読み出し・ランタイムFLOP分割ゼロ＆`16,384` セット永続 `VkDescriptorSet` キャッシュ**（`native/app/uma_stream_read.h`, `native/app/vk_prefill_pipeline.h`, `native/driver/kick_impl32.c`, `tools/build_openai_api_server.py`, `native/app/qwen_api_tail.inc`）：起動時に `16,384` セットの2区画 `VkDescriptorSet` テーブル（`Decode [0..4095]`・`Prefill [4096..16383]`）を事前確保して49分割フォワードパス全体で記述子を保持するとともに、単一Submit化されたDecode末尾GPU実行とCPUサンプリング処理の非同期オーバーラップ（`DecodeAsyncGuard` フェンススピン待機）、`64 MiB` へのAVX2 `VMOVNTDQA` 非時間的UMA直接読み出し拡大（実行時チェックポイントステージング `0` 回）、ランタイムFLOP分割の完全撤廃（実行時 `vk_flop_splits = 0`）、AGC Kickスレッドの `1.0 ms` ロックフリースピン待機を組み合わせます。
* **PS5 RADV Computeキュー最適化・マイクロ待機フェンス同期＆プロファイル分離シェーダキャッシュ**（`cumulative-compute-gl2-cache-fastwait`）：初期 `1.5 ms` フェンススピン時の `32x pause` ペーシングと `50 us` マイクロスリープ、非グラフィックスComputeキューのCB/DB EOP待機省略とバリア間の共有4 MiB `GL2` 保持、軽量 `BOTTOM_OF_PIPE_TS` 完了 `GCR`、およびBlake3 `RADV_PS5_PROFILE_CACHE_ID` で分離された永続パイプラインキャッシュ（ウォーム再起動時 **137 / 137 ヒット**・ミス `0`）。

過去の最適化ステージの変遷・比較データ・不採用候補の記録は [performance and validation](docs/performance.md) および [project status](docs/project-status.md) を参照してください。

### 現在のパフォーマンス

PS5実機1台における17リクエストHTTPベンチマーク計測値（`qwen3.8-flash-next`、`n_ctx = 2048`、**17/17 Greedyトークン完全一致**）：

| ワークロード条件 | プロンプト / 再利用トークン | Prefill 時間 | Decode 速度 / スイート総時間 |
| --- | --- | ---: | ---: |
| 起動直後初回リクエスト（`R0_cold`、MoEプリウォーム＋ウォームシェーダキャッシュ） | 67 tok（再利用 0） | **2,683.9〜2,701.0 ms** | **15.033〜15.191 tok/s** |
| Retained（Expert保持・新規質問 `R1` / `R3_long`） | 44 / 246 tok（再利用 0） | **1,761.9〜1,788.7 / 8,300.0〜8,339.2 ms** | **18.885〜18.961 / 16.693〜16.736 tok/s** |
| Direct RAM Exact-prefix ヒット（`R2` / `R4_long`） | 44 / 246 tok（100% 再利用） | **18.5〜18.7 / 20.1〜20.2 ms** | **34.428〜34.664 / 32.578〜33.035 tok/s**（ミス0時 **39.861 / 38.891 tok/s**） |
| 再起動直後（Direct RAM空）NVMe SSD Prefix復元ヒット（`128〜224` カノニカル / `246` 完全一致） | 138〜461 tok（`ssd_load_ms ~62.9 ms`） | **84.6〜160.2 ms**（完全一致 / +1 tok） | **32.6〜39.9 tok/s** |
| Shared-prefix ヒット（`R5_long_shared_prefix`） | 241 tok（192 再利用） | **1,802.5〜1,816.2 ms** | **17.531〜17.630 tok/s** |
| 単発6条件 平均 / Warm・Exact 平均 | 単発 6 ケース | — | **22.537〜22.616 / 28.146〜28.322 tok/s**（SSD空）・**22.617 / 28.335 tok/s**（SSDウォーム） |
| 2セッション交互マルチターン（計6ターン） | 追従 876 / 1,344 tok 再利用（SSDウォーム時 1,164） | **14,454.0〜14,460.3 ms**（SSDウォーム時 **6,121.1 ms**） | **18.472〜18.568 tok/s** |
| 761トークン長文Prefill（`LP2`）＆ 回復（`LP3` / `LP4`） | 761 tok -> 49 / 50 tok | **21,877.0〜21,903.9 ms**（**34.74〜34.79 tok/s**、**`+24.8%`**） | **17.946〜18.118 / 19.417〜19.485 tok/s** |
| 17リクエスト HTTPスイート総実行時間 | 全 17 リクエスト | — | **95,061.6〜95,101.9 ms**（SSD空、**`-9,848.3〜-9,888.7 ms / -9.4%`**）・**81,911.1 ms**（SSDウォーム、**`-5,052.9 ms / -5.8%`**） |

> **計測に関する注記：** Decode速度は `(generated_tokens - 1) * 1000 / decode_ms` で算出しており、Prefill・TTFT・リクエスト総時間とは分離して計測しています（キャッシュ条件の異なる数値は混同できません）。本プロファイルは量子化重み（`Q2_K`/`Q2_0` Expertおよび量子化常駐重み、活性化・KV・再帰状態は浮動小数点）およびキャッシュ認識6-Expertルーティングを使用しており、無変更の元BF16精度推論ではありません。数値はPS5実機1台での限定条件下の検証値であり、汎用的な応答品質や常時稼働サービスを保証するものではありません。

### OpenAI互換API・ホスト検証コマンド

コントローラやローカルチャットUI不要のヘッドレスAPIを提供します（仕様詳細は [application and monitor](docs/application.md)）：

* `GET /health`・`GET /api/status` — 稼働状態、`n_ctx`、Prefix/Expert/Shaderキャッシュ統計、起動フェーズ時間、ゼロコピーI/O・Wave64シェーダ/融合テレメトリ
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
* **PS5 Vulkan ドライバ**：`akiba-tokyo-jp/PS5-Vulkan-Inference`（`9c4bcc0e56b4473007485488831e12e3cc5ac7d3`、`cumulative-compute-gl2-cache-fastwait`、`RADV_PS5_PROFILE_CACHE_ID` によるBlake3プロファイル分離型永続シェーダキャッシュ対応）— 詳細は [`dependencies.lock.json`](native/qwen_flash_next/dependencies.lock.json) と [driver integration](docs/driver-integration.md) を参照
* **主要ディレクトリ**：[`native/app/`](native/app/)（OpenAIサーバー・エンジン・Wave64シェーダ・階層キャッシュ・ゼロコピーI/O）、[`native/qwen_flash_next/`](native/qwen_flash_next/)・[`patches/llama/`](patches/llama/)（起動/整合性契約・エンジンパッチ）、[`tools/`](tools/)・[`tests/`](tests/)（ビルダー・単体テスト）、[`config/`](config/)・[`web/`](web/)・[`docs/`](docs/README.md)（設定・読み取り専用モニタ・技術文書、[ブランチ運用方針](docs/repository-maintenance.md)）
* **ライセンス**：本プロジェクト作成コードは [MIT License](LICENSE)、モデル重みはQwenライセンス規約、サードパーティ製コンポーネントは各ライセンスに従います（[dependencies and licenses](docs/dependencies-and-licenses.md)）。SonyおよびQwenとは無関係の非公式コミュニティ研究プロジェクトです（[CONTRIBUTING.md](CONTRIBUTING.md)）。
