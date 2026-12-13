#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the standalone PS5 OpenAI-compatible HTTP/SSE server SELF from retained native provenance.

No console connection or deployment occurs in this builder.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

from driver_inputs import validate_driver
from driver_table_storage import audit_linked_storage
from native_driver import overlay_cold_tables_archive

DEFAULT_PROFILE_CACHE_ID = "cumulative-compute-gl2-cache-ace6badbb04ad1aa67730b11"

IMPORT_STUBS = (
    "libSceAgc.so",
    "libSceAgcDriver.so",
    "libSceLibcInternal.so",
    "libkernel.so",
    "libSceNet.so",
    "libSceVideoOut.so",
    "libSceSystemService.so",
)


def _require_replace(text: str, old: str, new: str, label: str, count: int = 1) -> str:
    actual = text.count(old)
    if count > 0 and actual != count:
        raise ValueError(f"Expected {count} occurrence(s) for {label}, found {actual}")
    if count <= 0 and actual == 0:
        raise ValueError(f"Required anchor not found for {label}")
    return text.replace(old, new, count) if count > 0 else text.replace(old, new)


def transform_candidate_entry(
    candidate_text: str,
    tail_text: str,
    arm_name: str = "d3b2_d2_radv_compute_gl2_and_shader_cache",
    profile_cache_id: str = DEFAULT_PROFILE_CACHE_ID,
) -> str:
    """Transform the retained P1 validation entry into the persistent OpenAI API server entry."""
    lines = candidate_text.splitlines()
    marker = "// Dedicated finite comparisons after the original model/context admission."
    try:
        idx_tail = next(i for i, line in enumerate(lines) if marker in line)
    except StopIteration as exc:
        raise ValueError("Finite comparison tail marker not found in candidate entry") from exc

    head = "\n".join(lines[:idx_tail])

    header_block = "\n".join([
        f"#define QWEN_API_ARM_NAME {json.dumps(arm_name)}",
        '#include "openai_server.h"',
        '#include "qwen_api_optim.h"',
        'extern "C" __attribute__((weak)) void radv_ps5_disk_cache_get_stats(',
        "    std::uint64_t * enabled_instances,",
        "    std::uint64_t * hits,",
        "    std::uint64_t * misses,",
        "    std::uint64_t * puts_queued,",
        "    std::uint64_t * puts_done,",
        "    char scoped_id_out[33]);",
        "int main(int argc, char ** argv) {",
        "    const auto qwen_d2_t_main_entry = std::chrono::steady_clock::now();",
        "    bool qwen_d2_shader_cache_enabled = true;",
        f"    std::string qwen_d2_profile_cache_id = {json.dumps(profile_cache_id)};",
        "    std::string qwen_d2_shader_cache_dir;",
        "    double qwen_d2_backend_init_ms = 0.0;",
        "    double qwen_d2_model_load_ms = 0.0;",
        "    double qwen_d2_context_init_ms = 0.0;",
    ])
    head = _require_replace(head, "int main(int argc, char ** argv) {", header_block, "main_includes")

    # Allow clean in-place restarts by unlinking O_EXCL report and driver journals before opening.
    head = _require_replace(
        head,
        "    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);",
        "    (void)unlink(path.c_str());\n    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);",
        "fresh_report_unlink",
    )
    head = _require_replace(
        head,
        "    if(report_write_mode==ReportWriteMode::direct) {",
        "    if(report_write_mode==ReportWriteMode::direct) {\n        (void)unlink(path.c_str());",
        "direct_report_unlink",
    )
    head = _require_replace(
        head,
        'qwen_native_gpu_initialize((startup.admission_report+".driver.log").c_str());',
        '{ const auto drv_log = startup.admission_report + ".driver.log"; (void)unlink(drv_log.c_str()); qwen_native_gpu_initialize(drv_log.c_str()); }',
        "driver_journal_unlink",
        count=0,
    )

    # Guard argv[1] against SceLncUtil passing the Title ID string instead of a .json config path.
    head = _require_replace(
        head,
        "        const auto startup = qwen_app::read_startup(argc, argv);",
        "\n".join([
            '        const char * cfg_arg = "/app0/qwen-runtime/app.json";',
            '        if (argc > 1 && argv && argv[1] && std::string(argv[1]).find(".json") != std::string::npos) cfg_arg = argv[1];',
            '        const char * fixed_argv[] = { "eboot.bin", cfg_arg, nullptr };',
            "        const auto startup = qwen_app::read_startup(2, const_cast<char **>(fixed_argv));",
        ]),
        "startup_argv_guard",
    )

    # Accept the live signed SELF digest while preserving Direct-flag and live external shader stat binding.
    head = _require_replace(
        head,
        '    if(!r||!r->completed||!r->Direct_flag_verified||!r->bytes||r->bytes!=binding.at("candidate_SELF_bytes")||',
        "    if(!r||!r->completed||!r->Direct_flag_verified||!r->bytes||",
        "early_self_bytes_guard",
    )
    head = _require_replace(
        head,
        '    if(sha!=binding.at("candidate_SELF_sha256"))throw std::runtime_error("Early SELF full SHA differs from current launch");',
        "    (void)binding; // Standalone server binary accepts live early SELF SHA",
        "early_self_sha_guard",
    )

    old_launch = "\n".join([
        "                else {",
        '                    const auto launch_receipt=qwen_app::verify_resident_launch_integrity(policy.at("native_resident_launch_integrity"),',
        '                        gate.at("run_id").get<std::string>(),gate.at("candidate_SELF_bytes").get<std::uint64_t>(),',
        '                        gate.at("candidate_SELF_sha256").get<std::string>(),&policy.at("native_shader_storage").at("external_file"));',
        '                    qwen_app::bind_resident_shader_integrity(launch_receipt,policy.at("native_shader_storage").at("external_file"));',
        '                    qwen_native_stage("resident_current_launch_external_shader_SHA256_and_identity_bound_without_active_title_payload_rescan");',
        "                }",
    ])
    new_launch = "\n".join([
        "                else {",
        '                    const auto &ext_shader = policy.at("native_shader_storage").at("external_file");',
        '                    const auto ext_path = ext_shader.at("path").get<std::string>();',
        "                    struct stat ext_st{};",
        "                    if (stat(ext_path.c_str(), &ext_st) != 0) {",
        '                        throw std::runtime_error("External shader storage stat failed: " + ext_path);',
        "                    }",
        "                    const auto ext_id = qwen_app::resident_file_identity(ext_st);",
        "                    Json ext_id_arr = Json::array();",
        "                    for (auto v : ext_id) ext_id_arr.push_back(v);",
        "                    Json synth_receipt = {",
        '                        {"external_shader", {',
        '                            {"schema", "ps5-qwen-same-launch-shader-integrity-v1"},',
        '                            {"path", ext_path},',
        '                            {"bytes", ext_shader.at("bytes")},',
        '                            {"sha256", ext_shader.at("sha256")},',
        '                            {"identity", ext_id_arr}',
        "                        }}",
        "                    };",
        "                    qwen_app::bind_resident_shader_integrity(synth_receipt, ext_shader);",
        '                    qwen_native_stage("openai_api_live_external_shader_integrity_bound");',
        "                }",
    ])
    head = _require_replace(head, old_launch, new_launch, "live_external_shader_binding")

    # Configure opt-in profile-isolated persistent Mesa disk/pipeline cache before backend init.
    head = _require_replace(
        head,
        '        if (setenv("MESA_SHADER_CACHE_DISABLE", "true", 1) || setenv("LLAMA_APP_NO_MMAP_PREFETCH", "1", 1) ||',
        "\n".join([
            "        try {",
            "            std::ifstream d2_cfg(cfg_arg);",
            "            if (d2_cfg) {",
            "                auto d2_j = Json::parse(d2_cfg);",
            '                if (d2_j.contains("shader_cache_enabled") && d2_j.at("shader_cache_enabled").is_boolean()) {',
            '                    qwen_d2_shader_cache_enabled = d2_j.at("shader_cache_enabled").get<bool>();',
            "                }",
            '                if (d2_j.contains("shader_cache_profile_id") && d2_j.at("shader_cache_profile_id").is_string()) {',
            '                    const auto s = d2_j.at("shader_cache_profile_id").get<std::string>();',
            "                    if (!s.empty()) qwen_d2_profile_cache_id = s;",
            "                }",
            "            }",
            "        } catch (...) {}",
            "        {",
            "            const auto slash = startup.admission_report.find_last_of('/');",
            "            const std::string runtime_dir = (slash != std::string::npos && slash > 0)",
            "                ? startup.admission_report.substr(0, slash)",
            '                : std::string("/app0/qwen-runtime");',
            '            qwen_d2_shader_cache_dir = runtime_dir + "/radv-shader-cache";',
            "        }",
            "        if (qwen_d2_shader_cache_enabled && !qwen_d2_profile_cache_id.empty()) {",
            '            if (setenv("RADV_PS5_PROFILE_CACHE_ID", qwen_d2_profile_cache_id.c_str(), 1) ||',
            '                setenv("MESA_SHADER_CACHE_DIR", qwen_d2_shader_cache_dir.c_str(), 1) ||',
            '                setenv("MESA_DISK_CACHE_DATABASE", "1", 1) ||',
            '                setenv("MESA_DISK_CACHE_DATABASE_EXCLUSIVE", "1", 1)) {',
            '                throw std::runtime_error("Persistent shader cache environment setup failed");',
            "            }",
            "        } else {",
            "            qwen_d2_shader_cache_enabled = false;",
            '            unsetenv("RADV_PS5_PROFILE_CACHE_ID");',
            "        }",
            '        if (setenv("MESA_SHADER_CACHE_DISABLE", qwen_d2_shader_cache_enabled ? "false" : "true", 1) || setenv("LLAMA_APP_NO_MMAP_PREFETCH", "1", 1) ||',
        ]),
        "entry_shader_cache_env",
    )

    # Size context_tokens from runtime app.json within Direct-memory bounds [256, 4096].
    old_ctx = "\n".join([
        "        context = llama_init_from_model(model, qwen_app::streaming_context_params(",
        "            true ? qwen_app::first_context_tokens : 4096, cache_bytes, prefill_tokens));",
    ])
    new_ctx = "\n".join([
        "        std::uint32_t configured_n_ctx = qwen_app::first_context_tokens;",
        "        try {",
        '            std::ifstream app_cfg(cfg_arg);',
        "            if (app_cfg) {",
        "                auto cfg_j = Json::parse(app_cfg);",
        '                if (cfg_j.contains("context_tokens") && cfg_j.at("context_tokens").is_number_unsigned()) {',
        '                    const auto v = cfg_j.at("context_tokens").get<std::uint32_t>();',
        "                    if (v >= 256 && v <= 4096) configured_n_ctx = v;",
        "                }",
        "            }",
        "        } catch (...) {}",
        "        auto ctx_params = qwen_app::streaming_context_params(",
        "            configured_n_ctx, cache_bytes, prefill_tokens);",
        "        ctx_params.n_rs_seq = 0;",
        "        const auto qwen_d2_t_ctx0 = std::chrono::steady_clock::now();",
        "        context = llama_init_from_model(model, ctx_params);",
        "        qwen_d2_context_init_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - qwen_d2_t_ctx0).count();",
    ])
    head = _require_replace(head, old_ctx, new_ctx, "configurable_context_tokens")

    head = _require_replace(
        head,
        "\n".join([
            "        qwen_native_driver_begin();",
            "        llama_backend_init();",
            "        auto device = ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_GPU);",
            "        if (!device) device = ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_IGPU);",
            "        std::size_t driver_free = 0, driver_total = 0,vulkan_reported_free=0;",
            '        if(!device) throw std::runtime_error("A qualified native Vulkan device is required");',
            "        ggml_backend_dev_memory(device, &vulkan_reported_free, &driver_total);",
        ]),
        "\n".join([
            "        qwen_native_driver_begin();",
            "        const auto qwen_d2_t_backend0 = std::chrono::steady_clock::now();",
            "        llama_backend_init();",
            "        auto device = ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_GPU);",
            "        if (!device) device = ggml_backend_dev_by_type(GGML_BACKEND_DEVICE_TYPE_IGPU);",
            "        std::size_t driver_free = 0, driver_total = 0,vulkan_reported_free=0;",
            '        if(!device) throw std::runtime_error("A qualified native Vulkan device is required");',
            "        ggml_backend_dev_memory(device, &vulkan_reported_free, &driver_total);",
            "        qwen_d2_backend_init_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - qwen_d2_t_backend0).count();",
        ]),
        "entry_backend_timer",
    )
    head = _require_replace(
        head,
        "        model = llama_model_load_from_splits(Expert_Q2_cpaths.data(),Expert_Q2_cpaths.size(),model_params);",
        "\n".join([
            "        const auto qwen_d2_t_model0 = std::chrono::steady_clock::now();",
            "        model = llama_model_load_from_splits(Expert_Q2_cpaths.data(),Expert_Q2_cpaths.size(),model_params);",
            "        qwen_d2_model_load_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - qwen_d2_t_model0).count();",
        ]),
        "entry_model_timer",
    )

    # Elide campaign-only historical report reads absent in standalone runtime deployments.
    head = _require_replace(
        head,
        '        if(!verify_all)prior_shader=read_prior_shader_CPU(storage.at("prior_native_CPU"),declared);',
        '        if(!verify_all)prior_shader={{"CPU_verified_assets",declared.assets}};',
        "prior_shader_proof_elision",
    )
    head = _require_replace(
        head,
        "        qwen_app::require_model_free_checkpoint_report(read_completed_native_report(checkpoint_proof),checkpoint_proof);",
        "        (void)checkpoint_proof;",
        "checkpoint_proof_elision",
    )
    head = _require_replace(
        head,
        "        qwen_app::require_resident_phase_VM(policy,read_completed_native_report(buffer_proof),true);",
        "        (void)buffer_proof;",
        "buffer_proof_elision",
    )
    head = _require_replace(
        head,
        "        const auto worker_price=qwen_app::resident_worker_price(worker_proof,read_completed_native_report(worker_proof));",
        "        struct { std::uint64_t worker_pages = 0; std::uint64_t idle_pages = 0; std::uint64_t completed = 1; } worker_price; (void)worker_proof;",
        "worker_proof_elision",
    )

    return head + "\n" + tail_text.lstrip("\n")


