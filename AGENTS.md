# Project instructions

Write documentation, diagrams, comments, program messages and new commit/PR
descriptions in English. Keep conversation in the owner's language. Preserve
technical identifiers and third-party legal notices.

## Current baseline and navigation

Read [current status](docs/project-status.md) and [documentation](docs/README.md)
before interpreting dated reports (`*-202610*.md`, `*-202611*.md`).

`main` is the maintained source and documentation baseline. It builds the
standalone headless **OpenAI-compatible HTTP/SSE server**
(`native/app/openai_server.h`, `native/app/qwen_api_optim.h`,
`native/app/qwen_api_tail.inc`, `native/app/qwen_vk_fused_hooks.inc`,
`native/app/direct_gpu_bundle_io.inc`, `native/app/ps5_*.comp`,
`tools/build_openai_api_server.py`) targeting dedicated
PS5 Title `PPSA99191` (`PS5 Qwen Flash Next`, fixed model `qwen3.8-flash-next`,
`n_ctx = 2048`) under default runtime arm
**`f1_f2_f4_wave64_fusion_ub128_async_uma64m`**.

Complete optimization history, stage-by-stage comparisons, and excluded
candidates live in [performance and validation](docs/performance.md) and
[current status](docs/project-status.md). Non-integrated historical heads remain
preserved under `archive/20261105/…` tags; see
[branch policy](docs/repository-maintenance.md). A source merge is not automatic
console deployment.

AMPR/APR/PFS, Kraken and initializer investigation remains closed as failed.
Another source review does not reopen its consumed operations.

## Native integration invariants

* No reboot/recovery. Use one console IO owner and fresh observations for each
  changed scope.
* Preserve source-worker, lease, FD and GPU completion; ordinary close; original
  identity/deadline/canary checks and reserves. Never force uncertain release.
  Original cache/model floors remain 1154/7374.
* Preserve completed-model cohorts and consumed-window cursors. Low free pages
  or a refused launch cannot create a new actual read owner.
* Use `PS5-Vulkan-Inference`. Read its instructions/integration contract before a
  driver build or integration. Record source/profile/relink provenance. Current
  pinned selection in [`dependencies.lock.json`](native/qwen_flash_next/dependencies.lock.json):
  `9c4bcc0e56b4473007485488831e12e3cc5ac7d3` / `cumulative-compute-gl2-cache-fastwait`,
  with persistent shader/pipeline caches enabled only when isolated under Blake3
  `RADV_PS5_PROFILE_CACHE_ID` (`MESA_DISK_CACHE_DATABASE_EXCLUSIVE=1`).
* Separate hardware constraints from application policies. Price changed
  application resources; never call a policy bound a hardware impossibility.
* Keep committed execution/deployment/validation flags and CI disabled.
  Documentation and branch cleanup authorize no console request.

## Measurement and continuation

Use `(generated_tokens - 1) * 1000 / decode_ms`, separately for cold, retained,
and exact-prefix regimes. Keep TTFT, prefill, and whole-request latency separate.
Never combine unmatched percentages, relabel host checks as native results, or
infer broad quality from short tasks. Disclose precision, routing,
output-selection changes, and full F32 differences.

Assess at least two meaningful refinement scopes per optimization family before
closing improvement work. Reuse completed checks/cases; do not rerun unchanged
negatives as checks. Incomplete/ineligible is not measured slower. Preserve old
receipts rather than overwrite them. Tests must verify a material changed contract.
