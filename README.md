# PS5 Qwen Flash Next

**[English](#english) | [日本語](#日本語)**

---

## English

Experimental **Qwen3.8-Flash-Next** inference runtime and standalone headless **OpenAI-compatible HTTP/SSE server** running natively on a single **PlayStation 5** (Title `PPSA99191`, port `8086`, `n_ctx = 2048`).

Inference runs directly on the console via a pinned `llama.cpp` / GGML Vulkan backend and PS5 RADV driver, combining NVMe SSD zero-copy MoE expert streaming with a 3,712-slot GDDR6 unified-memory expert cache and a tiered Direct-RAM + NVMe SSD prefix cache. Model weights, native binaries, SDKs, and private provenance inputs are supplied separately, and committed console execution/deployment flags in [`config/development.json`](config/development.json) remain disabled. Start with the [documentation guide](docs/README.md).

### Current Runtime Architecture (`g1_g4_inplace_rs_and_zero_copy_views`)

* **100% Zero-Copy NVMe -> GDDR6 MoE Streaming & 3,712-Slot SLRU Pre-Warm** (`native/app/direct_gpu_bundle_io.inc`, `native/app/moe_residency_codec.h`, `native/app/scheduler_slot_maps.h`): streams `Q2_K`/`Q2_0` routed experts across all 69 bundle descriptors (`part-000..065` + 3 primary hot-expert files, `fallback_bundles = 0`) directly into canary-verified `HostVisible | HostCoherent | DeviceLocal` Vulkan cache banks via `O_DIRECT` `preadv` scatter-DMA, using main-thread stripe execution, selective `<= 8`-core per-worker wakeups, and contiguous-LBA striping. Persists hot SLRU residency (`moe-residency.bin`) and pre-warms **3,491 / 3,712 slots (5.11 GiB) in ~1.71 s (~3.07 GB/s)** at startup with single-upload `SchedulerSlotMaps` priming and unchanged slot-map skip on all-hit layers.
* **Tiered 6-Slot Direct-RAM + 12-Slot NVMe SSD Prefix Cache** (`native/app/qwen_api_optim.h`, `native/app/openai_server.h`): caches canonical 32-token, exact-prompt, and `kpool`-aligned turn-end sequence checkpoints in PS5 Direct memory (1 GiB reserve floor) backed by an FNV-1a-verified 12-slot NVMe SSD tier (`px-00..11.bin`, persisted asynchronously on `100 ms` idle ticks with `0 ms` burst overhead), restoring 246-token exact prefixes across restarts in **~84–86 ms**.
* **PS5 `gfx1013` Wave64 Compute Shaders & Fused Graph Execution** (`native/app/ps5_*.comp`, `native/app/ple_precast_fusion.inc`, `tools/build_openai_api_server.py`):
  * **18 SPIR-V-validated Wave64 shaders**: 0-ULP dual-exact fused `topk_moe_f32` router, sparse-tile `matmul_id` active-column culling, uniform-Wave64 `Q8_0` `mul_mat_vec`, specialized `ncols <= 128` (2-barrier) and `ncols == 2560` (5-block VGPR-reusing, 24 KiB SPIR-V fitting RDNA2's 32 KiB SQC I-cache) `rms_norm`, `l2_norm`, and 0-barrier `sum_rows`.
  * **Graph & memory optimizations**: zero-copy in-place `build_rs` Gated DeltaNet recurrent/conv state view (`~235 MiB`/token GDDR6 copy traffic and 109 `get_rows` dispatches saved), 444 fewer `GGML_OP_CONT` (`CPY`) dispatches per decode token across `build_hc_mix`, `build_ple`, and `build_qsa_sel`, 6-node `(n_kv + 1)` single-sentinel QSA selection mask across all 12 full-attention layers, zero-copy `n_tokens == 1` joining of 6 adjacent resident `Q8_0`/`Q4_0` projection pairs (156 matvecs saved/token, 0 extra VRAM bytes), persistent F32 PLE `conv1d` tap cache, 1-row prefill logit cropping, and `n_rs_seq = 0` (+112 MiB Direct VRAM freed).
* **Zero-Submit UMA Synchronization & Pipelined Execution** (`native/app/uma_stream_read.h`, `native/app/vk_prefill_pipeline.h`, `native/app/completed_expert_routes.cpp`, `native/app/qwen_api_tail.inc`): idle-GPU AVX2 `VMOVNTDQA` non-temporal UMA reads and synchronous `sel`/`slot_map` transfers, serialized FLOPs-cap reset keeping merged ~100-node decode layer splits in one command buffer, pipelined Vulkan submissions on multi-token (`>= 4`) prefill batches, and request-scoped GPU lifecycle/journal boundaries.
* **PS5 RADV Compute Queue & Profile-Scoped Shader Cache** (`cumulative-compute-gl2-cache`): omits non-graphics compute queue CB/DB EOP waits and retains shared 4 MiB `GL2` across GPU-internal compute barriers, uses lightweight `BOTTOM_OF_PIPE_TS` completion `GCR`, and isolates persistent shader/pipeline caches by Blake3 `RADV_PS5_PROFILE_CACHE_ID` (**139 / 139** warm hits, `0` misses).

Historical optimization stages, benchmark progression, and excluded trials are documented in [performance and validation](docs/performance.md) and [project status](docs/project-status.md).

### Current Performance

Measured on a single PS5 (`qwen3.8-flash-next`, `n_ctx = 2048`, 17-request HTTP benchmark suite, **17/17 exact greedy token parity**):

| Workload regime | Prompt / reuse | Prefill | Decode rate / suite total |
| --- | --- | ---: | ---: |
| First request after restart (`R0_cold`, pre-warmed MoE + warm shader cache) | 67 tok (0 reused) | **3,122.1–3,124.8 ms** | **14.613–14.692 tok/s** |
| Retained expert cache (`R1` / `R3_long`) | 44 / 246 tok (0 reused) | **1,790.3–1,806.6 / 9,916.9 ms** | **18.075–18.184 / 15.841 tok/s** |
| Exact-prefix hit in Direct RAM (`R2` / `R4_long`) | 44 / 246 tok (100% reused) | **17.9–19.4 / 20.1 ms** | **32.445–32.723 / 31.573 tok/s** (**36.082–36.434 tok/s** 0-miss warm) |
| Post-restart cold-RAM NVMe SSD prefix hit (`R3` / `R4_long`) | 246 tok (100% SSD restored) | **84.6–88.2 ms** | **31.6–36.4 tok/s** |
| Shared-prefix hit (`R5_long_shared_prefix`) | 241 tok (192 reused) | **1,923.6 ms** | **16.517–17.166 tok/s** |
| Single-turn mean / warm-exact mean | 6 single-turn cases | — | **21.537 / 26.845 tok/s** (cold SSD) · **22.259–22.273 / 28.657 tok/s** (warm SSD) |
| Interleaved 2-session multi-turn (6 turns) | 876 / 1,344 reused (1,248 warm 12-slot SSD) | **17,101.3 ms** (**3,663.6–3,671.1 ms** warm 12-slot SSD) | **17.677–18.036 tok/s** |
| 761-token long prefill (`LP2`) & recovery (`LP3` / `LP4`) | 761 tok -> 49 / 50 tok | **28,208.4 ms** (**26.98 tok/s**) | **17.187 / 19.268 tok/s** |
| Full 17-request HTTP suite total | 17 requests | — | **86,900.3 ms** (steady-state 12-slot SSD) · **108,722.1 ms** (cold SSD, `-963.2 ms`) |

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
| PS5 Vulkan driver | `akiba-tokyo-jp/PS5-Vulkan-Inference` (`d03eaf7e66a2595517e17b1b7bbc02823625d8b0`, profile `cumulative-compute-gl2-cache`, Blake3 `RADV_PS5_PROFILE_CACHE_ID`-isolated persistent shader cache) |

Full lock metadata: [`native/qwen_flash_next/dependencies.lock.json`](native/qwen_flash_next/dependencies.lock.json) · Driver contract: [driver integration](docs/driver-integration.md) · Maintenance: [branch policy](docs/repository-maintenance.md).

* [`native/app/`](native/app/) — Headless OpenAI server, inference engine, Wave64 compute shaders, tiered prefix/expert caches, zero-copy bundle I/O, Vulkan prefill pipeline, PLE fusion, and monitor
* [`native/qwen_flash_next/`](native/qwen_flash_next/) & [`patches/llama/`](patches/llama/) — Startup/identity/lifecycle contracts and engine patches
* [`tools/`](tools/) & [`tests/`](tests/) — `build_openai_api_server.py`, validation tools, and host/C++20 unit tests
* [`config/`](config/), [`web/`](web/) & [`docs/`](docs/README.md) — Guarded defaults, read-only browser monitor, and maintained technical documentation

Project-authored code is [MIT licensed](LICENSE); model weights follow separate Qwen terms, and third-party components retain their notices ([dependencies and licenses](docs/dependencies-and-licenses.md)). Unofficial community research project, unaffiliated with Sony or Qwen. See [CONTRIBUTING.md](CONTRIBUTING.md).

---

## 日本語

1台の **PlayStation 5** 上で **Qwen3.8-Flash-Next** をネイティブ実行する実験的推論ランタイムおよびヘッドレス **OpenAI互換 HTTP/SSE APIサーバー**（Title `PPSA99191`、デフォルトポート `8086`、`n_ctx = 2048`）です。

NVMe SSDからのゼロコピーMoE Expertストリーミング、GDDR6共有メモリ上の3,712スロット常駐キャッシュ、およびDirect RAM＋NVMe SSDの2階層Prefixキャッシュを組み合わせ、PS5本体上の `llama.cpp` / GGML VulkanバックエンドとPS5 RADVドライバで推論を実行します。モデル重み・実行バイナリ・SDK・非公開provenance入力は本リポジトリに含まれず、[`config/development.json`](config/development.json) の実機実行・デプロイフラグは無効のまま維持されています。詳細は [ドキュメント案内](docs/README.md) を参照してください。

### 現在のランタイム構成（`g1_g4_inplace_rs_and_zero_copy_views`）

* **100% ゼロコピー NVMe -> GDDR6 MoEストリーミング＆3,712スロットSLRU起動プリウォーム**（`native/app/direct_gpu_bundle_io.inc`, `native/app/moe_residency_codec.h`, `native/app/scheduler_slot_maps.h`）：`part-000..065` とプライマリホットExpertファイル3本の全69 FDを捕捉し（`fallback_bundles = 0`）、`O_DIRECT` `preadv` 散布DMAで `HostVisible | HostCoherent | DeviceLocal` Vulkanキャッシュバンクへ直接転送します。メインスレッド自身のストライプ0実行・必要最小限の個別CV起床（最大8並列＝PS5物理8コア一致）・連続LBAストライピングに加え、稼働中のSLRUテーブル（`moe-residency.bin`）から起動時に **3,491 / 3,712スロット（5.11 GiB）を約1.71秒（約3.07 GB/s）** で一括プリウォームし、`SchedulerSlotMaps` の単一転送初期化および全ヒット層の転送スキップを行います。
* **6スロット Direct RAM ＋ 12スロット NVMe SSD 階層化Prefixキャッシュ**（`native/app/qwen_api_optim.h`, `native/app/openai_server.h`）：1 GiBのDirectメモリ予備領域を保持しつつ、32トークンカノニカル境界・完全一致・`kpool` 境界Turn-endのシーケンス状態をキャッシュします。下位のFNV-1a検証付き12スロットNVMe SSDストア（`px-00..11.bin`、`100 ms` アイドル時非同期保存・推論中オーバーヘッド `0 ms`）により、プロセス再起動後でも246トークン長文Prefixを **約84〜86 ms** で即時復元します。
* **PS5 `gfx1013` Wave64 専用シェーダ群＆融合グラフ実行**（`native/app/ps5_*.comp`, `native/app/ple_precast_fusion.inc`, `tools/build_openai_api_server.py`）：
  * **SPIR-V検証済みWave64シェーダ18本**：0-ULPデュアル完全一致 `topk_moe_f32` 融合ルーター、疎タイル `matmul_id` 非アクティブ列カリング、均一Wave64 `Q8_0` `mul_mat_vec`、`ncols <= 128`（2バリア）および `ncols == 2560`（5ブロック展開・VGPR再利用・RDNA2 32 KiB SQC命令キャッシュに収まる24 KiB SPIR-V）特化 `rms_norm`、`l2_norm`、0バリア `sum_rows`。
  * **グラフ＆メモリ最適化**：`build_rs` におけるGDN再帰・畳み込み状態のゼロコピーインプレースView化（約235 MiB/トークンのGDDR6コピーと109回の `get_rows` を削減）、`build_hc_mix` / `build_ple` / `build_qsa_sel` にわたるDecode時冗長 `GGML_OP_CONT`（`CPY`）444回/トークン除去、全12層QSAフルアテンションの6ノード単一番兵 `(n_kv + 1)` マスク散布、同一入力・隣接常駐 `Q8_0`/`Q4_0` 重み6種（156ペア/トークン、追加VRAM `0 B`）のDecode時ゼロコピー結合、PLE `conv1d` 重みの永続F32キャッシュ、1行Prefillロジットクロッピング、未使用 `n_rs_seq = 0` によるDirect VRAM **+112 MiB** 解放。
* **ゼロSubmit UMA同期＆非同期Prefillパイプライン**（`native/app/uma_stream_read.h`, `native/app/vk_prefill_pipeline.h`, `native/app/completed_expert_routes.cpp`, `native/app/qwen_api_tail.inc`）：GPUアイドル時のAVX2 `VMOVNTDQA` 非時間的UMA読み出しと `sel`／`slot_map` 直接転送、直列Decode分割境界のFLOP上限リセットによる単一コマンドバッファ実行、4トークン以上のPrefillバッチにおけるCPU記録・GPU実行オーバーラップ、およびリクエスト単位へのGPU境界・ジャーナル `fsync` 集約。
* **PS5 RADV Computeキュー最適化＆プロファイル分離シェーダキャッシュ**（`cumulative-compute-gl2-cache`）：非グラフィックスComputeキューの不要なCB/DB EOP待機省略とバリア間の共有4 MiB `GL2` 保持、軽量 `BOTTOM_OF_PIPE_TS` 完了 `GCR`、およびBlake3 `RADV_PS5_PROFILE_CACHE_ID` で分離された永続パイプラインキャッシュ（ウォーム再起動時 **139 / 139 ヒット**・ミス `0`）。

過去の最適化ステージの変遷・比較データ・不採用候補の記録は [performance and validation](docs/performance.md) および [project status](docs/project-status.md) を参照してください。

### 現在のパフォーマンス

PS5実機1台における17リクエストHTTPベンチマーク計測値（`qwen3.8-flash-next`、`n_ctx = 2048`、**17/17 Greedyトークン完全一致**）：

| ワークロード条件 | プロンプト / 再利用トークン | Prefill 時間 | Decode 速度 / スイート総時間 |
| --- | --- | ---: | ---: |
| 起動直後初回リクエスト（`R0_cold`、MoEプリウォーム＋ウォームシェーダキャッシュ） | 67 tok（再利用 0） | **3,122.1〜3,124.8 ms** | **14.613〜14.692 tok/s** |
| Retained（Expert保持・新規質問 `R1` / `R3_long`） | 44 / 246 tok（再利用 0） | **1,790.3〜1,806.6 / 9,916.9 ms** | **18.075〜18.184 / 15.841 tok/s** |
| Direct RAM Exact-prefix ヒット（`R2` / `R4_long`） | 44 / 246 tok（100% 再利用） | **17.9〜19.4 / 20.1 ms** | **32.445〜32.723 / 31.573 tok/s**（ミス0時 **36.082〜36.434 tok/s**） |
| 再起動直後（Direct RAM空）NVMe SSD Prefix復元ヒット（`R3` / `R4_long`） | 246 tok（SSD 100% 復元） | **84.6〜88.2 ms** | **31.6〜36.4 tok/s** |
| Shared-prefix ヒット（`R5_long_shared_prefix`） | 241 tok（192 再利用） | **1,923.6 ms** | **16.517〜17.166 tok/s** |
| 単発6条件 平均 / Warm・Exact 平均 | 単発 6 ケース | — | **21.537 / 26.845 tok/s**（SSD空）・**22.259〜22.273 / 28.657 tok/s**（SSDウォーム） |
| 2セッション交互マルチターン（計6ターン） | 追従 876 / 1,344 tok 再利用（12スロットSSD定常時 1,248） | **17,101.3 ms**（12スロットSSD定常時 **3,663.6〜3,671.1 ms**） | **17.677〜18.036 tok/s** |
| 761トークン長文Prefill（`LP2`）＆ 回復（`LP3` / `LP4`） | 761 tok -> 49 / 50 tok | **28,208.4 ms**（**26.98 tok/s**） | **17.187 / 19.268 tok/s** |
| 17リクエスト HTTPスイート総実行時間 | 全 17 リクエスト | — | **86,900.3 ms**（12スロットSSD定常）・**108,722.1 ms**（SSD空、`-963.2 ms`） |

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
* **PS5 Vulkan ドライバ**：`akiba-tokyo-jp/PS5-Vulkan-Inference`（`d03eaf7e66a2595517e17b1b7bbc02823625d8b0`、`cumulative-compute-gl2-cache`、`RADV_PS5_PROFILE_CACHE_ID` によるBlake3プロファイル分離型永続シェーダキャッシュ対応）— 詳細は [`dependencies.lock.json`](native/qwen_flash_next/dependencies.lock.json) と [driver integration](docs/driver-integration.md) を参照
* **主要ディレクトリ**：[`native/app/`](native/app/)（OpenAIサーバー・エンジン・Wave64シェーダ・階層キャッシュ・ゼロコピーI/O）、[`native/qwen_flash_next/`](native/qwen_flash_next/)・[`patches/llama/`](patches/llama/)（起動/整合性契約・エンジンパッチ）、[`tools/`](tools/)・[`tests/`](tests/)（ビルダー・単体テスト）、[`config/`](config/)・[`web/`](web/)・[`docs/`](docs/README.md)（設定・読み取り専用モニタ・技術文書、[ブランチ運用方針](docs/repository-maintenance.md)）
* **ライセンス**：本プロジェクト作成コードは [MIT License](LICENSE)、モデル重みはQwenライセンス規約、サードパーティ製コンポーネントは各ライセンスに従います（[dependencies and licenses](docs/dependencies-and-licenses.md)）。SonyおよびQwenとは無関係の非公式コミュニティ研究プロジェクトです（[CONTRIBUTING.md](CONTRIBUTING.md)）。