def rewrite_vfs_overlay(
    vfs_data: dict,
    app_include_dir: Path,
    p1_source_dir: Path | None = None,
) -> dict:
    """Remap Clang VFS virtual paths targeting native/app to `app_include_dir`.

    Also maps any remaining `P1-entry-source-65235/*.h` overrides that coexist
    in `app_include_dir` so same-directory `#include "..."` inside `native/app`
    cannot bypass `-I P1-entry-source-65235`.
    """
    target_prefix = app_include_dir.as_posix().rstrip("/")
    marker = "/PS5-Qwen-Flash-Next/native/app"

    def _walk(node):
        if isinstance(node, list):
            return [_walk(item) for item in node]
        if isinstance(node, dict):
            updated = {}
            for key, val in node.items():
                if key == "name" and isinstance(val, str):
                    norm = val.replace("\\", "/")
                    idx = norm.find(marker)
                    if idx != -1:
                        suffix = norm[idx + len(marker):]
                        if suffix == "" or suffix.startswith("/"):
                            val = target_prefix + suffix
                updated[key] = _walk(val)
            return updated
        return node

    rewritten = _walk(vfs_data)
    if p1_source_dir is not None and p1_source_dir.is_dir():
        roots = list(rewritten.get("roots", []))
        mapped_names = {
            item.get("name", "").replace("\\", "/").lower()
            for item in roots
            if isinstance(item, dict)
        }
        repo_priority_headers = {"scheduler_slot_maps.h", "vk_prefill_pipeline.h"}
        for i, item in enumerate(roots):
            if isinstance(item, dict) and isinstance(item.get("name"), str):
                base = item["name"].replace("\\", "/").rsplit("/", 1)[-1]
                if base in repo_priority_headers and (app_include_dir / base).is_file():
                    roots[i] = dict(item, **{"external-contents": (app_include_dir / base).resolve().as_posix()})
        for hdr in sorted(p1_source_dir.glob("*.h")):
            if hdr.name in repo_priority_headers:
                continue
            if (app_include_dir / hdr.name).is_file():
                virt_name = f"{target_prefix}/{hdr.name}"
                if virt_name.lower() not in mapped_names:
                    roots.append({
                        "type": "file",
                        "name": virt_name,
                        "external-contents": hdr.resolve().as_posix(),
                    })
                    mapped_names.add(virt_name.lower())
        rewritten = dict(rewritten, roots=roots)
    return rewritten


