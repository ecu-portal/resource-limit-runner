#!/usr/bin/env python3
"""Experiment for the two research additions in project 76.

Two experiments, both driven through the real binary so the numbers describe the
delivered code and not a model of it:

1. attribution: a set of workloads whose true cause is known by construction,
   run under both rules (legacy 90% heuristic and --attribute stats), scored for
   accuracy, false blames (a limit blamed for a failure that was not a limit)
   and abstentions (the statistical rule answering "ambiguous").

2. calibration: a history of runs of one command, then held-out runs of the same
   command, comparing three rules for choosing a memory limit - the empirical
   quantile with margin (implemented in the binary), the maximum of the history,
   and mean + one standard deviation - by how often held-out runs exceed the
   chosen limit. The target is the quantile tail (5%).

Outputs experiments/results.md (markdown tables) and experiments/results.csv.
"""

import json
import os
import statistics
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "experiments")
RLRUN = os.path.join(ROOT, "bin", "rlrun")

LIMIT_VERDICTS = {"cpu-limit", "memory-limit", "nofile-limit", "fsize-limit", "wall-timeout"}

# Ground truth names the cause; the binary reports the stable verdict name.
TRUTH_TO_VERDICT = {
    "ok": "ok",
    "cpu": "cpu-limit",
    "memory": "memory-limit",
    "nofile": "nofile-limit",
    "timeout": "wall-timeout",
    "fsize": "fsize-limit",
    "nonzero": "nonzero-exit",
    "signaled": "signaled",
}

CASES = [
    # name, ground truth, extra args
    ("clean_run", "ok", ["--cpu", "5", "--mem", "64M", "--", "./bin/quick"]),
    ("cpu_bound_loop", "cpu", ["--cpu", "1", "--", "./bin/cpu_burn"]),
    ("memory_hog", "memory", ["--mem", "32M", "--", "./bin/mem_hog"]),
    ("descriptor_hog", "nofile", ["--nofile", "8", "--", "./bin/fd_hog"]),
    ("slow_command", "timeout", ["--cpu", "5", "--wall", "1", "--", "./bin/sleeper", "5"]),
    ("big_file", "fsize", ["--fsize", "64K", "--", "./bin/file_writer", "1"]),
    ("exit_status_3", "nonzero", ["--cpu", "5", "--shell", "exit 3"]),
    ("segfault", "signaled", ["--cpu", "5", "--shell", "kill -SEGV $$"]),
    ("trap_97_percent", "nonzero", ["--mem", "40M", "--", "./bin/mem_near", "36", "1"]),
    ("trap_75_percent", "nonzero", ["--mem", "40M", "--", "./bin/mem_near", "30", "1"]),
    ("borderline_94_percent", "nonzero", ["--mem", "41M", "--", "./bin/mem_near", "36", "1"]),
]


def run(args):
    proc = subprocess.run([RLRUN, "--format", "json"] + args, capture_output=True, text=True,
                          timeout=120)
    line = ""
    for candidate in proc.stdout.splitlines():
        if candidate.startswith("{"):
            line = candidate
    if not line:
        raise SystemExit("no JSON from rlrun %s: %s" % (" ".join(args), proc.stderr[-400:]))
    return json.loads(line)


def attribution_experiment():
    rows = []
    for name, truth, args in CASES:
        legacy = run(args)["result"]
        stats = run(["--attribute", "stats"] + args)["result"]
        rows.append({
            "case": name,
            "truth": truth,
            "legacy": legacy["verdict"],
            "legacy_code": legacy["exit_code"],
            "stats": stats["verdict"],
            "stats_confidence": stats.get("confidence"),
        })
    return rows


