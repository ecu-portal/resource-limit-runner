/* unit_tests.c - assertions for the two research additions.
 *
 * These call the calibration and attribution functions directly, with inputs
 * whose expected answer is known by construction, so a change in the decision
 * rule fails here before it can change a reported verdict.
 */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/attribute.h"
#include "../src/calibrate.h"
#include "../src/limit.h"
#include "../src/monitor.h"

static int failures;

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) {
        failures++;
    }
}

static void write_history(const char *path, int runs, int label_offset)
{
    FILE *file = fopen(path, "w");
    if (file == NULL) {
        printf("FAIL cannot write %s\n", path);
        failures++;
        return;
    }
    for (int i = 0; i < runs; i++) {
        double cpu = 0.50 + 0.02 * (double)(i % 20);
        long long mem = (long long)(10 + i % 15) * 1024 * 1024 + label_offset;
        fprintf(file,
                "{\"tool\":\"rlrun\",\"command\":[\"./bin/cpu_burn\"],\"result\":{"
                "\"cpu_user_seconds\":%.3f,\"cpu_system_seconds\":0.000,"
                "\"peak_rss_bytes\":%lld,\"peak_vm_bytes\":%lld}}\n",
                cpu, mem, mem);
    }
    fclose(file);
}

static run_result_t make_result(void)
{
    run_result_t res;
    memset(&res, 0, sizeof res);
    res.started = 1;
    res.exited = 1;
    res.exit_code = 0;
    return res;
}

int main(void)
{
    char err[256];
    char path[] = "/tmp/rlrun_unit_XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) {
        printf("FAIL cannot create a temporary file\n");
        return 1;
    }
    close(fd);

    /* ---- calibration ---- */
    write_history(path, 24, 0);
    calibrate_t cal;
    int rc = calibrate_from_history(path, "./bin/cpu_burn", 0.95, 1.25, 1.15, &cal, err,
                                    sizeof err);
    check(rc == 0, "calibration reads a matching history");
    check(cal.samples == 24, "calibration counts every matching run");
    check(cal.have_cpu && cal.cpu_seconds >= 1, "calibration suggests a CPU limit of at least 1 s");
    check(cal.cpu_quantile_value >= 0.50 && cal.cpu_quantile_value <= 0.95,
          "calibration quantile sits inside the observed CPU range");
    check(cal.cpu_risk > 0.0 && cal.cpu_risk < 0.35, "calibration reports a finite risk bound");
    check(cal.have_mem && cal.mem_bytes % (1024 * 1024) == 0,
          "calibration rounds the memory limit up to whole MiB");
    check(cal.mem_bytes >= (uint64_t)cal.mem_quantile_value,
          "calibration memory limit is above the observed quantile");

    /* A different command in the same log must not be calibrated against. */
    rc = calibrate_from_history(path, "./bin/other", 0.95, 1.25, 1.15, &cal, err, sizeof err);
    check(rc != 0, "calibration refuses a command with no history");

    write_history(path, 2, 0);
    rc = calibrate_from_history(path, "./bin/cpu_burn", 0.95, 1.25, 1.15, &cal, err, sizeof err);
    check(rc != 0, "calibration refuses fewer than three runs");

    unlink(path);

    /* ---- attribution ---- */
    limits_t limits;
    memset(&limits, 0, sizeof limits);
    limits.has_mem = 1;
    limits.mem = 64ull * 1024 * 1024;
    limits.has_cpu = 1;
    limits.cpu = 1;
    run_opts_t opts;
    memset(&opts, 0, sizeof opts);
    opts.wall_seconds = 2.0;

    attribution_t attrib;

    run_result_t res = make_result();
    res.signaled = 1;
    res.exited = 0;
    res.term_signal = SIGXCPU;
    res.cpu_user_seconds = 1.02;
    attribute_decide(&limits, &opts, &res, &attrib);
    check(attrib.choice == ATTRIB_CPU && attrib.confidence > 0.99,
          "SIGXCPU is attributed to the CPU limit with full confidence");

    res = make_result();
    res.timed_out = 1;
    res.wall_seconds = 2.5;
    attribute_decide(&limits, &opts, &res, &attrib);
    check(attrib.choice == ATTRIB_TIMEOUT && attrib.confidence > 0.99,
          "a wall-clock timeout is attributed to the runner");

    /* 99% of the limit and a failed run: strong evidence for memory. */
    res = make_result();
    res.exit_code = 1;
    res.peak_vm_kb = (64ll * 1024) * 99 / 100;
    res.peak_rss_kb = res.peak_vm_kb;
    attribute_decide(&limits, &opts, &res, &attrib);
    check(attrib.choice == ATTRIB_MEMORY && attrib.confidence >= 0.99,
          "a peak at 99% of the limit is attributed to memory");

    /* 93% and a failed run: inside the noise band, so it must not guess. */
    res = make_result();
    res.exit_code = 1;
    res.peak_vm_kb = (64ll * 1024) * 93 / 100;
    res.peak_rss_kb = res.peak_vm_kb;
    attribute_decide(&limits, &opts, &res, &attrib);
    check(attrib.choice == ATTRIB_AMBIGUOUS,
          "a peak at 93% of the limit is reported as ambiguous");
    check(attrib.confidence > 0.5 && attrib.confidence < 0.99,
          "the ambiguous answer carries an intermediate confidence");

    /* 50% and a failed run: memory is not implicated at all. */
    res = make_result();
    res.exit_code = 4;
    res.peak_vm_kb = (64ll * 1024) / 2;
    res.peak_rss_kb = res.peak_vm_kb;
    attribute_decide(&limits, &opts, &res, &attrib);
    check(attrib.choice == ATTRIB_NONZERO,
          "a low peak leaves the failure unattributed to any limit");

    /* Descriptor limit reached exactly: categorical evidence. */
    limits_t fd_limits;
    memset(&fd_limits, 0, sizeof fd_limits);
    fd_limits.has_nofile = 1;
    fd_limits.nofile = 8;
    res = make_result();
    res.exit_code = 1;
    res.peak_open_fds = 8;
    attribute_decide(&fd_limits, &opts, &res, &attrib);
    check(attrib.choice == ATTRIB_NOFILE && attrib.confidence >= 0.99,
          "hitting the descriptor limit is attributed to open files");

    /* A clean run at 99% of the limit is still a clean run. */
    res = make_result();
    res.exit_code = 0;
    res.peak_vm_kb = (64ll * 1024) * 99 / 100;
    res.peak_rss_kb = res.peak_vm_kb;
    attribute_decide(&limits, &opts, &res, &attrib);
    check(attrib.choice == ATTRIB_OK, "a successful run is never blamed on a limit");

    if (failures != 0) {
        printf("\n%d unit assertion(s) failed\n", failures);
        return 1;
    }
    printf("\nall unit assertions passed\n");
    return 0;
}
