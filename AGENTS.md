# Project instructions

Write documentation, diagrams, comments, program messages and new commit/PR
descriptions in English. Keep conversation in the owner's language. Preserve
technical identifiers and third-party legal notices.

## Current baseline and navigation

Read [current status](docs/project-status.md) and [documentation](docs/README.md)
before interpreting dated reports (`*-202610*.md`, `*-202611*.md`).

`main` is the maintained source and documentation baseline. On top of the
selected **R1 + P1** engine/driver profile, `main` integrates the standalone
headless **OpenAI-compatible HTTP/SSE server** (`native/app/openai_server.h`,
`native/app/qwen_api_optim.h`, `native/app/qwen_api_tail.inc`,
`tools/build_openai_api_server.py`) targeting dedicated PS5 Title `PPSA99191`
(`PS5 Qwen Flash Next`, fixed model `qwen3.8-flash-next`, `n_ctx = 2048`) with
the adopted **`2b_all_hit_layer_fastpath`** runtime stack. Non-integrated
historical heads remain preserved under `archive/20261105/…` tags; see
[branch policy](docs/repository-maintenance.md). A source merge is not automatic
console deployment.

## Selected evidence

* **Underlying engine/driver campaign (2026-11-02)**: R1/P1 selected; G1/Q1/Q2/Q3/I1/S1
  not selected after distinct refinements. Source/stream follow-ups complete.
  ST1/ST2 are ineligible under the selected Q8_1-disable policy.
* **OpenAI HTTP/SSE server campaigns (2026-12-07 to 2026-12-12)**: adopted
  single-worker resident expert-cache retention + 1-row prefill logit cropping
  (Stage 1), 6-slot PS5 Direct-memory `ModelCheckpoint` prefix/turn-end reuse
  with canonical 32-token boundary alignment (`1a_turn_end_multislot`), omission
  of validation-only per-token stage journal `write`/`fsync` + boundary-memory
  probes (`2a_light_stage_sync`), and lock-free inactive route-capture bypass
  plus all-cache-hit MoE layer slot-map skip (`2b_all_hit_layer_fastpath`),
  achieving **17/17** exact greedy parity across single-turn, interleaved
  2-session multi-turn and 761-token long-prefill recovery workloads.
* **Evaluated and excluded on live HTTP**: six Short-Tile shader variants, both
  Strata `ST3` cache-wait variants (`group`, `readback`), decode hot-expert
  freezing (`1b_decode_expert_freeze`), 1-pass F32 CPU greedy sampling
  (`2a2_direct_greedy_sampler`), next-layer relative SSD prefetch
  (`3a_relative_pread_prefetch`), cost-gated cache-only compact-rollback width-2
  speculative decode (`3b_cache_only_speculative`), and post-trunk `n_outputs = 0`
  mid-prefill short-circuit (`3c_zero_output_mid_prefill`). See
  [performance](docs/performance.md) and historical
  [Strata validation](docs/strata-validation-20261105.md).

AMPR/APR/PFS, Kraken and initializer investigation remains closed as failed.
Another source review does not reopen its consumed operations.

## Native integration invariants

* No reboot/recovery. Use one console IO owner and fresh observations for each
  changed scope.
* Preserve source-worker, lease, FD and GPU completion; ordinary close; original
  identity/deadline/canary checks and reserves. Never force uncertain release.
  Original cache/model floors remain1154/7374.
* Preserve completed-model cohorts and consumed-window cursors. Low free pages
  or a refused launch cannot create a new actual read owner.
* Use PS5-Vulkan-Inference. Read its instructions/integration contract before a
  driver build or integration. Record source/profile/relink provenance. Qualified
  selection:872cc1264ad8ba5d6b888b092968fa5858a38c58 / cumulative-idle; persistent
  shader/pipeline caches stay off.
* Separate hardware constraints from application policies. Price changed
  application resources; never call a policy bound a hardware impossibility.
* Keep committed execution/deployment/validation flags and CI disabled.
  Documentation and branch cleanup authorize no console request.

## Measurement and continuation

Use `(generated_tokens-1)*1000/decode_ms`, separately cold/retained/exact-prefix.
Keep TTFT/prefill/whole time separate. S1's third condition is retained2. Never
combine unmatched percentages, relabel host checks as native results or infer
broad quality from short tasks. Disclose precision/routing/output-selection
changes and full F32 differences.

Assess at least two meaningful refinement scopes per optimization family before
closing improvement work. Reuse completed checks/cases; do not rerun unchanged
negatives as checks. Incomplete/ineligible is not measured slower. Preserve old
receipts rather than overwrite them. Tests must verify a material changed contract.

The full historical ledger remains in
[the pre-cleanup revision](https://github.com/akiba-tokyo-jp/PS5-Qwen-Flash-Next/blob/ba28680ddd86f2bb3d892755a5981fe30593b96b/AGENTS.md).
Earlier active-owner/pending-work statements there are historical; current
operator state and the latest unresolved scope take precedence.
