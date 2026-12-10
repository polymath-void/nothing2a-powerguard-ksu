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
        self.assertIn("SOC=", p_proc.stdout)
        self.assertIn("DISP=", p_proc.stdout)

    def test_pg_ctl_subcommands_invocation(self):
        # Verify subcommands execute cleanly
        for cmd in [
            [BIN_PG_CTL, "apply_cpu_caps", "1800000", "2300000"],
            [BIN_PG_CTL, "apply_cpusets", "0-3", "0-5"],
        ]:
            proc = subprocess.run(cmd, capture_output=True, text=True, timeout=5)
            # May exit 0 or 1 depending on root permissions, but must not crash / abort
            self.assertIn(proc.returncode, [0, 1])

    def test_pg_ctl_pin_self(self):
        proc = subprocess.run(
            [BIN_PG_CTL, "pin", str(os.getpid()), "0,1,2,3,4,5,6,7"],
            capture_output=True,
            text=True,
            timeout=5,
        )
        self.assertEqual(proc.returncode, 0, f"pin failed: {proc.stderr}")

    def test_pg_ctl_action_tui_piped_and_pty_input(self):
        # Piped input: '0' exits cleanly without modifying profile
        proc = subprocess.run(
            [BIN_PG_CTL, "action"],
            input="0\n",
            capture_output=True,
            text=True,
            timeout=5,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("PowerGuard v3.2", proc.stdout)
        self.assertIn("Exiting without changes.", proc.stdout)

        # Real PTY single-keypress input (no Enter) verifies raw termios mode
        import pty, select, time
        master, slave = pty.openpty()
        p = subprocess.Popen(
            [BIN_PG_CTL, "action"],
            stdin=slave,
            stdout=slave,
            stderr=slave,
            close_fds=True,
        )
        os.close(slave)
        try:
            out = b""
            deadline = time.time() + 3.0
            while time.time() < deadline and b"Press [1-7, 0/q]" not in out:
                r, _, _ = select.select([master], [], [], 0.2)
                if r:
                    out += os.read(master, 4096)
            self.assertIn(b"Press [1-7, 0/q]", out)
            os.write(master, b"q")  # Single keypress without newline
            rc = p.wait(timeout=3)
            while select.select([master], [], [], 0.1)[0]:
                try:
                    chunk = os.read(master, 4096)
                    if not chunk:
                        break
                    out += chunk
                except OSError:
                    break
            self.assertEqual(rc, 0)
            self.assertIn(b"Exiting without changes.", out)
        finally:
            os.close(master)
            if p.poll() is None:
                p.kill()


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

        # D-20 & Multi-zone thermal guard: Native C engine implements dual-zone hysteresis
        with open(SRC_C, "r", encoding="utf-8") as f:
            src_c = f.read()
        self.assertIn("430", src_c)       # 43.0C battery trip
        self.assertIn("395", src_c)       # 39.5C battery clear
        self.assertIn("70000", src_c)     # 70.0C SoC trip
        self.assertIn("56000", src_c)     # 56.0C SoC clear
        self.assertNotIn("apply_charge_bypass", src_c)
        self.assertNotIn("battery/reset", src_c)
        self.assertNotIn("battery/disable", src_c)

        # D-22 guard: daemon.sh must hand off to native C binary
        self.assertIn('exec "$BIN" daemon', daemon)

        # D-25 & D-26 guards: WriteCache readback tracking + persistent state
        self.assertIn("readback", src_c)
        self.assertIn("/data/adb/pacman-powerguard", src_c)

        # Scope A & B guards: CPU caps & Cpuset isolation in common.sh
        self.assertIn("apply_cpu_caps", common)
        self.assertIn("apply_cpusets", common)
        self.assertNotIn("charge_bypass", common)


if __name__ == "__main__":
    unittest.main()
