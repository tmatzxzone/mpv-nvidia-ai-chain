#!/usr/bin/env python3
"""Structural, include-resolution, C ABI, and runtime SHA-256 verification
for the ported Veyra-NRVideo DirectML + HLSL VFG backend (vfg-dml-backend/)."""

import hashlib
import pathlib
import re
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
BACKEND = ROOT / "vfg-dml-backend"

EXPECTED_SM60_SHADERS = [
    "VfgAmdPreprocess",
    "VfgAmdWindowCrossAttn",
    "VfgAmdFlowMidWarp",
    "VfgAmdFinalMerge",
    "VfgAmdShotChange",
    "VfgAmdMedPreprocess",
    "VfgAmdMedMidWarp",
    "VfgAmdMedFinalWarp",
    "VfgAmdMedWindowAttn",
    "VfgAmdMedExactGelu",
]

EXPECTED_SM66_SHADERS = [
    "VfgAmdHighDwGelu",
    "VfgAmdWindowCrossAttnCompact",
    "VfgAmdFinalMergeDirect",
    "VfgAmdFlowMidWarpSlot",
    "VfgAmdMedWindowAttnSm66",
]

EXPECTED_DLL_SHA256 = {
    "DirectML.dll": "9c9e6d822561c6c41b90e6994b3e8857cf1d66dbfb1e0c4c799c7c89b4e92da1",
    "onnxruntime.dll": "e7eedec6a6f26dc39dc948276a75ef6d2bee3fff944d874ceed0bbd3b97bff40",
    "onnxruntime_providers_shared.dll": "265c8daf29637cb259cac8be9f08f2cd45f3883f0f0e4949cbfddd5b4cbec3b6",
}