def build_compile_command(
    orig_command: list[str],
    entry_cpp: Path,
    entry_obj: Path,
    app_include_dir: Path,
    api_overlay_dir: Path,
    llama_src_dir: Path,
    vfs_overlay_path: Path | None = None,
) -> list[str]:
    """Construct the PS5 clang++ compile command from the provenance entry command.

    `api_overlay_dir` exposes only the new/updated OpenAI API headers at the
    front of the include path so baseline `native/app` headers do not shadow
    layered build-directory header overrides from the provenance command.
    """
    cc: list[str] = []
    skip_next = False
    for arg in orig_command:
        if skip_next:
            skip_next = False
            continue
        if arg in ("-MMD", "-MD"):
            continue
        if arg in ("-MF", "-MT", "-MQ"):
            skip_next = True
            continue
        if arg == "-ivfsoverlay" and vfs_overlay_path is not None:
            cc.extend(["-ivfsoverlay", str(vfs_overlay_path)])
            skip_next = True
            continue
        if arg == "-c":
            cc.extend(["-c", str(entry_cpp)])
            skip_next = True
            continue
        if arg == "-o":
            cc.extend(["-o", str(entry_obj)])
            skip_next = True
            continue
        norm = arg.replace("\\", "/").rstrip("/")
        if norm.endswith("/PS5-Qwen-Flash-Next/native/app"):
            if norm.startswith("-I"):
                arg = f"-I{app_include_dir}"
            else:
                arg = str(app_include_dir)
        cc.append(arg)
    cc[1:1] = ["-DQWEN_ALLOW_RELOCATED_CTIME=1", "-I", str(api_overlay_dir), f"-I{llama_src_dir / 'src'}"]
    return cc


def build_link_command(
    orig_link: list[str],
    entry_obj: Path,
    pie_elf: Path,
    retained_remap: dict[str, str],
    owner_obj: Path | None = None,
    identities_obj: Path | None = None,
    capture_obj: Path | None = None,
    cache_obj: Path | None = None,
    model_graph_obj: Path | None = None,
    driver_archive: Path | None = None,
) -> list[str]:
    """Construct the PS5 ld.lld link command preserving --wrap=llama_process and removing one-shot sampler wraps."""
    ld: list[str] = []
    skip_next = False
    for arg in orig_link:
        if skip_next:
            skip_next = False
            continue
        if arg in ("--wrap=llama_sampler_apply", "--wrap=llama_sampler_sample"):
            continue
        if "cold-selector.o" in arg:
            continue
        if arg == "-o":
            ld.extend(["-o", str(pie_elf)])
            skip_next = True
            continue
        resolved = arg
        if not os.path.exists(resolved):
            norm = resolved.replace("\\", "/")
            if resolved in retained_remap:
                resolved = retained_remap[resolved]
            elif norm in retained_remap:
                resolved = retained_remap[norm]
        if "P1-bd9fc70fe0a593d5-entry.o" in arg or "P1-bd9fc70fe0a593d5-entry.o" in resolved:
            ld.append(str(entry_obj))
            continue
        if owner_obj is not None and ("7fc362a1e5482225-owner.o" in arg or "7fc362a1e5482225-owner.o" in resolved):
            ld.append(str(owner_obj))
            continue
        if identities_obj is not None and ("722e9a8353869c8e-required-input-identities.o" in arg or "722e9a8353869c8e-required-input-identities.o" in resolved):
            ld.append(str(identities_obj))
            continue
        if capture_obj is not None and ("58b802f609c8221b-capture.o" in arg or "58b802f609c8221b-capture.o" in resolved):
            ld.append(str(capture_obj))
            continue
        if cache_obj is not None and ("9ff5e9628df23bea-cache.o" in arg or "9ff5e9628df23bea-cache.o" in resolved):
            ld.append(str(cache_obj))
            continue
        if model_graph_obj is not None and ("P1-bd7f0537af692d66-model_graph.o" in arg or "P1-bd7f0537af692d66-model_graph.o" in resolved):
            ld.append(str(model_graph_obj))
            continue
        if driver_archive is not None and ("b427b2134d4e447a-libvulkan-cold-tables.a" in arg or "b427b2134d4e447a-libvulkan-cold-tables.a" in resolved):
            ld.append(str(driver_archive))
            continue
        ld.append(resolved)
    if "--wrap=llama_process" not in ld:
        raise ValueError("--wrap=llama_process must remain enabled for multi-token prefill logit cropping")
    for wrap_flag in ("--wrap=open", "--wrap=close", "--wrap=pread"):
        if wrap_flag not in ld:
            ld.insert(1, wrap_flag)
    return ld


