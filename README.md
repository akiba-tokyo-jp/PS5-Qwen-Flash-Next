# PS5 Qwen Flash Next

**[English](#english) | [日本語](#日本語)**

---

## English

Experimental **Qwen3.8-Flash-Next** inference on a single **PlayStation 5** using NVMe SSD-streamed MoE experts, a bounded 3,712-slot unified-memory cache, and a standalone headless **OpenAI-compatible HTTP/SSE server** (Title `PPSA99191`, port `8086`, `n_ctx = 2048`).

Learned inference runs natively on the console via a pinned `llama.cpp`/GGML Vulkan backend and PS5 RADV driver; the host PC prepares quantized weights, builds the SELF executable, and runs verification suites. Model weights, native binaries, SDKs, and private provenance inputs are supplied separately, and committed console execution/deployment flags in [`config/development.json`](config/development.json) remain disabled. Start with the [documentation guide](docs/README.md).

### Key Optimizations (`d3b2_radv_non_gfx_compute_cb_db_and_gl2_elision`)

* **Non-graphics compute queue CB/DB EOP wait elision & barrier `GL2` retention** (`cumulative-compute-gl2`): detects non-graphics compute/transfer queues (`queue_family_index != 0` mapped onto `RADV_QUEUE_GENERAL` on PS5) to omit ~2,000 per-token unreachable 16-RB CB/DB metadata flushes, `CACHE_FLUSH_AND_INV_TS_EVENT` DRAM EOP polling stalls, and 4 MiB shared `GL2` wipes across GPU-internal compute barriers (lifting exact-prefix decode `R2`/`R4` to **24.420 / 24.680 tok/s**, **+12.0% / +13.0%**), on top of `cumulative-gl2-mid-split` light `BOTTOM_OF_PIPE_TS` completion `GCR` + mid-chain preamble `GL2` retention.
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
| Cold application cache (`R0_cold`) | 67 tok (0 reused) | **4,967.6 ms** | **11.813 tok/s** |
| Retained expert cache (`R1` / `R3_long`) | 44 / 246 tok (0 reused) | **1,922.2 / 10,369.9 ms** | **15.096 / 13.678 tok/s** |
| Exact-prefix hit (`R2` / `R4_long`) | 44 / 246 tok (100% reused) | **19.2 / 20.0 ms** | **24.420 / 24.680 tok/s** (+12.0% / +13.0% vs `N4B`) |
| Shared-prefix hit (`R5_long_shared_prefix`) | 241 tok (192 reused) | **2,026.8 ms** | **14.437 tok/s** |
| Single-turn mean / warm-exact mean | 6 single-turn cases | — | **17.354 / 21.179 tok/s** |
| Interleaved 2-session multi-turn (6 turns) | 876 / 1,344 follow-up tok reused | **17,947.7 ms** (-59.03%) | **15.188 tok/s** (`MT4` `17.215`, `MT6` `16.997`) |
| 761-token long prefill (`LP2`) & recovery (`LP3` / `LP4`) | 761 tok -> 49 / 50 tok | **29,460.3 ms** (**25.83 tok/s**) | **14.815 / 16.335 tok/s** |
| Full 17-request HTTP suite total | 17 requests | — | **119,476.8 ms** (-34.77% vs `183,169.0 ms`; `-3,229.6 ms` vs `N4B`) |

#### Underlying R1 + P1 engine baseline (`2026-11-02`, pre-OpenAI server)

| Request condition | Selected R1 + P1 decode rate |
| --- | ---: |
| Cold application cache | **10.437 tok/s** |
| Retained expert weights, reset request state | **12.173 tok/s** |
| Exact-prefix reuse | **13.218 tok/s** |

> **Measurement notes:** Decode rate is `(generated_tokens - 1) * 1000 / decode_ms`; prefill, TTFT, and whole-request latency are separate metrics, and cache regimes are not interchangeable. The runtime profile uses quantized weights (`Q2_K`/`Q2_0` routed experts and quantized resident weights) with floating-point activations/KV/recurrent state and 6-expert cache-aware routing (not unmodified BF16 inference). These cohorts are bounded single-console measurements, not a general quality or sustained-service guarantee.

### OpenAI-Compatible API & Host Checks

Headless endpoints (no DualSense controller or local TV chat UI required; details in [application and monitor](docs/application.md)):

* `GET /health` & `GET /api/status` — readiness, `n_ctx`, queue state, prefix/expert cache, zero-copy I/O, and PLE fusion telemetry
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
| PS5 Vulkan driver | `akiba-tokyo-jp/PS5-Vulkan-Inference` (`50651b28f43cd46dbfe6024dfa7974f408a877de`, profile `cumulative-compute-gl2`, persistent shader caches disabled) |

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

### 主な最適化構成（`d3b2_radv_non_gfx_compute_cb_db_and_gl2_elision`）

* **非グラフィックスComputeキュー CB/DB EOP待機省略＆バリア間 `GL2` 保持**（`cumulative-compute-gl2`）：PS5で `RADV_QUEUE_GENERAL` にマップされる非グラフィックスComputeキュー（`queue_family_index != 0`）を正確に判定し、トークンあたり約2,000回発生していた不要な16-RB CB/DBメタデータフラッシュ・`CACHE_FLUSH_AND_INV_TS_EVENT` DRAM EOPポーリング待機・4 MiB共有 `GL2` 全破棄を除去（Exact-prefix Decode `R2`/`R4` を **24.420 / 24.680 tok/s** へ+12.0% / +13.0%向上、`cumulative-gl2-mid-split` の軽量 `BOTTOM_OF_PIPE_TS` 完了 `GCR` ＋中間プリアンブル `GL2` 保持を含む）。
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
| Cold（起動直後・空キャッシュ `R0_cold`） | 67 tok（再利用 0） | **4,967.6 ms** | **11.813 tok/s** |
| Retained（Expert保持・新規質問 `R1` / `R3_long`） | 44 / 246 tok（再利用 0） | **1,922.2 / 10,369.9 ms** | **15.096 / 13.678 tok/s** |
| Exact-prefix ヒット（`R2` / `R4_long`） | 44 / 246 tok（100% 再利用） | **19.2 / 20.0 ms** | **24.420 / 24.680 tok/s**（`N4B` 比 **+12.0% / +13.0%**） |
| Shared-prefix ヒット（`R5_long_shared_prefix`） | 241 tok（192 再利用） | **2,026.8 ms** | **14.437 tok/s** |
| 単発6条件 平均 / Warm・Exact 平均 | 単発 6 ケース | — | **17.354 / 21.179 tok/s** |
| 2セッション交互マルチターン（計6ターン） | 追従 876 / 1,344 tok 再利用 | **17,947.7 ms**（-59.03%） | **15.188 tok/s**（`MT4` `17.215`、`MT6` `16.997`） |
| 761トークン長文Prefill（`LP2`）＆ 回復（`LP3` / `LP4`） | 761 tok -> 49 / 50 tok | **29,460.3 ms**（**25.83 tok/s**） | **14.815 / 16.335 tok/s** |
| 17リクエスト HTTPスイート総実行時間 | 全 17 リクエスト | — | **119,476.8 ms**（初期 `183,169.0 ms` 比 **-34.77%**、`N4B` 比 **`-3,229.6 ms`**） |

#### 基盤エンジン基準値 `R1 + P1`（`2026-11-02`、OpenAIサーバー統合前）

| リクエスト条件 | R1 + P1 Decode 速度 |
| --- | ---: |
| Cold（空キャッシュ） | **10.437 tok/s** |
| Retained（Expert保持・状態リセット） | **12.173 tok/s** |
| Exact-prefix 再利用 | **13.218 tok/s** |

> **計測に関する注記：** Decode速度は `(generated_tokens - 1) * 1000 / decode_ms` で算出しており、Prefill・TTFT・リクエスト総時間とは分離して計測しています（キャッシュ条件の異なる数値は混同できません）。本プロファイルは量子化重み（`Q2_K`/`Q2_0` Expertおよび量子化常駐重み、活性化・KV・再帰状態は浮動小数点）およびキャッシュ認識6-Expertルーティングを使用しており、無変更の元BF16精度推論ではありません。数値はPS5実機1台での限定条件下の検証値であり、汎用的な応答品質や常時稼働サービスを保証するものではありません。

### OpenAI互換API・ホスト検証コマンド

コントローラやローカルチャットUI不要のヘッドレスAPIを提供します（仕様詳細は [application and monitor](docs/application.md)）：

* `GET /health`・`GET /api/status` — 稼働状態、`n_ctx`、Prefix/Expertキャッシュ統計、ゼロコピーI/O・PLE融合テレメトリ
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
* **PS5 Vulkan ドライバ**：`akiba-tokyo-jp/PS5-Vulkan-Inference`（`50651b28f43cd46dbfe6024dfa7974f408a877de`、`cumulative-compute-gl2`、永続シェーダキャッシュ無効）— 詳細は [`dependencies.lock.json`](native/qwen_flash_next/dependencies.lock.json) と [driver integration](docs/driver-integration.md) を参照
* **主要ディレクトリ**：[`native/app/`](native/app/)（OpenAIサーバー・エンジン・各種キャッシュ/高速パス）、[`native/qwen_flash_next/`](native/qwen_flash_next/)・[`patches/llama/`](patches/llama/)（起動/整合性契約・エンジンパッチ）、[`tools/`](tools/)・[`tests/`](tests/)（ビルダー・単体テスト）、[`config/`](config/)・[`web/`](web/)・[`docs/`](docs/README.md)（設定・読み取り専用モニタ・技術文書、[ブランチ運用方針](docs/repository-maintenance.md)）
* **ライセンス**：本プロジェクト作成コードは [MIT License](LICENSE)、モデル重みはQwenライセンス規約、サードパーティ製コンポーネントは各ライセンスに従います（[dependencies and licenses](docs/dependencies-and-licenses.md)）。SonyおよびQwenとは無関係の非公式コミュニティ研究プロジェクトです（[CONTRIBUTING.md](CONTRIBUTING.md)）。