class VfgDmlBackendTests(unittest.TestCase):
    def test_shaders_and_includes_present(self):
        shader_dir = BACKEND / "shaders"
        for name in EXPECTED_SM60_SHADERS + EXPECTED_SM66_SHADERS:
            path = shader_dir / f"{name}.hlsl"
            self.assertTrue(path.is_file(), f"missing shader: {path}")
        for inc in ("VfgHudGuard.hlsli", "HudPanel.hlsli"):
            self.assertTrue((shader_dir / inc).is_file(), f"missing shader include: {inc}")

        # Verify every local #include "..." in shaders resolves.
        inc_re = re.compile(r'^\s*#include\s+"([^"]+)"', re.MULTILINE)
        for p in sorted(shader_dir.glob("*.hlsl*")):
            text = p.read_text(encoding="utf-8", errors="replace")
            for target in inc_re.findall(text):
                resolved = (p.parent / target).resolve()
                self.assertTrue(resolved.is_file(), f"{p.name}: unresolved include {target}")

    def test_cpp_local_includes_resolve(self):
        inc_roots = [BACKEND / "include", BACKEND / "src", BACKEND / "third_party" / "directmlx"]
        inc_re = re.compile(r'^\s*#include\s+"([^"]+)"', re.MULTILINE)
        sources = list((BACKEND / "src").rglob("*.cpp")) + list((BACKEND / "src").rglob("*.h"))
        self.assertGreaterEqual(len(sources), 8)
        for src in sorted(sources):
            text = src.read_text(encoding="utf-8", errors="replace")
            for target in inc_re.findall(text):
                candidates = [(src.parent / target).resolve()] + [
                    (root / target).resolve() for root in inc_roots
                ]
                self.assertTrue(
                    any(c.is_file() for c in candidates),
                    f"{src.relative_to(BACKEND)}: unresolved include \"{target}\"",
                )

    def test_cmake_lists_all_sources_and_shaders(self):
        cmake = (BACKEND / "CMakeLists.txt").read_text(encoding="utf-8")
        for name in EXPECTED_SM60_SHADERS + EXPECTED_SM66_SHADERS:
            self.assertIn(name, cmake, f"CMakeLists.txt missing shader {name}")
        for src in (
            "src/VfgAmdDmlBackend.cpp",
            "src/VfgDmlGraphBuilder.cpp",
            "src/VfgEma32OnnxBuilder.cpp",
            "src/VfgMediumOnnxBuilder.cpp",
            "src/veyra_compat.cpp",
            "src/vfg_dml_c_api.cpp",
        ):
            self.assertIn(src, cmake, f"CMakeLists.txt missing source {src}")
        self.assertTrue((BACKEND / "third_party" / "directmlx" / "DirectMLX.h").is_file())
        self.assertTrue((BACKEND / "third_party" / "directmlx" / "LICENSE").is_file())

    def test_c_abi_header_compiles_strict_c11(self):
        with tempfile.TemporaryDirectory() as tmp:
            c_file = pathlib.Path(tmp) / "check_abi.c"
            o_file = pathlib.Path(tmp) / "check_abi.o"
            c_file.write_text(
                """
#include "vfg_dml_api.h"
int check_symbols(void) {
    vfg_dml_config cfg = {0};
    cfg.abi_version = VFG_DML_ABI_VERSION;
    cfg.format = VFG_DML_FMT_RGBA8;
    cfg.quality = VFG_DML_QUALITY_HIGH;
    (void)vfg_dml_abi_version;
    (void)vfg_dml_is_available;
    (void)vfg_dml_create;
    (void)vfg_dml_push_frame;
    (void)vfg_dml_generate_frame;
    (void)vfg_dml_get_shared_handles;
    (void)vfg_dml_capture_shared;
    (void)vfg_dml_generate_shared;
    (void)vfg_dml_reset;
    (void)vfg_dml_destroy;
    return (int)cfg.abi_version;
}
""",
                encoding="utf-8",
            )
            subprocess.run(
                [
                    "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-I", str(BACKEND / "include"),
                    "-c", str(c_file), "-o", str(o_file),
                ],
                check=True,
            )

    def test_patch_hunk_counts_and_fallback_hooks(self):
        patch = (ROOT / "vfx-filters.patch").read_text(encoding="utf-8")
        for relpath, required in [
            ("video/filter/vfg_proc.h", ["VFG_ERR_UNSUPPORTED_GPU", "VFG_BACKEND_DML", "vfg_backend_name"]),
            ("video/filter/vfg_proc.c", [
                "VFG_DML_ABI_VERSION_EXPECTED 2",
                "vfg_dml_backend.dll",
                "cuImportExternalMemory",
                "cuImportExternalSemaphore",
                "cuSignalExternalSemaphoresAsync",
                "cuWaitExternalSemaphoresAsync",
                "VFG_ERR_UNSUPPORTED_GPU",
            ]),
            ("video/filter/vf_vfg.c", ["backend=%s", "vfg_backend_name(p->vfg.backend)"]),
        ]:
            marker = f"diff --git a/{relpath} b/{relpath}\n"
            self.assertIn(marker, patch)
            part = patch.split(marker, 1)[1].split("\ndiff --git ", 1)[0]
            m = re.search(r"^@@ -0,0 \+1,(\d+) @@\n", part, re.MULTILINE)
            self.assertIsNotNone(m, f"missing hunk header for {relpath}")
            expected = int(m.group(1))
            added = [l for l in part[m.end():].splitlines() if l.startswith("+")]
            self.assertEqual(len(added), expected, f"hunk count mismatch in {relpath}: {len(added)} != {expected}")
            for token in required:
                self.assertIn(token, part, f"{relpath} missing expected token: {token}")

    def test_content_vfg_dml_runtime_hashes(self):
        runtime_dir = pathlib.Path("/content/vfg-dml")
        if not runtime_dir.is_dir():
            self.skipTest("/content/vfg-dml not present")
        for name, expected in EXPECTED_DLL_SHA256.items():
            path = runtime_dir / name
            self.assertTrue(path.is_file(), f"missing runtime DLL: {path}")
            actual = hashlib.sha256(path.read_bytes()).hexdigest()
            self.assertEqual(actual, expected, f"SHA-256 mismatch for {name}")


if __name__ == "__main__":
    unittest.main()