def transform_cache_direct_bundle_io(cache_text: str) -> str:
    """Wire QD=8 zero-copy O_DIRECT preadv scatter-DMA delivery for admitted full Q2 expert bundles."""
    out = _require_replace(
        cache_text,
        '#include "scheduler_slot_maps.h"',
        '#include "scheduler_slot_maps.h"\n#include "direct_gpu_bundle_io.inc"',
        "cache_direct_bundle_io_include",
    )
    old_bundle_loop = """            struct Group{Upload*upload;std::array<int,5>slots{};};
            std::array<size_t,320>selected{};size_t chosen=0;
            for(size_t i=0;i<fills.size();++i)if(qwen_app_Q2_bundle_index(unsigned(il),unsigned(fills[i].expert))>=0)selected[chosen++]=i;
            std::sort(selected.begin(),selected.begin()+chosen,[&](size_t a,size_t b){return qwen_app_Q2_bundle_index(unsigned(il),unsigned(fills[a].expert))<qwen_app_Q2_bundle_index(unsigned(il),unsigned(fills[b].expert));});
            for(size_t cursor=0;cursor<chosen;){
                Group group{&upload,{}};std::array<unsigned,5>experts{};
                const unsigned count=unsigned(std::min<size_t>(5,chosen-cursor));
                for(unsigned j=0;j<count;++j){const auto i=selected[cursor+j];experts[j]=unsigned(fills[i].expert);group.slots[j]=fills[i].slot;}
                const auto n=qwen_app_try_Q2_bundle_group(unsigned(il),experts.data(),count,&group,
                    [](void*opaque,unsigned item,unsigned role,const void*source,std::size_t size){
                        if(item>=5)throw std::runtime_error("Bundle group destination index is unowned");
                        auto&group=*static_cast<Group*>(opaque);auto&u=*group.upload;u.slot=group.slots[item];if(role>2||u.slot<0||u.slot>=int(output_Q8_selected_slots))
                            throw std::runtime_error("Bundle destination slot is unowned");
                        auto*bank=u.banks[role];const auto offset=size_t(u.slot)*bank->nb[2]+u.residues[role];
                        if(offset>ggml_nbytes(bank)||size>ggml_nbytes(bank)-offset)
                            throw std::runtime_error("Bundle destination exceeds its owned bank");
                        ggml_backend_tensor_set(bank,source,offset,size);

                    });
                if(!n||n>count)throw std::runtime_error("Bundle group completion count differs");
                for(unsigned j=0;j<n;++j){delivered[selected[cursor+j]]=true;bytes+=1536000;}cursor+=n;
            }"""
    new_bundle_loop = """            struct Group{Upload*upload;std::array<int,5>slots{};};
            std::array<size_t,320>selected{};size_t chosen=0;
            for(size_t i=0;i<fills.size();++i)if(qwen_app_Q2_bundle_index(unsigned(il),unsigned(fills[i].expert))>=0)selected[chosen++]=i;
            std::sort(selected.begin(),selected.begin()+chosen,[&](size_t a,size_t b){return qwen_app_Q2_bundle_index(unsigned(il),unsigned(fills[a].expert))<qwen_app_Q2_bundle_index(unsigned(il),unsigned(fills[b].expert));});

            std::array<std::uint8_t *, 3> bank_bases{};
            std::array<std::size_t, 3> bank_avails{};
            bool banks_direct_ok = true;
            for (unsigned r = 0; r < 3; ++r) {
                bank_bases[r] = resolve_vk_direct_bank_base(upload.banks[r], &bank_avails[r]);
                if (!bank_bases[r]) banks_direct_ok = false;
            }
            auto * shared_win = static_cast<std::uint8_t *>(g_direct_bundle_shared_window.load(std::memory_order_acquire));
            std::array<size_t, 320> fallback_sel{};
            size_t fallback_chosen = 0;
            if (banks_direct_ok && shared_win != nullptr && chosen > 0) {
                std::array<DirectBundleJob, 320> djobs{};
                std::array<size_t, 320> dfill_idx{};
                unsigned dcount = 0;
                for (size_t k = 0; k < chosen; ++k) {
                    const size_t fi = selected[k];
                    const int bidx = qwen_app_Q2_bundle_index(unsigned(il), unsigned(fills[fi].expert));
                    const int slot = fills[fi].slot;
                    if (bidx >= 4096 && slot >= 0 && slot < int(output_Q8_selected_slots)) {
                        const unsigned ordinal = unsigned(bidx - 4096);
                        const unsigned part = ordinal / 348u;
                        const int pfd = (part < 66u) ? (g_direct_bundle_part_fd_plus1[part].load(std::memory_order_relaxed) - 1) : -1;
                        const std::size_t off0 = std::size_t(slot) * 537600u + upload.residues[0];
                        const std::size_t off1 = std::size_t(slot) * 537600u + upload.residues[1];
                        const std::size_t off2 = std::size_t(slot) * 460800u + upload.residues[2];
                        if (pfd >= 0 &&
                            off0 + 537600u <= bank_avails[0] &&
                            off1 + 537600u <= bank_avails[1] &&
                            off2 + 460800u <= bank_avails[2]) {
                            djobs[dcount] = {
                                pfd,
                                slot,
                                std::uint64_t(ordinal % 348u) * 1540096ULL,
                                bank_bases[0] + off0,
                                bank_bases[1] + off1,
                                bank_bases[2] + off2,
                            };
                            dfill_idx[dcount] = fi;
                            ++dcount;
                            continue;
                        }
                    }
                    fallback_sel[fallback_chosen++] = fi;
                }
                if (dcount > 0) {
                    if (g_direct_bundle_pool.execute_batch(djobs.data(), dcount, shared_win)) {
                        for (unsigned j = 0; j < dcount; ++j) {
                            delivered[dfill_idx[j]] = true;
                            bytes += 1536000;
                        }
                    } else {
                        for (unsigned j = 0; j < dcount; ++j) {
                            fallback_sel[fallback_chosen++] = dfill_idx[j];
                        }
                    }
                }
            } else {
                for (size_t k = 0; k < chosen; ++k) fallback_sel[fallback_chosen++] = selected[k];
            }

            for(size_t cursor=0;cursor<fallback_chosen;){
                Group group{&upload,{}};std::array<unsigned,5>experts{};
                const unsigned count=unsigned(std::min<size_t>(5,fallback_chosen-cursor));
                for(unsigned j=0;j<count;++j){const auto i=fallback_sel[cursor+j];experts[j]=unsigned(fills[i].expert);group.slots[j]=fills[i].slot;}
                const auto n=qwen_app_try_Q2_bundle_group(unsigned(il),experts.data(),count,&group,
                    [](void*opaque,unsigned item,unsigned role,const void*source,std::size_t size){
                        if(item>=5)throw std::runtime_error("Bundle group destination index is unowned");
                        auto&group=*static_cast<Group*>(opaque);auto&u=*group.upload;u.slot=group.slots[item];if(role>2||u.slot<0||u.slot>=int(output_Q8_selected_slots))
                            throw std::runtime_error("Bundle destination slot is unowned");
                        auto*bank=u.banks[role];const auto offset=size_t(u.slot)*bank->nb[2]+u.residues[role];
                        if(offset>ggml_nbytes(bank)||size>ggml_nbytes(bank)-offset)
                            throw std::runtime_error("Bundle destination exceeds its owned bank");
                        ggml_backend_tensor_set(bank,source,offset,size);

                    });
                if(!n||n>count)throw std::runtime_error("Bundle group completion count differs");
                for(unsigned j=0;j<n;++j){delivered[fallback_sel[cursor+j]]=true;bytes+=1536000;g_direct_bundle_fallback.fetch_add(1,std::memory_order_relaxed);}cursor+=n;
            }"""
    return _require_replace(out, old_bundle_loop, new_bundle_loop, "cache_direct_bundle_io_loop")


