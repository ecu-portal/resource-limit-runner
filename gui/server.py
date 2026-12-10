#!/usr/bin/env python3
"""Web control panel for the Resource Limit Runner (project 76).

The page in gui/static/ is only a front end: every run goes through the
compiled bin/rlrun binary, exactly as it would from a terminal, and the panel
displays the JSON report the binary produced. Nothing is simulated.

Usage:
    python3 gui/server.py [--port 8080] [--runner PATH] [--open]

Only the Python standard library is used, so there is nothing to install
beyond Python 3 itself.
"""

import argparse
import json
import os
import shlex
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import unquote, urlparse

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STATIC_DIR = os.path.join(ROOT, "gui", "static")
DEFAULT_RUNNER = os.path.join(ROOT, "bin", "rlrun")
HISTORY_PATH = os.path.join(ROOT, "gui", "runs.jsonl")
HISTORY_LIMIT = 40

CONTENT_TYPES = {
    ".html": "text/html; charset=utf-8",
    ".js": "application/javascript; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".svg": "image/svg+xml",
    ".png": "image/png",
}

# Ready-made scenarios so a demonstration needs no typing. Each one exercises a
# different part of the tool; "expect" is shown in the panel before running.
PRESETS = [
    {
        "name": "Well behaved program",
        "expect": "within limits",
        "note": "A short program that finishes normally inside every limit.",
        "command": "./bin/quick",
        "limits": {"cpu": 2, "mem": "64M"},
        "wall": 5,
    },
    {
        "name": "CPU burn",
        "expect": "CPU limit",
        "note": "An endless loop; the kernel raises SIGXCPU when the CPU limit is used up.",
        "command": "./bin/cpu_burn",
        "limits": {"cpu": 1},
        "wall": 10,
    },
    {
        "name": "Memory hog",
        "expect": "memory limit",
        "note": "Allocates until malloc fails; the address-space limit causes the failure.",
        "command": "./bin/mem_hog",
        "limits": {"mem": "32M"},
        "wall": 10,
    },
    {
        "name": "Open-file hog",
        "expect": "open-file limit",
        "note": "Opens descriptors until the table is full and open() returns EMFILE.",
        "command": "./bin/fd_hog",
        "limits": {"nofile": 32},
        "wall": 10,
    },
    {
        "name": "Sleeping process",
        "expect": "wall timeout",
        "note": "Burns no CPU at all, so only the runner's own wall-clock guard stops it.",
        "command": "./bin/sleeper 30",
        "limits": {"cpu": 5},
        "wall": 1,
    },
    {
        "name": "Large file write",
        "expect": "file-size limit",
        "note": "Writes until the kernel raises SIGXFSZ at the file-size limit.",
        "command": "./bin/file_writer /tmp/rlrun_demo.bin",
        "limits": {"fsize": "64K"},
        "wall": 10,
    },
    {
        "name": "Command that does not exist",
        "expect": "could not start",
        "note": "Shows how a failed exec is reported instead of being hidden.",
        "command": "./bin/does-not-exist",
        "limits": {"cpu": 2},
        "wall": 5,
    },
]


class ValidationError(Exception):
    pass


def parse_positive_int(name, raw, minimum, maximum):
    if raw is None or raw == "":
        return None
    try:
        value = int(str(raw).strip())
    except ValueError:
        raise ValidationError("%s must be a whole number" % name)
    if value < minimum or value > maximum:
        raise ValidationError("%s must be between %d and %d" % (name, minimum, maximum))
    return value


SIZE_SUFFIXES = {"k": 1024, "m": 1024 * 1024, "g": 1024 * 1024 * 1024}


def parse_size(name, raw):
    if raw is None or str(raw).strip() == "":
        return None
    text = str(raw).strip().lower()
    multiplier = 1
    if text[-1] in SIZE_SUFFIXES:
        multiplier = SIZE_SUFFIXES[text[-1]]
        text = text[:-1]
    elif text.endswith("kb") or text.endswith("mb") or text.endswith("gb"):
        multiplier = SIZE_SUFFIXES[text[-2]]
        text = text[:-2]
    try:
        value = int(float(text) * multiplier)
    except ValueError:
        raise ValidationError("%s must be a number, optionally with K, M or G" % name)
    return value