def score(rows, rule):
    correct = wrong = abstain = 0
    false_blames = 0
    confidences = []
    for row in rows:
        verdict = row[rule]
        if verdict == "ambiguous":
            abstain += 1
            continue
        expected = TRUTH_TO_VERDICT[row["truth"]]
        if verdict == expected:
            correct += 1
        else:
            wrong += 1
            if row["truth"] in {"ok", "nonzero", "signaled"} and verdict in LIMIT_VERDICTS:
                false_blames += 1
        if rule == "stats" and row["stats_confidence"] is not None:
            confidences.append((row["stats_confidence"], verdict == expected))
    total = len(rows)
    accuracy = correct / total
    return {
        "correct": correct,
        "wrong": wrong,
        "abstain": abstain,
        "accuracy": accuracy,
        "false_blames": false_blames,
        "confidences": confidences,
    }


def expected_calibration_error(pairs):
    """Bin the stated confidences and compare each bin's mean to its hit rate."""
    if not pairs:
        return 0.0, []
    bins = [(0.0, 0.7), (0.7, 0.9), (0.9, 0.95), (0.95, 1.01)]
    total = len(pairs)
    ece = 0.0
    detail = []
    for low, high in bins:
        inside = [(c, hit) for c, hit in pairs if low <= c < high]
        if not inside:
            continue
        mean_conf = sum(c for c, _ in inside) / len(inside)
        hit_rate = sum(1 for _, hit in inside if hit) / len(inside)
        weight = len(inside) / total
        ece += weight * abs(mean_conf - hit_rate)
        detail.append((low, high, len(inside), mean_conf, hit_rate))
    return ece, detail


def calibration_experiment(samples=25, holdout=60, quantile=0.95):
    history_path = os.path.join(OUT, "history.jsonl")
    if os.path.exists(history_path):
        os.remove(history_path)
    history_peaks = []
    # History: one command, varying how much memory it really needs.
    for index in range(samples):
        mib = 12 + (index % 13)
        result = run(["--mem", "64M", "--log", history_path, "--", "./bin/mem_near",
                      str(mib), "0"])["result"]
        history_peaks.append(max(result["peak_rss_bytes"], result["peak_vm_bytes"]))

    # Held-out runs of the same command.
    holdout_peaks = []
    for index in range(holdout):
        mib = 12 + ((index * 7) % 13)
        result = run(["--mem", "64M", "--", "./bin/mem_near", str(mib), "0"])["result"]
        holdout_peaks.append(max(result["peak_rss_bytes"], result["peak_vm_bytes"]))

    # Rule A: the implemented calibration.
    proc = subprocess.run([RLRUN, "--calibrate", "--calibrate-history", history_path,
                           "--calibrate-quantile", str(quantile), "--", "./bin/mem_near", "12",
                           "0"], capture_output=True, text=True, timeout=60)
    text = proc.stdout
    quantile_rule = None
    for line in text.splitlines():
        if "-> limit" in line and "mem" in text.splitlines()[0]:
            pass
    # Parse the rendered suggestion for memory.
    for line in text.splitlines():
        stripped = line.strip()
        if stripped.startswith("mem :") and "-> limit" in stripped:
            raw = stripped.split("-> limit")[1].strip()
            quantile_rule = parse_size(raw)

    # Rule B and C computed in Python from the same history.
    maximum_rule = max(history_peaks)
    mean = statistics.fmean(history_peaks)
    sd = statistics.pstdev(history_peaks)
    mean_rule = mean + sd

    def exceedance(limit):
        if limit is None:
            return None, None
        over = sum(1 for peak in holdout_peaks if peak > limit)
        return over, over / len(holdout_peaks)

    ordered = sorted(history_peaks)
    raw_index = min(len(ordered) - 1, int(round(quantile * (len(ordered) - 1))))
    raw_quantile_rule = ordered[raw_index]
    rules = {
        "p95, no margin": raw_quantile_rule,
        "p95 + 15% margin (implemented)": quantile_rule,
        "max of history": maximum_rule,
        "mean + 1 sd": mean_rule,
    }
    table = []
    for name, limit in rules.items():
        over, rate = exceedance(limit)
        table.append({
            "rule": name,
            "limit_bytes": limit,
            "limit_mib": round(limit / (1024 * 1024), 2) if limit else None,
            "holdout_runs_over": over,
            "exceedance_rate": rate,
            "calibration_error": abs(rate - (1 - quantile)) if rate is not None else None,
        })
    return table, text