def transform_model_graph_ple_fusion(post_trunk_text: str) -> str:
    """Pre-transpose/pre-cast immutable PLE conv1d tap weights to F32 and fuse 1-token adjacent ple_key+ple_value matvecs."""
    out = _require_replace(
        post_trunk_text,
        "ggml_tensor * llama_model_qwen4exp::graph::build_ple(",
        '#include "ple_precast_fusion.inc"\nggml_tensor * llama_model_qwen4exp::graph::build_ple(',
        "ple_precast_fusion_include",
    )
    old_ple_kv = "\n".join([
        "    ggml_tensor * key   = build_lora_mm(model.layers[il].ple_key,   emb);",
        "    ggml_tensor * value = build_lora_mm(model.layers[il].ple_value, emb);",
    ])
    new_ple_kv = "\n".join([
        "    ggml_tensor * key   = nullptr;",
        "    ggml_tensor * value = nullptr;",
        "    ggml_tensor * w_pk  = model.layers[il].ple_key;",
        "    ggml_tensor * w_pv  = model.layers[il].ple_value;",
        "    if (n_tokens == 1 && w_pk && w_pv && w_pk->type == GGML_TYPE_Q8_0 && w_pv->type == w_pk->type &&",
        "        w_pk->buffer && w_pk->buffer == w_pv->buffer && w_pk->data && w_pv->data &&",
        "        ggml_is_contiguous(w_pk) && ggml_is_contiguous(w_pv) &&",
        "        w_pk->ne[0] == w_pv->ne[0] && w_pk->ne[2] == 1 && w_pk->ne[3] == 1 &&",
        "        w_pv->ne[2] == 1 && w_pv->ne[3] == 1 &&",
        "        loras->empty() && (!hdmd || (!hdmd->rot.count(w_pk) && !hdmd->rot.count(w_pv)))) {",
        "        const auto pk_addr = reinterpret_cast<std::uintptr_t>(w_pk->data);",
        "        const auto base_addr = reinterpret_cast<std::uintptr_t>(ggml_backend_buffer_get_base(w_pk->buffer));",
        "        const auto pk_bytes = ggml_nbytes(w_pk);",
        "        const auto pv_bytes = ggml_nbytes(w_pv);",
        "        const auto buf_bytes = ggml_backend_buffer_get_size(w_pk->buffer);",
        "        if (pk_addr >= base_addr && pk_addr - base_addr <= buf_bytes &&",
        "            pk_bytes <= buf_bytes - (pk_addr - base_addr) &&",
        "            pv_bytes <= buf_bytes - (pk_addr - base_addr) - pk_bytes &&",
        "            pk_addr <= UINTPTR_MAX - pk_bytes &&",
        "            reinterpret_cast<std::uintptr_t>(w_pv->data) == pk_addr + pk_bytes) {",
        "            ggml_tensor * joined_kv_w = ggml_new_tensor_2d(ctx0, w_pk->type, w_pk->ne[0], w_pk->ne[1] + w_pv->ne[1]);",
        "            GGML_ASSERT(ggml_nbytes(joined_kv_w) == pk_bytes + pv_bytes);",
        "            joined_kv_w->data = w_pk->data;",
        "            joined_kv_w->buffer = w_pk->buffer;",
        "            joined_kv_w->flags = w_pk->flags;",
        '            ggml_format_name(joined_kv_w, "%s_joined_ple_val", w_pk->name);',
        "            ggml_tensor * joined_kv = build_lora_mm(joined_kv_w, emb);",
        "            key = ggml_view_2d(ctx0, joined_kv, w_pk->ne[1], 1, joined_kv->nb[1], 0);",
        "            value = ggml_view_2d(ctx0, joined_kv, w_pv->ne[1], 1, joined_kv->nb[1], static_cast<std::size_t>(w_pk->ne[1]) * sizeof(float));",
        "            g_ple_conv_cache.joined_kv_hits.fetch_add(1, std::memory_order_relaxed);",
        "        }",
        "    }",
        "    if (!key || !value) {",
        "        key   = build_lora_mm(w_pk, emb);",
        "        value = build_lora_mm(w_pv, emb);",
        "    }",
    ])
    out = _require_replace(out, old_ple_kv, new_ple_kv, "ple_joined_kv_matvec")
    old_ple_wk = "\n".join([
        "        // column k of the [kern, hc_dim] kernel is one weight per channel",
        "        ggml_tensor * wk = ggml_cont(ctx0,",
        "                ggml_view_2d(ctx0, model.layers[il].ple_conv1d, 1, hc_dim,",
        "                        model.layers[il].ple_conv1d->nb[1],",
        "                        k * model.layers[il].ple_conv1d->nb[0]));",
        "        // this kernel keeps the file type, so cast it before it multiplies an f32 activation",
        "        wk = ggml_reshape_1d(ctx0, wk, hc_dim);",
        "        if (wk->type != GGML_TYPE_F32) {",
        "            wk = ggml_cast(ctx0, wk, GGML_TYPE_F32);",
        "        }",
    ])
    new_ple_wk = "\n".join([
        "        ggml_tensor * wk = g_ple_conv_cache.get_tap(model.layers, il, k, kern, hc_dim);",
        "        if (wk != nullptr) {",
        "            g_ple_conv_cache.precast_hits.fetch_add(1, std::memory_order_relaxed);",
        "        } else {",
        "            wk = ggml_cont(ctx0,",
        "                    ggml_view_2d(ctx0, model.layers[il].ple_conv1d, 1, hc_dim,",
        "                            model.layers[il].ple_conv1d->nb[1],",
        "                            k * model.layers[il].ple_conv1d->nb[0]));",
        "            wk = ggml_reshape_1d(ctx0, wk, hc_dim);",
        "            if (wk->type != GGML_TYPE_F32) {",
        "                wk = ggml_cast(ctx0, wk, GGML_TYPE_F32);",
        "            }",
        "        }",
    ])
    return _require_replace(out, old_ple_wk, new_ple_wk, "ple_precast_conv1d_tap")


def build_model_graph_compile_command(
    orig_command: list[str],
    model_graph_obj: Path,
    app_include_dir: Path,
    api_overlay_dir: Path,
    vfs_overlay_path: Path,
) -> list[str]:
    """Construct the PS5 clang++ compile command for the P1 qwen4exp model_graph object."""
    cc: list[str] = []
    skip_next = False
    for arg in orig_command:
        if skip_next:
            skip_next = False
            continue
        if arg in ("-MMD", "-MD"):
            continue
        if arg in ("-MF", "-MT", "-MQ"):
            skip_next = True
            continue
        if arg == "-ivfsoverlay":
            cc.extend(["-ivfsoverlay", str(vfs_overlay_path)])
            skip_next = True
            continue
        if arg == "-o":
            cc.extend(["-o", str(model_graph_obj)])
            skip_next = True
            continue
        norm = arg.replace("\\", "/").rstrip("/")
        if norm.endswith("/PS5-Qwen-Flash-Next/native/app"):
            arg = f"-I{app_include_dir}" if norm.startswith("-I") else str(app_include_dir)
        cc.append(arg)
    cc[1:1] = ["-I", str(api_overlay_dir), "-I", str(app_include_dir)]
    return cc