def parse_seconds(name, raw):
    if raw is None or str(raw).strip() == "":
        return None
    try:
        value = float(str(raw).strip())
    except ValueError:
        raise ValidationError("%s must be a number of seconds" % name)
    if value <= 0 or value > 86400:
        raise ValidationError("%s must be greater than 0 and at most 86400" % name)
    return value


def build_command(payload):
    """Turns the form values into the exact argv handed to bin/rlrun."""
    command = (payload.get("command") or "").strip()
    if not command:
        raise ValidationError("give a command to run")

    cpu = parse_positive_int("CPU limit", payload.get("cpu"), 1, 86400)
    nofile = parse_positive_int("open-file limit", payload.get("nofile"), 3, 1048576)
    mem = parse_size("memory limit", payload.get("mem"))
    fsize = parse_size("file-size limit", payload.get("fsize"))
    wall = parse_seconds("wall-clock limit", payload.get("wall"))

    if mem is not None and mem < 1024 * 1024:
        raise ValidationError("memory limit must be at least 1 MiB")
    if fsize is not None and fsize <= 0:
        raise ValidationError("file-size limit must be greater than zero")
    if cpu is None and mem is None and nofile is None and fsize is None:
        raise ValidationError("set at least one limit: CPU, memory, open files or file size")

    args = ["--capture", "--format", "json"]
    label = (payload.get("label") or "").strip()
    if label:
        args += ["--label", label]
    if cpu is not None:
        args += ["--cpu", str(cpu)]
    if mem is not None:
        args += ["--mem", str(mem)]
    if nofile is not None:
        args += ["--nofile", str(nofile)]
    if fsize is not None:
        args += ["--fsize", str(fsize)]
    if wall is not None:
        args += ["--wall", str(wall)]

    if payload.get("shell"):
        args += ["--shell", command]
    else:
        try:
            argv = shlex.split(command)
        except ValueError as error:
            raise ValidationError("cannot read the command line: %s" % error)
        if not argv:
            raise ValidationError("give a command to run")
        args += ["--"] + argv
    return args, wall


class Runner:
    def __init__(self, path):
        self.path = path
        self.lock = threading.Lock()
        self.history = []
        self._load_history()

    def _load_history(self):
        if not os.path.exists(HISTORY_PATH):
            return
        try:
            with open(HISTORY_PATH, encoding="utf-8") as handle:
                for line in handle:
                    line = line.strip()
                    if line:
                        self.history.append(json.loads(line))
        except (OSError, ValueError):
            self.history = []
        self.history = self.history[-HISTORY_LIMIT:]

    def _remember(self, entry):
        with self.lock:
            self.history.append(entry)
            self.history = self.history[-HISTORY_LIMIT:]
            try:
                with open(HISTORY_PATH, "a", encoding="utf-8") as handle:
                    handle.write(json.dumps(entry) + "\n")
            except OSError:
                pass

    def available(self):
        return os.path.isfile(self.path) and os.access(self.path, os.X_OK)

    def version(self):
        try:
            done = subprocess.run([self.path, "--version"], capture_output=True, text=True, timeout=5)
            return done.stdout.strip() or done.stderr.strip()
        except (OSError, subprocess.SubprocessError):
            return ""

    def run(self, payload):
        args, wall = build_command(payload)
        if not self.available():
            raise ValidationError(
                "the runner binary is missing at %s - run 'make' in the project folder first"
                % self.path
            )
        timeout = 30.0 + (wall if wall else 0.0)
        started = time.time()
        try:
            done = subprocess.run(
                [self.path] + args, capture_output=True, text=True, timeout=timeout
            )
        except subprocess.TimeoutExpired:
            raise ValidationError("the runner did not finish within %.0f s" % timeout)
        duration = time.time() - started

        report = None
        for line in done.stdout.splitlines():
            line = line.strip()
            if line.startswith("{") and line.endswith("}"):
                try:
                    report = json.loads(line)
                except ValueError:
                    report = None
        entry = {
            "time": time.strftime("%Y-%m-%d %H:%M:%S"),
            "command": " ".join(args[args.index("--") + 1 :]) if "--" in args else payload.get("command"),
            "argv": args,
            "duration": round(duration, 3),
            "runner_exit_code": done.returncode,
        }
        if report is None:
            entry["verdict"] = "usage-error"
            entry["headline"] = "NOT RUN"
            entry["reason"] = done.stderr.strip() or "the runner produced no report"
            self._remember(entry)
            return {"ok": False, "error": entry["reason"], "entry": entry, "argv": args}
        result = report["result"]
        entry.update(
            {
                "verdict": result["verdict"],
                "headline": result["headline"],
                "reason": result["reason"],
                "wall_seconds": result["wall_seconds"],
                "cpu_seconds": result["cpu_user_seconds"] + result["cpu_system_seconds"],
            }
        )
        self._remember(entry)
        return {"ok": True, "report": report, "entry": entry, "argv": args}


