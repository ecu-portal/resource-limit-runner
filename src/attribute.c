/* attribute.c - statistical attribution of a run to one resource limit.
 *
 * Two kinds of evidence are kept apart on purpose:
 *   - categorical evidence, where the kernel names the cause (SIGXCPU, SIGXFSZ)
 *     or the runner stopped the child itself (wall-clock timeout). Confidence 1.
 *   - statistical evidence, used for memory, where the peak is sampled and the
 *     boundary between "reached the limit" and "failed for another reason" is
 *     not a clean line. There the rule computes
 *         z = (ratio - 0.90) / 0.02
 *     and turns z into a confidence through the normal CDF: attribute above
 *     z = 2.326 (99%), stay ambiguous between 0 and 2.326, and stop blaming
 *     memory below 0.
 */
#define _GNU_SOURCE
#include "attribute.h"

#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

static double normal_cdf(double z)
{
    return 0.5 * (1.0 + erf(z / sqrt(2.0)));
}

static double round3(double value)
{
    return floor(value * 1000.0 + 0.5) / 1000.0;
}

const char *attribute_name(attrib_choice_t choice)
{
    switch (choice) {
    case ATTRIB_OK: return "ok";
    case ATTRIB_EXEC_FAILED: return "exec-failed";
    case ATTRIB_TIMEOUT: return "wall-timeout";
    case ATTRIB_CPU: return "cpu-limit";
    case ATTRIB_MEMORY: return "memory-limit";
    case ATTRIB_NOFILE: return "nofile-limit";
    case ATTRIB_FSIZE: return "fsize-limit";
    case ATTRIB_SIGNALED: return "signaled";
    case ATTRIB_NONZERO: return "nonzero-exit";
    case ATTRIB_AMBIGUOUS: return "ambiguous";
    }
    return "unknown";
}

const char *attribute_headline(attrib_choice_t choice)
{
    switch (choice) {
    case ATTRIB_OK: return "WITHIN LIMITS";
    case ATTRIB_EXEC_FAILED: return "COMMAND COULD NOT START";
    case ATTRIB_TIMEOUT: return "WALL-CLOCK TIMEOUT";
    case ATTRIB_CPU: return "CPU LIMIT EXCEEDED";
    case ATTRIB_MEMORY: return "MEMORY LIMIT EXCEEDED";
    case ATTRIB_NOFILE: return "OPEN-FILE LIMIT EXCEEDED";
    case ATTRIB_FSIZE: return "FILE-SIZE LIMIT EXCEEDED";
    case ATTRIB_SIGNALED: return "KILLED BY SIGNAL";
    case ATTRIB_NONZERO: return "COMMAND FAILED";
    case ATTRIB_AMBIGUOUS: return "ATTRIBUTION UNCERTAIN";
    }
    return "UNKNOWN";
}

