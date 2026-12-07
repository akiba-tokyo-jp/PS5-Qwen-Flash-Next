# SPDX-License-Identifier: MIT
"""Host tests for the PS5 OpenAI-compatible API server builder and namespace guard."""
from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import build_openai_api_server as builder

NL = chr(10)

SYNTHETIC_CANDIDATE = NL.join([
    '#include "session.h"',
    "void write_fresh(const std::string & path) {",
    "    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);",
    "    if(report_write_mode==ReportWriteMode::direct) {",
    "    }",
    "}",
    "void check_self() {",
    '    if(!r||!r->completed||!r->Direct_flag_verified||!r->bytes||r->bytes!=binding.at("candidate_SELF_bytes")||',
    "        false) return;",
    '    if(sha!=binding.at("candidate_SELF_sha256"))throw std::runtime_error("Early SELF full SHA differs from current launch");',
    "}",
    "int main(int argc, char ** argv) {",
    "        const auto startup = qwen_app::read_startup(argc, argv);",
    '        qwen_native_gpu_initialize((startup.admission_report+".driver.log").c_str());',
    '        if(!verify_all)prior_shader=read_prior_shader_CPU(storage.at("prior_native_CPU"),declared);',
    "        if (false) {",
    "                } else",
    "                else {",
    '                    const auto launch_receipt=qwen_app::verify_resident_launch_integrity(policy.at("native_resident_launch_integrity"),',
    '                        gate.at("run_id").get<std::string>(),gate.at("candidate_SELF_bytes").get<std::uint64_t>(),',
    '                        gate.at("candidate_SELF_sha256").get<std::string>(),&policy.at("native_shader_storage").at("external_file"));',
    '                    qwen_app::bind_resident_shader_integrity(launch_receipt,policy.at("native_shader_storage").at("external_file"));',
    '                    qwen_native_stage("resident_current_launch_external_shader_SHA256_and_identity_bound_without_active_title_payload_rescan");',
    "                }",
    "        qwen_app::require_model_free_checkpoint_report(read_completed_native_report(checkpoint_proof),checkpoint_proof);",
    "        qwen_app::require_resident_phase_VM(policy,read_completed_native_report(buffer_proof),true);",
    "        const auto worker_price=qwen_app::resident_worker_price(worker_proof,read_completed_native_report(worker_proof));",
    "        context = llama_init_from_model(model, qwen_app::streaming_context_params(",
    "            true ? qwen_app::first_context_tokens : 4096, cache_bytes, prefill_tokens));",
    "    // Dedicated finite comparisons after the original model/context admission.",
    "    run_old_finite_campaign();",
    "}",
])


def find_host_clangxx() -> str | None:
    env_cc = os.environ.get("CXX")
    if env_cc and Path(env_cc).is_file():
        return env_cc
    found = shutil.which("clang++")
    if found:
        return found
    toolchain = Path.home() / "ps5-ai/toolchain/llvm-mingw-20261006-ucrt-x86_64/bin/clang++.exe"
    if toolchain.is_file():
        return str(toolchain)
    return None