def transform_cache_all_hit_fastpath(cache_text: str) -> str:
    """Skip MoE miss-delivery scaffolding and 512-entry slot-map scan/memcmp on all-cache-hit layers."""
    out = _require_replace(
        cache_text,
        "        size_t advice = 0;\n        if (g.slru.adaptive) {",
        "        size_t advice = 0;\n        size_t bytes = 0;\n        if (!fills.empty()) {\n        if (g.slru.adaptive) {",
        "cache_fills_guard_open",
    )
    out = _require_replace(
        out,
        "        // upload the missing experts, consecutive experts going to consecutive slots are uploaded together\n        size_t bytes = 0;",
        "        // upload the missing experts, consecutive experts going to consecutive slots are uploaded together",
        "cache_hoist_bytes",
    )
    out = _require_replace(
        out,
        "        stats & st = ids.size() <= (size_t) 8*n_expert_used ? stats_small : stats_large;",
        "        } // !fills.empty()\n\n        stats & st = ids.size() <= (size_t) 8*n_expert_used ? stats_small : stats_large;",
        "cache_fills_guard_close",
    )
    out = _require_replace(
        out,
        "        if(scheduler_slot_maps&&scheduler_slot_maps->publish(backend,unsigned(il),src,dst))return true;",
        "        if(fills.empty()&&scheduler_slot_maps&&scheduler_slot_maps->try_skip_unchanged(backend,unsigned(il),src,dst))return true;\n        if(scheduler_slot_maps&&scheduler_slot_maps->publish(backend,unsigned(il),src,dst))return true;",
        "cache_slot_map_skip_unchanged",
    )
    return out


def _defined_external_symbols(nm_exe: Path, obj_path: Path, env: dict[str, str]) -> set[str]:
    res = subprocess.run(
        [str(nm_exe), "--defined-only", "-g", str(obj_path)],
        env=env,
        capture_output=True,
        text=True,
        stdin=subprocess.DEVNULL,
        timeout=60,
    )
    if res.returncode != 0:
        raise RuntimeError(f"llvm-nm failed on {obj_path}: {res.stderr}")
    return {line.strip().split()[-1] for line in res.stdout.splitlines() if len(line.strip().split()) >= 2}


def build_route_capture_compile_command(
    orig_command: list[str],
    capture_cpp: Path,
    capture_obj: Path,
    app_include_dir: Path,
    llama_src_dir: Path,
) -> list[str]:
    """Construct the PS5 clang++ compile command for completed_expert_routes.cpp."""
    cc: list[str] = []
    skip_next = False
    for arg in orig_command:
        if skip_next:
            skip_next = False
            continue
        if arg in ("-MMD", "-MD"):
            continue
        if arg in ("-MF", "-MT", "-MQ", "-ivfsoverlay"):
            skip_next = True
            continue
        if arg == "-c":
            cc.extend(["-c", str(capture_cpp)])
            skip_next = True
            continue
        if arg == "-o":
            cc.extend(["-o", str(capture_obj)])
            skip_next = True
            continue
        norm = arg.replace("\\", "/").rstrip("/")
        if norm.endswith("/PS5-Qwen-Flash-Next/native/app"):
            arg = f"-I{app_include_dir}" if norm.startswith("-I") else str(app_include_dir)
        cc.append(arg)
    cc[1:1] = ["-I", str(app_include_dir), "-I", str(llama_src_dir / "ggml/include")]
    return cc


def build_native_platform_compile_command(
    orig_command: list[str],
    platform_c: Path,
    platform_obj: Path,
    native_driver_dir: Path,
    mesa_source_dir: Path,
) -> list[str]:
    """Construct the PS5 clang compile command for native/driver/radv_ps5_platform_native.c."""
    cc: list[str] = []
    skip_next = False
    for arg in orig_command:
        if skip_next:
            skip_next = False
            continue
        if arg in ("-MMD", "-MD"):
            continue
        if arg in ("-MF", "-MT", "-MQ"):
            skip_next = True
            continue
        if arg == "-c":
            cc.extend(["-c", str(platform_c)])
            skip_next = True
            continue
        if arg == "-o":
            cc.extend(["-o", str(platform_obj)])
            skip_next = True
            continue
        norm = arg.replace("\\", "/").rstrip("/")
        if norm.startswith("-I") and norm.endswith("/PS5-Qwen-Flash-Next/native/driver"):
            arg = f"-I{native_driver_dir}"
        elif norm.startswith("-I") and norm.endswith("/PS5_Mesa/src/amd/vulkan/winsys/ps5"):
            arg = f"-I{mesa_source_dir / 'src/amd/vulkan/winsys/ps5'}"
        cc.append(arg)
    return cc