def parse_size(text):
    text = text.strip()
    number = ""
    for char in text:
        if char.isdigit() or char == ".":
            number += char
        else:
            break
    value = float(number)
    upper = text.upper()
    if "GIB" in upper or upper.endswith("G"):
        return int(value * 1024 ** 3)
    if "MIB" in upper or upper.endswith("M"):
        return int(value * 1024 ** 2)
    if "KIB" in upper or upper.endswith("K"):
        return int(value * 1024)
    return int(value)


def main():
    os.makedirs(OUT, exist_ok=True)
    rows = attribution_experiment()
    legacy = score(rows, "legacy")
    stats = score(rows, "stats")
    ece, ece_detail = expected_calibration_error(stats["confidences"])
    cal_table, cal_text = calibration_experiment()

    lines = []
    lines.append("# Project 76 - research experiment results\n")
    lines.append("Generated by `experiments/run_experiment.py` against the built binary; "
                 "every number comes from real runs.\n")
    lines.append("## 1. Attribution: legacy heuristic vs statistical rule\n")
    lines.append("| workload | true cause | legacy verdict | stats verdict | stats confidence |")
    lines.append("|---|---|---|---|---|")
    for row in rows:
        conf = "" if row["stats_confidence"] is None else "%.3f" % row["stats_confidence"]
        lines.append("| %s | %s | %s | %s | %s |" % (row["case"], row["truth"], row["legacy"],
                                                     row["stats"], conf))
    lines.append("")
    lines.append("| rule | correct | wrong | abstained | accuracy | false blames |")
    lines.append("|---|---|---|---|---|---|")
    for name, result in (("legacy 90% heuristic", legacy), ("statistical (--attribute stats)", stats)):
        lines.append("| %s | %d | %d | %d | %.3f | %d |" % (
            name, result["correct"], result["wrong"], result["abstain"], result["accuracy"],
            result["false_blames"]))
    lines.append("")
    lines.append("Expected calibration error of the reported confidence: %.3f" % ece)
    lines.append("")
    lines.append("| confidence bin | runs | mean stated | empirical hit rate |")
    lines.append("|---|---|---|---|")
    for low, high, count, mean_conf, hit in ece_detail:
        lines.append("| %.2f-%.2f | %d | %.3f | %.3f |" % (low, high, count, mean_conf, hit))
    lines.append("")
    lines.append("## 2. Calibration of the suggested memory limit\n")
    lines.append("Target exceedance rate on held-out runs: %.2f (quantile %.2f)\n" % (
        1 - 0.95, 0.95))
    lines.append("| rule | suggested limit | held-out runs over | exceedance rate | calibration error |")
    lines.append("|---|---|---|---|---|")
    for row in cal_table:
        lines.append("| %s | %.2f MiB | %s | %s | %s |" % (
            row["rule"], row["limit_mib"] or 0, row["holdout_runs_over"],
            "n/a" if row["exceedance_rate"] is None else "%.3f" % row["exceedance_rate"],
            "n/a" if row["calibration_error"] is None else "%.3f" % row["calibration_error"]))
    lines.append("")
    lines.append("## 3. Raw calibration output\n")
    lines.append("```")
    lines.extend(cal_text.rstrip().splitlines())
    lines.append("```")

    report = "\n".join(lines) + "\n"
    with open(os.path.join(OUT, "results.md"), "w") as handle:
        handle.write(report)
    with open(os.path.join(OUT, "results.csv"), "w") as handle:
        handle.write("case,truth,legacy,stats,stats_confidence\n")
        for row in rows:
            handle.write("%s,%s,%s,%s,%s\n" % (row["case"], row["truth"], row["legacy"],
                                               row["stats"], row["stats_confidence"]))
    print(report)
    print("legacy accuracy %.3f, stats accuracy %.3f, stats false blames %d, legacy false blames %d"
          % (legacy["accuracy"], stats["accuracy"], stats["false_blames"], legacy["false_blames"]))


if __name__ == "__main__":
    sys.exit(main())
