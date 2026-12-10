#!/usr/bin/env python3
"""Automated tests for the Resource Limit Runner (project 76).

Run with:   make test
        or: python3 tests/run_tests.py

The suite drives the real compiled binary and checks the verdict it reports,
its exit code, and the JSON report it produces. Every test uses one of the
small helper programs in bin/ (built from tests/programs/) as the command
under supervision.
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RLRUN = os.path.join(ROOT, "bin", "rlrun")
PROGRAMS = os.path.join(ROOT, "bin")

# Exit codes the runner uses, mirroring src/report.h.
EXIT_OK = 0
EXIT_NONZERO = 1
EXIT_USAGE = 2
EXIT_EXEC_FAILED = 3
EXIT_CPU = 4
EXIT_MEM = 5
EXIT_NOFILE = 6
EXIT_TIMEOUT = 7
EXIT_SIGNALED = 8
EXIT_FSIZE = 9


def program(name):
    path = os.path.join(PROGRAMS, name)
    if not os.path.exists(path):
        raise unittest.SkipTest("helper program %s is not built" % name)
    return path


def run(args, timeout=60):
    """Run the runner and return (returncode, stdout, stderr)."""
    completed = subprocess.run(
        [RLRUN] + args, capture_output=True, text=True, timeout=timeout
    )
    return completed.returncode, completed.stdout, completed.stderr


def run_json(args, timeout=60):
    """Run the runner with --capture --format json and parse the report."""
    code, out, err = run(["--capture", "--format", "json"] + args, timeout=timeout)
    report = None
    for line in out.splitlines():
        line = line.strip()
        if line.startswith("{") and line.endswith("}"):
            report = json.loads(line)
    if report is None:
        raise AssertionError("no JSON report in output: %r / %r" % (out, err))
    return code, report


class WithinLimits(unittest.TestCase):
    def test_normal_run_reports_ok(self):
        code, report = run_json(["--cpu", "5", "--", program("quick")])
        self.assertEqual(code, EXIT_OK)
        self.assertEqual(report["result"]["verdict"], "ok")
        self.assertEqual(report["result"]["child_exit_status"], 0)
        self.assertFalse(report["result"]["exec_failed"])

    def test_limits_are_echoed_in_the_report(self):
        code, report = run_json(["--cpu", "7", "--mem", "64M", "--nofile", "48", "--", program("quick")])
        self.assertEqual(code, EXIT_OK)
        self.assertEqual(report["limits"]["cpu_seconds"], 7)
        self.assertEqual(report["limits"]["memory_bytes"], 64 * 1024 * 1024)
        self.assertEqual(report["limits"]["open_files"], 48)
        self.assertIsNone(report["limits"]["file_size_bytes"])

    def test_captured_output_is_included(self):
        code, report = run_json(["--cpu", "5", "--", program("quick")])
        self.assertEqual(code, EXIT_OK)
        self.assertIn("hello from a well behaved program", report["result"]["stdout"])


class LimitViolations(unittest.TestCase):
    def test_cpu_limit(self):
        code, report = run_json(["--cpu", "1", "--", program("cpu_burn")])
        self.assertEqual(code, EXIT_CPU)
        self.assertEqual(report["result"]["verdict"], "cpu-limit")
        self.assertEqual(report["result"]["terminated_by_signal"], "SIGXCPU")
        self.assertGreaterEqual(report["result"]["cpu_user_seconds"], 0.9)

    def test_memory_limit(self):
        code, report = run_json(["--mem", "32M", "--", program("mem_hog")])
        self.assertEqual(code, EXIT_MEM)
        self.assertEqual(report["result"]["verdict"], "memory-limit")
        self.assertGreaterEqual(report["result"]["peak_vm_bytes"], 30 * 1024 * 1024)

    def test_memory_limit_with_a_small_limit(self):
        code, report = run_json(["--mem", "8M", "--", program("mem_hog")])
        self.assertEqual(code, EXIT_MEM)
        self.assertEqual(report["result"]["verdict"], "memory-limit")

    def test_open_file_limit(self):
        code, report = run_json(["--nofile", "32", "--", program("fd_hog")])
        self.assertEqual(code, EXIT_NOFILE)
        self.assertEqual(report["result"]["verdict"], "nofile-limit")
        self.assertEqual(report["result"]["peak_open_fds"], 32)

    def test_wall_clock_timeout(self):
        code, report = run_json(["--cpu", "10", "--wall", "0.5", "--", program("sleeper"), "5"])
        self.assertEqual(code, EXIT_TIMEOUT)
        self.assertEqual(report["result"]["verdict"], "wall-timeout")
        self.assertTrue(report["result"]["timed_out"])
        self.assertLess(report["result"]["wall_seconds"], 3.0)

    def test_file_size_limit(self):
        with tempfile.TemporaryDirectory() as tmp:
            target = os.path.join(tmp, "big.bin")
            code, report = run_json(["--fsize", "64K", "--", program("file_writer"), target])
            self.assertEqual(code, EXIT_FSIZE)
            self.assertEqual(report["result"]["verdict"], "fsize-limit")
            self.assertEqual(report["result"]["terminated_by_signal"], "SIGXFSZ")


class CommandFailures(unittest.TestCase):
    def test_missing_command(self):
        code, report = run_json(["--cpu", "2", "--", os.path.join(PROGRAMS, "does-not-exist")])
        self.assertEqual(code, EXIT_EXEC_FAILED)
        self.assertEqual(report["result"]["verdict"], "exec-failed")
        self.assertTrue(report["result"]["exec_failed"])

    def test_nonzero_exit_without_a_limit(self):
        code, report = run_json(["--cpu", "5", "--", program("quick"), "3"])
        self.assertEqual(code, EXIT_NONZERO)
        self.assertEqual(report["result"]["verdict"], "nonzero-exit")
        self.assertEqual(report["result"]["child_exit_status"], 3)

    def test_nonzero_exit_under_a_memory_limit_is_not_blamed_on_the_limit(self):
        code, report = run_json(["--mem", "256M", "--", program("quick"), "4"])
        self.assertEqual(code, EXIT_NONZERO)
        self.assertEqual(report["result"]["verdict"], "nonzero-exit")

    def test_nonzero_exit_under_an_open_file_limit_is_not_blamed_on_the_limit(self):
        code, report = run_json(["--nofile", "64", "--", program("quick"), "5"])
        self.assertEqual(code, EXIT_NONZERO)
        self.assertEqual(report["result"]["verdict"], "nonzero-exit")

    def test_signal_without_a_limit(self):
        code, report = run_json(["--cpu", "10", "--shell", "kill -TERM $$"])
        self.assertEqual(code, EXIT_SIGNALED)
        self.assertEqual(report["result"]["verdict"], "signaled")
        self.assertEqual(report["result"]["terminated_by_signal"], "SIGTERM")


class InputValidation(unittest.TestCase):
    def test_missing_limits_is_rejected(self):
        code, out, err = run(["--", program("quick")])
        self.assertEqual(code, EXIT_USAGE)
        self.assertIn("no limits given", err)

    def test_bad_size_suffix_is_rejected(self):
        code, out, err = run(["--mem", "12X", "--", program("quick")])
        self.assertEqual(code, EXIT_USAGE)
        self.assertIn("unknown size suffix", err)

    def test_negative_number_is_rejected(self):
        code, out, err = run(["--cpu", "-4", "--", program("quick")])
        self.assertEqual(code, EXIT_USAGE)
        self.assertNotEqual(code, EXIT_OK)

    def test_zero_cpu_is_rejected(self):
        code, out, err = run(["--cpu", "0", "--", program("quick")])
        self.assertEqual(code, EXIT_USAGE)
        self.assertIn("CPU limit must be", err)

    def test_tiny_memory_limit_is_rejected(self):
        code, out, err = run(["--mem", "4096", "--", program("quick")])
        self.assertEqual(code, EXIT_USAGE)
        self.assertIn("at least 1 MiB", err)

    def test_nofile_below_stdio_is_rejected(self):
        code, out, err = run(["--nofile", "2", "--", program("quick")])
        self.assertEqual(code, EXIT_USAGE)
        self.assertIn("open-file limit must be", err)

    def test_no_command_is_rejected(self):
        code, out, err = run(["--cpu", "2"])
        self.assertEqual(code, EXIT_USAGE)
        self.assertIn("no command given", err)

    def test_capture_with_stdout_file_is_rejected(self):
        code, out, err = run(["--cpu", "2", "--capture", "--stdout", "/tmp/x", "--", program("quick")])
        self.assertEqual(code, EXIT_USAGE)
        self.assertIn("cannot be combined", err)


class ConfigurationAndOutput(unittest.TestCase):
    def test_config_file_is_used(self):
        with tempfile.TemporaryDirectory() as tmp:
            conf = os.path.join(tmp, "limits.conf")
            with open(conf, "w", encoding="utf-8") as handle:
                handle.write("# demo configuration\ncpu = 3\nmem = 32M\n")
            code, report = run_json(["--conf", conf, "--", program("quick")])
            self.assertEqual(code, EXIT_OK)
            self.assertEqual(report["limits"]["cpu_seconds"], 3)
            self.assertEqual(report["limits"]["memory_bytes"], 32 * 1024 * 1024)

    def test_command_line_overrides_config_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            conf = os.path.join(tmp, "limits.conf")
            with open(conf, "w", encoding="utf-8") as handle:
                handle.write("cpu = 3\n")
            code, report = run_json(["--conf", conf, "--cpu", "9", "--", program("quick")])
            self.assertEqual(code, EXIT_OK)
            self.assertEqual(report["limits"]["cpu_seconds"], 9)

    def test_unknown_config_key_is_reported(self):
        with tempfile.TemporaryDirectory() as tmp:
            conf = os.path.join(tmp, "limits.conf")
            with open(conf, "w", encoding="utf-8") as handle:
                handle.write("cpus = 3\n")
            code, out, err = run(["--conf", conf, "--", program("quick")])
            self.assertEqual(code, EXIT_USAGE)
            self.assertIn("unknown option", err)

    def test_stdout_redirection(self):
        with tempfile.TemporaryDirectory() as tmp:
            target = os.path.join(tmp, "out.txt")
            code, out, err = run(["--cpu", "5", "--stdout", target, "--", program("quick")])
            self.assertEqual(code, EXIT_OK)
            with open(target, encoding="utf-8") as handle:
                self.assertIn("hello from a well behaved program", handle.read())

    def test_json_file_and_log_are_written(self):
        with tempfile.TemporaryDirectory() as tmp:
            json_path = os.path.join(tmp, "report.json")
            log_path = os.path.join(tmp, "runs.jsonl")
            code, out, err = run(
                ["--cpu", "5", "--json", json_path, "--log", log_path, "--", program("quick")]
            )
            self.assertEqual(code, EXIT_OK)
            with open(json_path, encoding="utf-8") as handle:
                report = json.load(handle)
            self.assertEqual(report["result"]["verdict"], "ok")
            with open(log_path, encoding="utf-8") as handle:
                lines = [json.loads(line) for line in handle if line.strip()]
            self.assertEqual(len(lines), 1)

    def test_shell_mode(self):
        code, report = run_json(["--cpu", "5", "--shell", "echo shell-mode-ok"])
        self.assertEqual(code, EXIT_OK)
        self.assertIn("shell-mode-ok", report["result"]["stdout"])

    def test_text_report_mentions_the_verdict(self):
        code, out, err = run(["--cpu", "1", "--", program("cpu_burn")])
        self.assertEqual(code, EXIT_CPU)
        self.assertIn("CPU LIMIT EXCEEDED", out)
        self.assertIn("SIGXCPU", out)


def main():
    if not os.path.exists(RLRUN):
        print("bin/rlrun is missing; run 'make' first", file=sys.stderr)
        return 2
    suite = unittest.defaultTestLoader.loadTestsFromModule(sys.modules[__name__])
    result = unittest.TextTestRunner(verbosity=2, stream=sys.stdout).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