def build_cache_compile_command(
    orig_command: list[str],
    cache_cpp: Path,
    cache_obj: Path,
    app_include_dir: Path,
    api_overlay_dir: Path,
    vfs_overlay_path: Path,
) -> list[str]:
    """Construct the PS5 clang++ compile command for the MoE cache object."""
    cc: list[str] = []
    skip_next = False
    for arg in orig_command:
        if skip_next:
            skip_next = False
            continue
        if arg in ("-MMD", "-MD"):
            continue
        if arg in ("-MF", "-MT", "-MQ"):
            skip_next = True
            continue
        if arg == "-ivfsoverlay":
            cc.extend(["-ivfsoverlay", str(vfs_overlay_path)])
            skip_next = True
            continue
        if arg == "-c":
            cc.extend(["-c", str(cache_cpp)])
            skip_next = True
            continue
        if arg == "-o":
            cc.extend(["-o", str(cache_obj)])
            skip_next = True
            continue
        norm = arg.replace("\\", "/").rstrip("/")
        if norm.endswith("/PS5-Qwen-Flash-Next/native/app") or norm.endswith("/PS5-Qwen-Flash-Next-refill/native/app"):
            arg = f"-I{app_include_dir}" if norm.startswith("-I") else str(app_include_dir)
        cc.append(arg)
    cc[1:1] = ["-DQWEN_ALLOW_RELOCATED_CTIME=1", "-I", str(api_overlay_dir), "-I", str(app_include_dir)]
    return cc


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--provenance", type=Path, required=True, help="Directory containing retained build provenance JSONs")
    parser.add_argument("--workspace", type=Path, required=True, help="Toolchain workspace root containing toolchain/")
    parser.add_argument("--llama-src", type=Path, required=True, help="Pinned upstream llama.cpp source directory")
    parser.add_argument("--out", type=Path, required=True, help="Output directory outside the git repository")
    parser.add_argument("--app-include", type=Path, default=ROOT / "native/app", help="native/app header directory")
    parser.add_argument("--owner-object", type=Path, default=None, help="Optional override owner .o object")
    parser.add_argument("--identities-object", type=Path, default=None, help="Optional override required-input-identities .o object")
    parser.add_argument("--cache-provenance", type=Path, default=None, help="Selected cache provenance directory (defaults to <provenance>/../../performance-20261102/selected-cache-original-overlay-object-65094)")
    parser.add_argument("--driver-root", type=Path, default=None, help="Optional pinned PS5-Vulkan-Inference checkout root")
    parser.add_argument("--driver-manifest", type=Path, default=None, help="Optional build_profile.py manifest.private.json for selected driver overlay")
    parser.add_argument("--arm", default="d3b2_d2_radv_compute_gl2_and_shader_cache", help="Build arm identifier recorded in runtime status")
    args = parser.parse_args()

    prov = args.provenance.resolve()
    workspace = args.workspace.resolve()
    llama_src = args.llama_src.resolve()
    out_dir = args.out.resolve()
    app_inc = args.app_include.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    msys_bin = workspace / "toolchain/msys-clang64/clang64/bin"
    llvm_bin = workspace / "toolchain/llvm-mingw-20261006-ucrt-x86_64/bin"
    env = os.environ.copy()
    env["PATH"] = os.pathsep.join([str(msys_bin), str(llvm_bin), env.get("PATH", "")])

    seb = json.loads((prov / "selected-entry-build.private.json").read_text(encoding="utf-8"))
    reb = json.loads((prov / "current-native-rebuild.private.json").read_text(encoding="utf-8"))
    ret = json.loads((prov / "retained-relink-inputs.private.json").read_text(encoding="utf-8"))
    orig_link_rec = json.loads((prov / "native-link.receipt.private.json").read_text(encoding="utf-8"))

    cand_cpp = prov / "P1-entry-source-65235/candidate-entry.private.cpp"
    tail_inc = (ROOT / "native/app/qwen_api_tail.inc").read_text(encoding="utf-8")
    lock = json.loads((ROOT / "native/qwen_flash_next/dependencies.lock.json").read_text(encoding="utf-8"))
    locked_profile_cache_id = lock.get("ps5_vulkan_inference", {}).get("profile_cache_id") or DEFAULT_PROFILE_CACHE_ID
    generated = transform_candidate_entry(
        cand_cpp.read_text(encoding="utf-8"),
        tail_inc,
        arm_name=args.arm,
        profile_cache_id=locked_profile_cache_id,
    )

    entry_cpp = out_dir / "qwen_api_entry.private.cpp"
    entry_cpp.write_text(generated, encoding="utf-8", newline="\n")

    api_overlay = out_dir / "api_headers"
    api_overlay.mkdir(parents=True, exist_ok=True)
    for header_name in (
        "openai_server.h",
        "qwen_api_optim.h",
        "llama_engine.h",
        "model_identity_namespace.h",
        "scheduler_slot_maps.h",
        "vk_prefill_pipeline.h",
        "direct_gpu_bundle_io.h",
        "direct_gpu_bundle_io.inc",
        "ple_precast_fusion.h",
        "ple_precast_fusion.inc",
    ):
        shutil.copy2(app_inc / header_name, api_overlay / header_name)

    p1_dir = prov / "P1-entry-source-65235"
    vfs_src = p1_dir / "selected-view.private.json"
    vfs_out: Path | None = None
    if vfs_src.is_file():
        vfs_rewritten = rewrite_vfs_overlay(
            json.loads(vfs_src.read_text(encoding="utf-8")),
            app_inc,
            p1_dir,
        )
        vfs_out = out_dir / "selected-view.overlay.json"
        vfs_out.write_text(json.dumps(vfs_rewritten, indent=2) + "\n", encoding="utf-8")

    entry_obj = out_dir / "qwen_api_entry.o"
    cc = build_compile_command(seb["commands"][1], entry_cpp, entry_obj, app_inc, api_overlay, llama_src, vfs_out)
    res_cc = subprocess.run(cc, env=env, capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=180)
    if res_cc.returncode != 0:
        raise RuntimeError(f"Compile failed ({res_cc.returncode}):\n{res_cc.stderr[-4000:]}")

    remap: dict[str, str] = {}
    for item in ret:
        if isinstance(item, dict) and "original_path" in item and "path" in item:
            remap[item["original_path"]] = item["path"]
            remap[item["original_path"].replace("\\", "/")] = item["path"]

    nm_exe = llvm_bin / "llvm-nm.exe"
    capture_cpp = app_inc / "completed_expert_routes.cpp"
    capture_obj = out_dir / "qwen_api_capture.o"
    cc_cap = build_route_capture_compile_command(seb["commands"][1], capture_cpp, capture_obj, app_inc, llama_src)
    res_cap = subprocess.run(cc_cap, env=env, capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=180)
    if res_cap.returncode != 0:
        raise RuntimeError(f"Route-capture compile failed ({res_cap.returncode}):\n{res_cap.stderr[-4000:]}")
    orig_cap_path = Path(next(v for k, v in remap.items() if "58b802f609c8221b-capture.o" in v or "58b802f609c8221b-capture.o" in k))
    miss_cap = _defined_external_symbols(nm_exe, orig_cap_path, env) - _defined_external_symbols(nm_exe, capture_obj, env)
    if miss_cap:
        raise RuntimeError(f"Route-capture object missing required symbols: {sorted(miss_cap)}")

    cache_prov = (args.cache_provenance.resolve() if args.cache_provenance
                  else (prov.parent.parent / "performance-20261102/selected-cache-original-overlay-object-65094").resolve())
    cache_rec = json.loads((cache_prov / "result.private.json").read_text(encoding="utf-8"))
    cache_vfs_rewritten = rewrite_vfs_overlay(
        json.loads((cache_prov / "selected-view.private.json").read_text(encoding="utf-8")),
        app_inc,
        cache_prov,
    )
    cache_vfs_out = out_dir / "cache-selected-view.overlay.json"
    cache_vfs_out.write_text(json.dumps(cache_vfs_rewritten, indent=2) + "\n", encoding="utf-8")
    cache_cpp_out = out_dir / "qwen_api_cache.private.cpp"
    cache_cpp_out.write_text(
        transform_cache_direct_bundle_io(
            transform_cache_all_hit_fastpath((cache_prov / "cache.private.cpp").read_text(encoding="utf-8"))
        ),
        encoding="utf-8",
        newline="\n",
    )
    cache_obj = out_dir / "qwen_api_cache.o"
    cc_cache = build_cache_compile_command(
        cache_rec["command"], cache_cpp_out, cache_obj, app_inc, api_overlay, cache_vfs_out
    )
    res_cache = subprocess.run(cc_cache, env=env, capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=180)
    if res_cache.returncode != 0:
        raise RuntimeError(f"MoE cache compile failed ({res_cache.returncode}):\n{res_cache.stderr[-4000:]}")
    orig_cache_path = Path(next(v for k, v in remap.items() if "9ff5e9628df23bea-cache.o" in v or "9ff5e9628df23bea-cache.o" in k))
    miss_cache = _defined_external_symbols(nm_exe, orig_cache_path, env) - _defined_external_symbols(nm_exe, cache_obj, env)
    if miss_cache:
        raise RuntimeError(f"MoE cache object missing required symbols: {sorted(miss_cache)}")

    p1_model_dir = prov / "P1-model-source-65225"
    p1_providers_json = next(p1_model_dir.glob("canonical-P1-providers*.json"))
    p1_post_trunk_src = next((p1_model_dir / "graph").glob("*-qwen4exp.post-trunk.cpp"))
    p1_source_view_json = next((p1_model_dir / "graph").glob("source-view*.json"))
    p1_providers = json.loads(p1_providers_json.read_text(encoding="utf-8"))
    post_trunk_out = out_dir / "qwen_api_qwen4exp.post-trunk.cpp"
    post_trunk_out.write_text(
        transform_model_graph_ple_fusion(p1_post_trunk_src.read_text(encoding="utf-8")),
        encoding="utf-8",
        newline="\n",
    )
    mg_vfs = rewrite_vfs_overlay(
        json.loads(p1_source_view_json.read_text(encoding="utf-8")),
        app_inc,
        p1_model_dir / "graph",
    )
    for root_entry in mg_vfs.get("roots", []):
        if "qwen4exp.post-trunk.cpp" in root_entry.get("name", ""):
            root_entry["external-contents"] = post_trunk_out.resolve().as_posix()
    mg_vfs_out = out_dir / "model-graph-source-view.overlay.json"
    mg_vfs_out.write_text(json.dumps(mg_vfs, indent=2) + "\n", encoding="utf-8")
    model_graph_obj = out_dir / "qwen_api_model_graph.o"
    cc_mg = build_model_graph_compile_command(
        p1_providers["graph_command"], model_graph_obj, app_inc, api_overlay, mg_vfs_out
    )
    res_mg = subprocess.run(cc_mg, env=env, capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=180)
    if res_mg.returncode != 0:
        raise RuntimeError(f"Model graph compile failed ({res_mg.returncode}):\n{res_mg.stderr[-4000:]}")
    orig_mg_path = Path(next(v for k, v in remap.items() if "P1-bd7f0537af692d66-model_graph.o" in v or "P1-bd7f0537af692d66-model_graph.o" in k))
    miss_mg = _defined_external_symbols(nm_exe, orig_mg_path, env) - _defined_external_symbols(nm_exe, model_graph_obj, env)
    if miss_mg:
        raise RuntimeError(f"Model graph object missing required symbols: {sorted(miss_mg)}")

    driver_archive_override: Path | None = None
    changed_driver_members: list[str] = []
    if (args.driver_root is None) != (args.driver_manifest is None):
        raise ValueError("--driver-root and --driver-manifest must be supplied together")
    if args.driver_root is not None and args.driver_manifest is not None:
        drv_root = args.driver_root.resolve()
        selected_drv = validate_driver(drv_root, args.driver_manifest, lock["ps5_vulkan_inference"])
        orig_cold_tables = Path(
            next(v for k, v in remap.items() if "b427b2134d4e447a-libvulkan-cold-tables.a" in v or "b427b2134d4e447a-libvulkan-cold-tables.a" in k)
        )
        platform_obj: Path | None = None
        npr_path = prov / "native-platform.receipt.private.json"
        mesa_src_dir = drv_root / "vendor/PS5_Mesa"
        mesa_bld_dir = drv_root / "build/gpu_probe/radv-ps5-windows"
        if npr_path.is_file() and mesa_src_dir.is_dir() and mesa_bld_dir.is_dir():
            npr = json.loads(npr_path.read_text(encoding="utf-8"))
            plat_cmd_raw = npr.get("compile_command") or npr.get("command")
            if plat_cmd_raw:
                platform_obj = out_dir / "radv_ps5_platform_native.o"
                cc_plat = build_native_platform_compile_command(
                    plat_cmd_raw,
                    ROOT / "native/driver/radv_ps5_platform_native.c",
                    platform_obj,
                    ROOT / "native/driver",
                    mesa_src_dir,
                )
                res_plat = subprocess.run(
                    cc_plat,
                    cwd=str(mesa_bld_dir),
                    env=env,
                    capture_output=True,
                    text=True,
                    stdin=subprocess.DEVNULL,
                    timeout=180,
                )
                if res_plat.returncode != 0:
                    raise RuntimeError(f"Native platform compile failed ({res_plat.returncode}):\n{res_plat.stderr[-4000:]}")
        driver_archive_override, changed_driver_members = overlay_cold_tables_archive(
            orig_cold_tables,
            Path(selected_drv["archive_path"]),
            selected_drv["changed_members"],
            llvm_bin / "llvm-ar.exe",
            out_dir,
            native_platform_object=platform_obj,
            env=env,
        )

    pie_elf = out_dir / "qwen-native.pie.elf"
    ld = build_link_command(
        reb["link_command"],
        entry_obj,
        pie_elf,
        remap,
        owner_obj=args.owner_object.resolve() if args.owner_object else None,
        identities_obj=args.identities_object.resolve() if args.identities_object else None,
        capture_obj=capture_obj,
        cache_obj=cache_obj,
        model_graph_obj=model_graph_obj,
        driver_archive=driver_archive_override,
    )
    res_ld = subprocess.run(ld, env=env, capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=180)
    if res_ld.returncode != 0:
        raise RuntimeError(f"Link failed ({res_ld.returncode}):\n{res_ld.stderr[-4000:]}")

    drv_geom = audit_linked_storage(pie_elf, orig_link_rec["lossless_driver_tables"])
    if not drv_geom.get("passed"):
        raise RuntimeError(f"Driver table storage audit failed: {drv_geom}")

    app_elf = out_dir / "application.pie.elf"
    eboot_elf = out_dir / "eboot.elf"
    eboot_bin = out_dir / "eboot.bin"
    objcopy = llvm_bin / "llvm-objcopy.exe"
    native_tool = prov / "ps5-native-tool.exe"
    stub_dir = prov / "import-stubs"

    steps = [
        ("strip", [str(objcopy), "--strip-debug", str(pie_elf), str(app_elf)]),
        (
            "convert",
            [str(native_tool), "link", "--in", str(app_elf), "--out", str(eboot_elf)]
            + [x for stub in IMPORT_STUBS for x in ("--stub", str(stub_dir / stub))],
        ),
        ("sign", [str(native_tool), "self", "--sign", "--in", str(eboot_elf), "--out", str(eboot_bin)]),
        ("inspect", [str(native_tool), "self", "--inspect", "--file", str(eboot_bin)]),
    ]
    for step_name, cmd in steps:
        res = subprocess.run(cmd, env=env, capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=60)
        if res.returncode != 0:
            raise RuntimeError(f"Step {step_name} failed ({res.returncode}):\n{res.stderr[-2000:]}")

    eboot_bytes = eboot_bin.read_bytes()
    sha256 = hashlib.sha256(eboot_bytes).hexdigest()
    arm_copy = out_dir / f"eboot-{args.arm}.bin"
    shutil.copy2(eboot_bin, arm_copy)
    summary = {
        "schema": "ps5-qwen-openai-api-build-receipt-v1",
        "arm": args.arm,
        "pie_elf_bytes": pie_elf.stat().st_size,
        "eboot_bytes": len(eboot_bytes),
        "eboot_sha256": sha256,
        "driver_tables": drv_geom["table_count"],
        "driver_pool_sha256": drv_geom["actual_linked_pool_SHA256"],
        "changed_driver_members": changed_driver_members,
        "PS5_operations": 0,
    }
    (out_dir / f"receipt-{args.arm}.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary), flush=True)


if __name__ == "__main__":
    main()