void attribute_decide(const limits_t *limits, const run_opts_t *opts, const run_result_t *res,
                      attribution_t *out)
{
    (void)opts;
    memset(out, 0, sizeof *out);
    out->confidence = 1.0;

    if (!res->started) {
        out->choice = ATTRIB_EXEC_FAILED;
        snprintf(out->basis, sizeof out->basis, "the command never started");
        snprintf(out->detail, sizeof out->detail, "%s", res->exec_error);
        return;
    }

    if (res->timed_out) {
        out->choice = ATTRIB_TIMEOUT;
        snprintf(out->basis, sizeof out->basis,
                 "the runner stopped the command at the wall-clock limit");
        snprintf(out->detail, sizeof out->detail, "%.3f s wall clock, limit %.3f s",
                 res->wall_seconds, opts->wall_seconds);
        return;
    }

    if (res->signaled && res->term_signal == SIGXCPU) {
        out->choice = ATTRIB_CPU;
        snprintf(out->basis, sizeof out->basis, "SIGXCPU names the CPU limit");
        snprintf(out->detail, sizeof out->detail, "%.3f s of CPU used, limit %llu s",
                 res->cpu_user_seconds + res->cpu_sys_seconds, limits->cpu);
        return;
    }

    if (res->signaled && res->term_signal == SIGXFSZ) {
        out->choice = ATTRIB_FSIZE;
        snprintf(out->basis, sizeof out->basis, "SIGXFSZ names the file-size limit");
        snprintf(out->detail, sizeof out->detail, "limit %llu bytes", (unsigned long long)limits->fsize);
        return;
    }

    double cpu_total = res->cpu_user_seconds + res->cpu_sys_seconds;
    int cpu_reached = limits->has_cpu && cpu_total + 0.001 >= (double)limits->cpu;
    int failed = res->signaled || (res->exited && res->exit_code != 0);

    if (res->signaled && res->term_signal == SIGKILL && cpu_reached) {
        out->choice = ATTRIB_CPU;
        out->confidence = 0.99;
        snprintf(out->basis, sizeof out->basis,
                 "the kernel sent SIGKILL after the CPU hard limit");
        snprintf(out->detail, sizeof out->detail, "%.3f s of CPU used, limit %llu s", cpu_total,
                 limits->cpu);
        return;
    }

    if (cpu_reached) {
        out->choice = ATTRIB_CPU;
        out->confidence = 0.95;
        snprintf(out->basis, sizeof out->basis, "CPU accounting reached the configured limit");
        snprintf(out->detail, sizeof out->detail, "%.3f s of CPU used, limit %llu s", cpu_total,
                 limits->cpu);
        return;
    }

    if (limits->has_nofile && failed && res->peak_open_fds > 0 &&
        res->peak_open_fds >= (int)limits->nofile) {
        out->choice = ATTRIB_NOFILE;
        out->confidence = 0.99;
        snprintf(out->basis, sizeof out->basis,
                 "the descriptor count reached the limit before the failure");
        snprintf(out->detail, sizeof out->detail, "%d descriptors held, limit %llu",
                 res->peak_open_fds, limits->nofile);
        return;
    }

    if (limits->has_mem && failed) {
        double peak = (double)res->peak_vm_kb * 1024.0;
        double rss = (double)res->peak_rss_kb * 1024.0;
        double evidence = peak > rss ? peak : rss;
        double ratio = (double)limits->mem > 0.0 ? evidence / (double)limits->mem : 0.0;
        double z = (ratio - ATTRIB_MEM_BOUNDARY) / ATTRIB_MEM_NOISE;
        out->ratio = ratio;
        out->z = z;
        if (z >= ATTRIB_Z_ACCEPT) {
            out->choice = ATTRIB_MEMORY;
            out->confidence = round3(normal_cdf(z) > 0.999 ? 0.999 : normal_cdf(z));
            snprintf(out->basis, sizeof out->basis,
                     "peak %.1f%% of the limit, %.1f sigma above the 90%% boundary",
                     ratio * 100.0, z);
            snprintf(out->detail, sizeof out->detail,
                     "evidence %llu bytes of a %llu byte limit (z = %.2f)",
                     (unsigned long long)evidence, (unsigned long long)limits->mem, z);
            return;
        }
        if (z >= ATTRIB_Z_BAND) {
            out->choice = ATTRIB_AMBIGUOUS;
            out->confidence = round3(normal_cdf(z));
            snprintf(out->basis, sizeof out->basis,
                     "peak %.1f%% of the limit is inside the noise band around 90%%",
                     ratio * 100.0);
            snprintf(out->detail, sizeof out->detail,
                     "memory is the leading candidate (z = %.2f) but the rule needs z >= %.2f "
                     "before it will name a limit, and a failure for another reason would look "
                     "the same",
                     z, ATTRIB_Z_ACCEPT);
            return;
        }
    }

    if (res->signaled) {
        out->choice = ATTRIB_SIGNALED;
        snprintf(out->basis, sizeof out->basis, "an unrelated signal ended the command");
        snprintf(out->detail, sizeof out->detail, "signal %d", res->term_signal);
        return;
    }

    if (failed) {
        out->choice = ATTRIB_NONZERO;
        snprintf(out->basis, sizeof out->basis, "the command failed with no limit implicated");
        snprintf(out->detail, sizeof out->detail, "exit status %d", res->exit_code);
        return;
    }

    out->choice = ATTRIB_OK;
    snprintf(out->basis, sizeof out->basis, "the command finished inside every limit");
    snprintf(out->detail, sizeof out->detail, "%.3f s of CPU used", cpu_total);
}