class OpenAiApiServerBuilderTests(unittest.TestCase):
    def test_transform_candidate_entry_applies_all_production_safeguards(self) -> None:
        real_tail = (ROOT / "native/app/qwen_api_tail.inc").read_text(encoding="utf-8")
        out = builder.transform_candidate_entry(SYNTHETIC_CANDIDATE, real_tail, arm_name="2_prefix_reuse")

        self.assertIn('#define QWEN_API_ARM_NAME "2_prefix_reuse"', out)
        self.assertIn('#include "openai_server.h"', out)
        self.assertIn('#include "qwen_api_optim.h"', out)
        self.assertNotIn("O_EXCL", out)
        self.assertIn("O_TRUNC", out)
        self.assertIn('startup.admission_report + ".driver.log"', out)
        self.assertIn('/app0/qwen-runtime/app.json', out)
        self.assertIn('find(".json")', out)
        self.assertEqual(out.count("std::ifstream app_cfg(cfg_arg);"), 2)
        self.assertNotIn('std::ifstream app_cfg("/app0/qwen-runtime/app.json")', out)
        self.assertIn("std::mutex runtime_status_mutex;", out)
        self.assertIn("StatusPublishGuard", out)
        self.assertIn('openai_api_live_external_shader_integrity_bound', out)
        self.assertIn('v >= 256 && v <= 4096', out)
        self.assertNotIn('run_old_finite_campaign', out)
        self.assertIn('qwen_api::serve_openai_api(', out)

    def test_transform_candidate_entry_fails_closed_when_anchor_missing(self) -> None:
        broken = SYNTHETIC_CANDIDATE.replace("O_EXCL", "O_APPEND")
        with self.assertRaises(ValueError):
            builder.transform_candidate_entry(broken, "}")

    def test_rewrite_vfs_overlay_remaps_app_and_coexisting_p1_headers(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            app_inc = tmp_path / "repo_app"
            p1_dir = tmp_path / "p1"
            app_inc.mkdir()
            p1_dir.mkdir()
            (app_inc / "system_memory.h").write_text("// base", encoding="utf-8")
            (p1_dir / "system_memory.h").write_text("// p1 override", encoding="utf-8")
            (p1_dir / "only_p1.h").write_text("// p1 only", encoding="utf-8")

            vfs_in = {
                "version": 0,
                "roots": [
                    {
                        "type": "file",
                        "name": "C:/old/ws/PS5-Qwen-Flash-Next/native/app/device_buffer_budget.h",
                        "external-contents": str((p1_dir / "only_p1.h").resolve()),
                    }
                ],
            }
            rewritten = builder.rewrite_vfs_overlay(vfs_in, app_inc, p1_dir)
            names = {entry["name"]: entry["external-contents"] for entry in rewritten["roots"]}
            prefix = app_inc.as_posix().rstrip("/")
            self.assertIn(f"{prefix}/device_buffer_budget.h", names)
            self.assertIn(f"{prefix}/system_memory.h", names)
            self.assertEqual(names[f"{prefix}/system_memory.h"], (p1_dir / "system_memory.h").resolve().as_posix())
            self.assertNotIn(f"{prefix}/only_p1.h", names)

    def test_compile_and_link_command_rewrites(self) -> None:
        orig_cc = [
            "clang++.exe",
            "--target=x86_64-sie-ps5",
            "-ivfsoverlay",
            "D:/prov/old-vfs.json",
            "-MMD",
            "-MF",
            "out.d",
            "-IC:/old/PS5-Qwen-Flash-Next/native/app",
            "-c",
            "old_entry.cpp",
            "-o",
            "old_entry.o",
        ]
        cc = builder.build_compile_command(
            orig_cc,
            Path("D:/out/new_entry.cpp"),
            Path("D:/out/new_entry.o"),
            Path("D:/repo/native/app"),
            Path("D:/out/api_headers"),
            Path("D:/llama"),
            Path("D:/out/new-vfs.json"),
        )
        self.assertIn("-DQWEN_ALLOW_RELOCATED_CTIME=1", cc)
        self.assertNotIn("-MMD", cc)
        self.assertNotIn("-MF", cc)
        self.assertIn(str(Path("D:/out/new-vfs.json")), cc)
        self.assertIn(f"-I{Path('D:/repo/native/app')}", cc)

        orig_ld = [
            "ld.lld.exe",
            "--wrap=llama_process",
            "--wrap=llama_sampler_apply",
            "--wrap=llama_sampler_sample",
            "D:/old/cold-selector.o",
            "D:/old/P1-bd9fc70fe0a593d5-entry.o",
            "D:/old/7fc362a1e5482225-owner.o",
            "D:/old/722e9a8353869c8e-required-input-identities.o",
            "C:/missing/retained_lib.a",
            "-o",
            "D:/old/pie.elf",
        ]
        ld = builder.build_link_command(
            orig_ld,
            Path("D:/out/entry.o"),
            Path("D:/out/pie.elf"),
            {"C:/missing/retained_lib.a": "D:/retained/retained_lib.a"},
            owner_obj=Path("D:/out/owner.o"),
            identities_obj=Path("D:/out/ids.o"),
        )
        self.assertIn("--wrap=llama_process", ld)
        self.assertNotIn("--wrap=llama_sampler_apply", ld)
        self.assertNotIn("--wrap=llama_sampler_sample", ld)
        self.assertFalse(any("cold-selector.o" in item for item in ld))
        self.assertIn(str(Path("D:/out/entry.o")), ld)
        self.assertIn(str(Path("D:/out/owner.o")), ld)
        self.assertIn(str(Path("D:/out/ids.o")), ld)
        self.assertIn("D:/retained/retained_lib.a", ld)

    def test_model_identity_namespace_default_and_relocated_ctime_modes(self) -> None:
        clangxx = find_host_clangxx()
        if not clangxx:
            self.skipTest("Host clang++ not available")

        env = os.environ.copy()
        clang_dir = str(Path(clangxx).parent)
        env["PATH"] = clang_dir + os.pathsep + env.get("PATH", "")

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            default_exe = tmp_path / "min_default.exe"
            r_def = subprocess.run(
                [
                    clangxx,
                    "-std=c++20",
                    f"-I{ROOT / 'native/app'}",
                    f"-I{ROOT / 'native/qwen_flash_next'}",
                    str(ROOT / "tests/model_identity_namespace.cpp"),
                    "-o",
                    str(default_exe),
                ],
                env=env,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(r_def.returncode, 0, r_def.stderr)
            run_def = subprocess.run([str(default_exe)], env=env, capture_output=True, text=True, timeout=30)
            self.assertEqual(run_def.returncode, 0, run_def.stderr)

            reloc_cpp = tmp_path / "min_reloc.cpp"
            reloc_cpp.write_text(
                NL.join([
                    '#include "model_identity_namespace.h"',
                    "#include <stdexcept>",
                    "using namespace qwen_app;",
                    "int main() {",
                    "    const SourceIdentity dir{10, 100, 0040755, 1, 0, 0, 4096, 1700000000, 1700000000, 0};",
                    "    const SourceIdentity rec{10, 101, 0100644, 1, 0, 0, 8192, 1700000000, 1700000000, 0};",
                    "    auto m_dir = dir; auto m_rec = rec;",
                    "    m_dir[0] = m_rec[0] = 20;",
                    "    m_dir[8] += 500; m_dir[9] += 99;",
                    "    m_rec[8] += 500; m_rec[9] += 99;",
                    "    ModelIdentityNamespace ok(dir, m_dir, rec, m_rec, true);",
                    "    if (!ok.matches(m_rec, rec)) return 1;",
                    "    auto bad_size = m_rec; bad_size[6] += 1;",
                    "    if (ok.matches(bad_size, rec)) return 2;",
                    "    auto bad_mtime = m_rec; bad_mtime[7] += 1;",
                    "    if (ok.matches(bad_mtime, rec)) return 3;",
                    "    return 0;",
                    "}",
                ]),
                encoding="utf-8",
            )
            reloc_exe = tmp_path / "min_reloc.exe"
            r_rel = subprocess.run(
                [
                    clangxx,
                    "-std=c++20",
                    "-DQWEN_ALLOW_RELOCATED_CTIME=1",
                    f"-I{ROOT / 'native/app'}",
                    f"-I{ROOT / 'native/qwen_flash_next'}",
                    str(reloc_cpp),
                    "-o",
                    str(reloc_exe),
                ],
                env=env,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(r_rel.returncode, 0, r_rel.stderr)
            run_rel = subprocess.run([str(reloc_exe)], env=env, capture_output=True, text=True, timeout=30)
            self.assertEqual(run_rel.returncode, 0, f"rc={run_rel.returncode} stderr={run_rel.stderr}")


if __name__ == "__main__":
    unittest.main()