RUNNER = None


class Handler(BaseHTTPRequestHandler):
    server_version = "rlrun-gui/1.0"

    def log_message(self, fmt, *args):  # quieter console
        if os.environ.get("RLRUN_GUI_VERBOSE"):
            super().log_message(fmt, *args)

    def _send(self, status, body, content_type="application/json; charset=utf-8"):
        if isinstance(body, (dict, list)):
            body = json.dumps(body)
        data = body.encode("utf-8") if isinstance(body, str) else body
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def _static(self, path):
        name = "index.html" if path in ("/", "") else unquote(path).lstrip("/")
        target = os.path.normpath(os.path.join(STATIC_DIR, name))
        if not target.startswith(STATIC_DIR) or not os.path.isfile(target):
            self._send(404, {"error": "not found"})
            return
        _, ext = os.path.splitext(target)
        with open(target, "rb") as handle:
            self._send(200, handle.read(), CONTENT_TYPES.get(ext, "application/octet-stream"))

    def do_GET(self):
        path = urlparse(self.path).path
        if path == "/api/presets":
            self._send(200, {"presets": PRESETS})
        elif path == "/api/health":
            self._send(
                200,
                {
                    "runner": RUNNER.path,
                    "available": RUNNER.available(),
                    "version": RUNNER.version(),
                    "python": sys.version.split()[0],
                },
            )
        elif path == "/api/history":
            with RUNNER.lock:
                items = list(reversed(RUNNER.history[-20:]))
            self._send(200, {"history": items})
        else:
            self._static(path)

    def do_POST(self):
        path = urlparse(self.path).path
        if path != "/api/run":
            self._send(404, {"error": "not found"})
            return
        length = int(self.headers.get("Content-Length") or 0)
        try:
            payload = json.loads(self.rfile.read(length) or b"{}")
        except ValueError:
            self._send(400, {"error": "the request body was not valid JSON"})
            return
        try:
            outcome = RUNNER.run(payload)
        except ValidationError as error:
            self._send(400, {"error": str(error)})
            return
        except Exception as error:  # keep the panel alive on unexpected failures
            self._send(500, {"error": "runner error: %s" % error})
            return
        self._send(200, outcome)


def main():
    global RUNNER
    parser = argparse.ArgumentParser(description="Control panel for the Resource Limit Runner")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--runner", default=DEFAULT_RUNNER)
    parser.add_argument("--open", action="store_true", help="open the panel in a browser")
    options = parser.parse_args()

    RUNNER = Runner(os.path.abspath(options.runner))
    if not RUNNER.available():
        print("warning: %s is missing or not executable; run 'make' first" % RUNNER.path)

    server = ThreadingHTTPServer((options.host, options.port), Handler)
    url = "http://%s:%d/" % (options.host, options.port)
    print("Resource Limit Runner control panel: %s" % url)
    print("runner: %s" % RUNNER.path)
    print("press Ctrl+C to stop")
    if options.open:
        import webbrowser

        threading.Timer(0.5, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nstopped")
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
