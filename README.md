# Resource Limit Runner

A small Linux tool that runs a command under resource limits and tells you which limit it hit.
It applies RLIMIT_CPU, RLIMIT_AS, RLIMIT_NOFILE and RLIMIT_FSIZE with `setrlimit` in the child
process just before `exec`, watches the run through `wait4` and `/proc`, and prints a verdict:
cpu limit, memory limit, open-file limit, file-size limit, wall-clock timeout, killed by a
signal, or a normal exit. A small web panel starts the same binary, so the panel and the
terminal always report the same thing.

## Build

```sh
make
```

## Run

```sh
./bin/rlrun --cpu 1 -- ./bin/cpu_burn
```

## GUI

```sh
./gui/run-gui.sh
```

Then open http://127.0.0.1:8080

## Options

- `--cpu SECONDS` - CPU time limit.
- `--mem SIZE` - address space limit, for example 64M.
- `--nofile N` - how many files the command may keep open.
- `--fsize SIZE` - largest file the command may write.
- `--wall SECONDS` - wall-clock timeout, enforced by the runner.
- `--capture` - keep the command's output and show it in the report.
- `--stdout FILE`, `--stderr FILE` - send the command's output to files instead.
- `--format json` - print the report as JSON.
- `--json FILE` - also write the JSON report to a file.
- `--log FILE` - append one JSON line per run, which is the history calibration reads.
- `--conf FILE` - read the options from a file; the command line wins over the file.
- `--label TEXT` - name the run in the report.
- `--shell 'CMD'` - run a shell string instead of a command plus arguments.
- `--quiet` - print nothing, only the exit code.
- `--version`, `--help` - version, and the full list of flags.

Exit codes: 0 ok, 1 command failed, 2 bad arguments, 3 could not start, 4 cpu limit,
5 memory limit, 6 open-file limit, 7 wall timeout, 8 killed by a signal, 9 file-size limit,
10 attribution uncertain.

## Bonus

`--calibrate-history FILE` picks the limits from earlier runs of the same command (95th
percentile plus a margin) instead of a number you type, and prints the risk of that rule.
`--attribute stats` replaces the fixed 90% memory threshold with a z-test that reports a
confidence, and answers "ambiguous" with exit code 10 instead of guessing.
Both are off by default, so the tool behaves as described above unless you ask for them.
