#!/usr/bin/env python3
"""
Deterministic Architecture & Integration Test Suite for ksu-perfbatt (PowerGuard v1.4 + HAMA-Eco).
Executes real binary, shell, and Python checks with zero mocks.
"""

import os
import re
import subprocess
import sys
import tempfile
import unittest

ROOT_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
MOD_DIR = os.path.join(ROOT_DIR, "pacman-powerguard")
SRC_C = os.path.join(MOD_DIR, "src", "pg_ctl.c")
BIN_PG_CTL = os.path.join(MOD_DIR, "bin", "pg_ctl")
AI_RUNNER = os.path.join(ROOT_DIR, "scripts", "ai_runner.py")

sys.path.insert(0, os.path.join(ROOT_DIR, "scripts"))
import ai_runner  # noqa: E402


class TestPowerGuardNativeEngine(unittest.TestCase):
    """Verifies the C native engine (pg_ctl.c and bin/pg_ctl)."""

    def test_c_syntax_and_zero_warnings(self):
        proc = subprocess.run(
            ["clang", "-fsyntax-only", "-Wall", "-Wextra", "-Werror", SRC_C],
            capture_output=True,
            text=True,
            timeout=15,
        )
        self.assertEqual(proc.returncode, 0, f"clang failed: {proc.stderr}")

    def test_pg_ctl_binary_exists_and_executable(self):
        self.assertTrue(os.path.isfile(BIN_PG_CTL), "bin/pg_ctl missing")
        self.assertTrue(os.access(BIN_PG_CTL, os.X_OK), "bin/pg_ctl not executable")

    def test_pg_ctl_read_write_roundtrip(self):
        with tempfile.NamedTemporaryFile("w+", delete=False) as tf:
            tmp_path = tf.name
        try:
            w_proc = subprocess.run(
                [BIN_PG_CTL, "w", tmp_path, "905000"],
                capture_output=True,
                text=True,
                timeout=5,
            )
            self.assertEqual(w_proc.returncode, 0)
            r_proc = subprocess.run(
                [BIN_PG_CTL, "r", tmp_path],
                capture_output=True,
                text=True,
                timeout=5,
            )
            self.assertEqual(r_proc.returncode, 0)
            self.assertEqual(r_proc.stdout.strip(), "905000")
        finally:
            if os.path.exists(tmp_path):
                os.remove(tmp_path)

    def test_pg_ctl_metrics_and_poll_status(self):
        m_proc = subprocess.run(
            [BIN_PG_CTL, "metrics"], capture_output=True, text=True, timeout=5
        )
        self.assertEqual(m_proc.returncode, 0)
        self.assertIn("TEMP=", m_proc.stdout)
        self.assertIn("CPU0=", m_proc.stdout)
        self.assertIn("CPU6=", m_proc.stdout)

        p_proc = subprocess.run(
            [BIN_PG_CTL, "poll_status"], capture_output=True, text=True, timeout=5
        )
        self.assertEqual(p_proc.returncode, 0)
        self.assertIn("TEMP=", p_proc.stdout)
        self.assertIn("CHG=", p_proc.stdout)

    def test_pg_ctl_pin_self(self):
        proc = subprocess.run(
            [BIN_PG_CTL, "pin", str(os.getpid()), "0,1,2,3,4,5,6,7"],
            capture_output=True,
            text=True,
            timeout=5,
        )
        self.assertEqual(proc.returncode, 0, f"pin failed: {proc.stderr}")


class TestKernelSUModuleScriptsAndInvariants(unittest.TestCase):
    """Verifies shell syntax and architectural anti-hallucination rules from RULES.md & DEFECTS.md."""

    SHELL_SCRIPTS = [
        "common.sh",
        "post-fs-data.sh",
        "service.sh",
        "daemon.sh",
        "action.sh",
        "uninstall.sh",
        "customize.sh",
        "_selftest.sh",
    ]

    def test_all_shell_scripts_syntax_valid(self):
        for name in self.SHELL_SCRIPTS:
            path = os.path.join(MOD_DIR, name)
            self.assertTrue(os.path.isfile(path), f"Missing script: {name}")
            proc = subprocess.run(
                ["sh", "-n", path], capture_output=True, text=True, timeout=5
            )
            self.assertEqual(proc.returncode, 0, f"sh -n failed on {name}: {proc.stderr}")

    def test_defect_regression_guards(self):
        with open(os.path.join(MOD_DIR, "common.sh"), "r", encoding="utf-8") as f:
            common = f.read()
        with open(os.path.join(MOD_DIR, "post-fs-data.sh"), "r", encoding="utf-8") as f:
            post_fs = f.read()
        with open(os.path.join(MOD_DIR, "daemon.sh"), "r", encoding="utf-8") as f:
            daemon = f.read()

        # D-08 guard: sput must forward all 3 args ($1 $2 $3)
        self.assertIn('settings put "$1" "$2" "$3"', common)

        # D-16 guard: post-fs-data.sh must call save_orig_hw and NEVER save_orig_settings
        self.assertIn("save_orig_hw", post_fs)
        self.assertNotIn("save_orig_settings", post_fs)

        # D-17 guard: apply_profile must handle "auto" explicitly and return 0
        self.assertIn('if [ "$1" = "auto" ]', common)

        # D-18 guard: zero dynamic swapoff/zram_resize in runtime code
        self.assertNotRegex(common, r"^\s*swapoff\b")
        self.assertNotRegex(daemon, r"^\s*swapoff\b")

        # D-20 guard: thermal hysteresis trip 410 and clear 390 in daemon.sh
        self.assertIn("-ge 410", daemon)
        self.assertIn("-le 390", daemon)


class TestHAMAEcoAIRunner(unittest.TestCase):
    """Verifies scripts/ai_runner.py CLI, command generation, and OPP tables."""

    def test_opp_tiers_and_cpu_caps(self):
        self.assertEqual(ai_runner.GPU_OPP["eco"], "692000")
        self.assertEqual(ai_runner.GPU_OPP["balanced"], "905000")
        self.assertEqual(ai_runner.GPU_OPP["sprint"], "1010000")
        self.assertEqual(ai_runner.CPU_CAPS["eco"], "1900000")

    def test_dry_run_modes(self):
        for mode, kv_type in [("eco", "q4_0"), ("balanced", "q8_0"), ("sprint", None)]:
            proc = subprocess.run(
                [
                    sys.executable,
                    AI_RUNNER,
                    "--mode",
                    mode,
                    "--ctx-size",
                    "4096",
                    "--dry-run",
                ],
                capture_output=True,
                text=True,
                timeout=10,
            )
            self.assertEqual(proc.returncode, 0, f"ai_runner dry-run failed for {mode}: {proc.stderr}")
            self.assertIn("taskset -c 6,7 llama-cli", proc.stdout)
            self.assertIn("-c 4096", proc.stdout)
            if kv_type:
                self.assertIn(f"-ctk {kv_type} -ctv {kv_type}", proc.stdout)


if __name__ == "__main__":
    unittest.main()
