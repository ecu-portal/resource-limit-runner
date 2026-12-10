/* report.c - verdict classification and report rendering (text and JSON).
 *
 * Attribution is the interesting part of the project: the kernel tells the
 * parent how the child died, but not why. The runner combines three sources:
 *   1. the terminating signal (SIGXCPU and SIGXFSZ name their limit directly),
 *   2. the CPU time reported by wait4/getrusage against the configured limit,
 *   3. the peaks sampled from /proc while the child was alive
 *      (VmPeak for address space, the descriptor count for open files).
 */
#define _GNU_SOURCE
#include "report.h"

#include <signal.h>
#include <string.h>
#include <sys/resource.h>

#include "util.h"

/* A peak at or above this share of the configured limit is treated as evidence
 * that the program reached the limit. Address-space accounting is not exact
 * (the loader, the stack guard and thread stacks all count), so a strict
 * equality test would miss real violations. */
#define MEMORY_NEAR_LIMIT_RATIO 0.90

static void limits_summary(const limits_t *limits, char *buf, size_t len)
{
    buf[0] = '\0';
    char part[64];
    if (limits->has_cpu) {
        snprintf(part, sizeof part, "cpu %llu s", limits->cpu);
        strncat(buf, part, len - strlen(buf) - 1);
    }
    if (limits->has_mem) {
        util_format_bytes(limits->mem, part, sizeof part);
        snprintf(part + strlen(part), sizeof part - strlen(part), " memory");
        if (buf[0] != '\0') {
            strncat(buf, ", ", len - strlen(buf) - 1);
        }
        strncat(buf, part, len - strlen(buf) - 1);
    }
    if (limits->has_nofile) {
        snprintf(part, sizeof part, "open files %llu", limits->nofile);
        if (buf[0] != '\0') {
            strncat(buf, ", ", len - strlen(buf) - 1);
        }
        strncat(buf, part, len - strlen(buf) - 1);
    }
    if (limits->has_fsize) {
        util_format_bytes(limits->fsize, part, sizeof part);
        snprintf(part + strlen(part), sizeof part - strlen(part), " max file size");
        if (buf[0] != '\0') {
            strncat(buf, ", ", len - strlen(buf) - 1);
        }
        strncat(buf, part, len - strlen(buf) - 1);
    }
}

static void set_verdict(verdict_t *verdict, int code, const char *name, const char *headline,
                        const char *reason)
{
    verdict->code = code;
    verdict->name = name;
    verdict->headline = headline;
    snprintf(verdict->reason, sizeof verdict->reason, "%s", reason);
}

void report_classify(const limits_t *limits, const run_opts_t *opts, const run_result_t *result,
                     verdict_t *verdict)
{
    memset(verdict, 0, sizeof *verdict);
    char reason[sizeof verdict->reason];

    if (!result->started) {
        snprintf(reason, sizeof reason, "%s", result->exec_error);
        set_verdict(verdict, RLRUN_EXEC_FAILED, "exec-failed", "COMMAND COULD NOT START", reason);
        return;
    }

    double cpu_total = result->cpu_user_seconds + result->cpu_sys_seconds;
    int cpu_reached = limits->has_cpu && cpu_total + 0.001 >= (double)limits->cpu;

    if (result->timed_out) {
        snprintf(reason, sizeof reason,
                 "the command was still running after the %.3f s wall-clock limit, so the runner "
                 "sent %s%s",
                 opts->wall_seconds, result->killed_after_grace ? "SIGKILL" : "SIGTERM",
                 result->killed_after_grace ? " after the grace period" : "");
        set_verdict(verdict, RLRUN_TIMEOUT, "wall-timeout", "WALL-CLOCK TIMEOUT", reason);
        return;
    }

    if (result->signaled && result->term_signal == SIGXCPU) {
        snprintf(reason, sizeof reason,
                 "the kernel raised SIGXCPU because the command used its full %llu s CPU limit "
                 "(measured %.3f s)",
                 limits->cpu, cpu_total);
        set_verdict(verdict, RLRUN_CPU_LIMIT, "cpu-limit", "CPU LIMIT EXCEEDED", reason);
        return;
    }

    if (result->signaled && result->term_signal == SIGXFSZ) {
        char size[32];
        util_format_bytes(limits->fsize, size, sizeof size);
        snprintf(reason, sizeof reason,
                 "the kernel raised SIGXFSZ because the command tried to grow a file past its "
                 "%s limit",
                 size);
        set_verdict(verdict, RLRUN_FSIZE_LIMIT, "fsize-limit", "FILE-SIZE LIMIT EXCEEDED", reason);
        return;
    }

    if (result->signaled && result->term_signal == SIGKILL && cpu_reached) {
        snprintf(reason, sizeof reason,
                 "the command was killed with SIGKILL after using %.3f s of CPU, past its %llu s "
                 "hard limit",
                 cpu_total, limits->cpu);
        set_verdict(verdict, RLRUN_CPU_LIMIT, "cpu-limit", "CPU LIMIT EXCEEDED", reason);
        return;
    }

    if (limits->has_mem) {
        double peak_bytes = (double)result->peak_vm_kb * 1024.0;
        double rss_bytes = (double)result->peak_rss_kb * 1024.0;
        /* The sampled virtual peak can land a millisecond before the last
         * allocation, so the exact resident high-water mark from getrusage is
         * used as a second witness: whichever is larger is compared to the
         * address-space limit. */
        double evidence = peak_bytes > rss_bytes ? peak_bytes : rss_bytes;
        int peak_near = evidence >= (double)limits->mem * MEMORY_NEAR_LIMIT_RATIO;
        int failed = result->signaled || (result->exited && result->exit_code != 0);
        if (peak_near && failed) {
            char size[32];
            char peak[32];
            char rss[32];
            util_format_bytes(limits->mem, size, sizeof size);
            util_format_bytes((uint64_t)evidence, peak, sizeof peak);
            util_format_bytes((uint64_t)rss_bytes, rss, sizeof rss);
            snprintf(reason, sizeof reason,
                     "the command %s after its memory reached %.0f%% of the %s address-space "
                     "limit (peak %s virtual, %s resident), which is how a failed allocation "
                     "under RLIMIT_AS shows up",
                     result->signaled ? "was killed" : "exited with an error",
                     100.0 * evidence / (double)limits->mem, size, peak, rss);
            set_verdict(verdict, RLRUN_MEM_LIMIT, "memory-limit", "MEMORY LIMIT EXCEEDED", reason);
            return;
        }
    }

    if (limits->has_nofile) {
        int failed = result->signaled || (result->exited && result->exit_code != 0);
        if (failed && result->peak_open_fds > 0 &&
            result->peak_open_fds >= (int)limits->nofile) {
            snprintf(reason, sizeof reason,
                     "the command %s while holding all %d descriptors its limit allows, so the "
                     "next open() would have failed with EMFILE",
                     result->signaled ? "was killed" : "exited with an error",
                     result->peak_open_fds);
            set_verdict(verdict, RLRUN_NOFILE_LIMIT, "nofile-limit", "OPEN-FILE LIMIT EXCEEDED",
                        reason);
            return;
        }
    }

    if (result->signaled) {
        snprintf(reason, sizeof reason, "the command was killed by %s (%d) with no limit reached",
                 util_signal_name(result->term_signal), result->term_signal);
        set_verdict(verdict, RLRUN_SIGNALED, "signaled", "KILLED BY SIGNAL", reason);
        return;
    }

    if (result->exited && result->exit_code != 0) {
        if (limits->has_mem) {
            double evidence = (double)result->peak_vm_kb * 1024.0;
            double rss = (double)result->peak_rss_kb * 1024.0;
            if (rss > evidence) {
                evidence = rss;
            }
            if (evidence >= (double)limits->mem * 0.60) {
                char size[32];
                util_format_bytes(limits->mem, size, sizeof size);
                snprintf(reason, sizeof reason,
                         "the command exited with status %d after using %.0f%% of its %s "
                         "address-space limit; that is below the level the runner treats as "
                         "evidence of a limit violation, so the limit may or may not be the cause",
                         result->exit_code, 100.0 * evidence / (double)limits->mem, size);
                set_verdict(verdict, RLRUN_EXIT_NONZERO, "nonzero-exit", "COMMAND FAILED", reason);
                return;
            }
        }
        snprintf(reason, sizeof reason,
                 "the command exited with status %d without reaching any configured limit",
                 result->exit_code);
        set_verdict(verdict, RLRUN_EXIT_NONZERO, "nonzero-exit", "COMMAND FAILED", reason);
        return;
    }

    snprintf(reason, sizeof reason,
             "the command finished with status 0 inside every configured limit (peak CPU %.3f s)",
             cpu_total);
    set_verdict(verdict, RLRUN_OK, "ok", "WITHIN LIMITS", reason);
}

static void json_escape(FILE *out, const char *text, size_t len)
{
    fputc('"', out);
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)text[i];
        switch (c) {
        case '"':  fputs("\\\"", out); break;
        case '\\': fputs("\\\\", out); break;
        case '\n': fputs("\\n", out); break;
        case '\r': fputs("\\r", out); break;
        case '\t': fputs("\\t", out); break;
        default:
            if (c < 0x20) {
                fprintf(out, "\\u%04x", c);
            } else {
                fputc((int)c, out);
            }
        }
    }
    fputc('"', out);
}

static void json_size(FILE *out, int has, unsigned long long value)
{
    if (has) {
        fprintf(out, "%llu", value);
    } else {
        fputs("null", out);
    }
}

void report_json(FILE *out, const char *label, char *const argv[], const limits_t *limits,
                 const run_opts_t *opts, const run_result_t *result, const verdict_t *verdict)
{
    fputs("{\"tool\":\"rlrun\",\"version\":\"1.0.0\",\"label\":", out);
    json_escape(out, label != NULL ? label : "", label != NULL ? strlen(label) : 0);
    fputs(",\"command\":[", out);
    for (int i = 0; argv[i] != NULL; i++) {
        if (i > 0) {
            fputc(',', out);
        }
        json_escape(out, argv[i], strlen(argv[i]));
    }
    fputs("],\"limits\":{\"cpu_seconds\":", out);
    json_size(out, limits->has_cpu, limits->cpu);
    fputs(",\"memory_bytes\":", out);
    json_size(out, limits->has_mem, (unsigned long long)limits->mem);
    fputs(",\"open_files\":", out);
    json_size(out, limits->has_nofile, limits->nofile);
    fputs(",\"file_size_bytes\":", out);
    json_size(out, limits->has_fsize, (unsigned long long)limits->fsize);
    fprintf(out, "},\"wall_limit_seconds\":%.3f", opts->wall_seconds);
    fprintf(out, ",\"result\":{\"verdict\":\"%s\",\"headline\":\"%s\",\"exit_code\":%d,\"reason\":",
            verdict->name, verdict->headline, verdict->code);
    json_escape(out, verdict->reason, strlen(verdict->reason));
    if (verdict->has_confidence) {
        fprintf(out, ",\"confidence\":%.3f", verdict->confidence);
    }
    fprintf(out, ",\"child_exit_status\":%d,\"terminated_by_signal\":",
            result->exited ? result->exit_code : -1);
    if (result->signaled) {
        const char *name = util_signal_name(result->term_signal);
        json_escape(out, name, strlen(name));
    } else {
        fputs("null", out);
    }
    fprintf(out,
            ",\"signal_number\":%d,\"wall_seconds\":%.3f,\"cpu_user_seconds\":%.3f,"
            "\"cpu_system_seconds\":%.3f,\"peak_rss_bytes\":%lld,\"peak_vm_bytes\":%lld,"
            "\"peak_open_fds\":%d,\"timed_out\":%s,\"exec_failed\":%s",
            result->signaled ? result->term_signal : 0, result->wall_seconds,
            result->cpu_user_seconds, result->cpu_sys_seconds, result->peak_rss_kb * 1024,
            result->peak_vm_kb * 1024, result->peak_open_fds,
            result->timed_out ? "true" : "false", result->started ? "false" : "true");
    fputs(",\"stdout\":", out);
    json_escape(out, result->out != NULL ? result->out : "", result->out_len);
    fputs(",\"stderr\":", out);
    json_escape(out, result->err != NULL ? result->err : "", result->err_len);
    fprintf(out, ",\"stdout_truncated\":%s,\"stderr_truncated\":%s}}\n",
            result->out_truncated ? "true" : "false",
            result->err_truncated ? "true" : "false");
}

void report_text(FILE *out, const char *label, char *const argv[], const limits_t *limits,
                 const run_opts_t *opts, const run_result_t *result, const verdict_t *verdict,
                 int show_capture)
{
    char limits_buf[256];
    limits_summary(limits, limits_buf, sizeof limits_buf);

    fputs("Resource Limit Runner - run report\n", out);
    fputs("============================================================\n", out);
    if (label != NULL && label[0] != '\0') {
        fprintf(out, "label      : %s\n", label);
    }
    fputs("command    :", out);
    for (int i = 0; argv[i] != NULL; i++) {
        fprintf(out, " %s", argv[i]);
    }
    fputc('\n', out);
    fprintf(out, "limits     : %s\n", limits_buf);
    if (opts->wall_seconds > 0.0) {
        fprintf(out, "wall guard : %.3f s\n", opts->wall_seconds);
    }
    fputs("------------------------------------------------------------\n", out);
    fprintf(out, "verdict    : %s (exit %d)\n", verdict->headline, verdict->code);
    fprintf(out, "reason     : %s\n", verdict->reason);
    if (result->started) {
        if (result->signaled) {
            fprintf(out, "status     : killed by %s (%d)\n", util_signal_name(result->term_signal),
                    result->term_signal);
        } else {
            fprintf(out, "status     : exited with status %d\n", result->exit_code);
        }
        fprintf(out, "wall time  : %.3f s\n", result->wall_seconds);
        fprintf(out, "cpu time   : %.3f s (user %.3f s, system %.3f s)\n",
                result->cpu_user_seconds + result->cpu_sys_seconds, result->cpu_user_seconds,
                result->cpu_sys_seconds);
        char rss[32];
        char vm[32];
        util_format_bytes((uint64_t)result->peak_rss_kb * 1024, rss, sizeof rss);
        if (result->peak_vm_kb > 0) {
            util_format_bytes((uint64_t)result->peak_vm_kb * 1024, vm, sizeof vm);
            fprintf(out, "peak memory: resident %s, virtual %s\n", rss, vm);
        } else {
            /* A run shorter than one sampling interval leaves no virtual peak. */
            fprintf(out, "peak memory: resident %s\n", rss);
        }
        if (limits->has_nofile) {
            fprintf(out, "peak files : %d descriptors\n", result->peak_open_fds);
        }
    }
    fputs("------------------------------------------------------------\n", out);

    if (show_capture) {
        fprintf(out, "child stdout (%zu bytes%s):\n", result->out_len,
                result->out_truncated ? ", truncated" : "");
        if (result->out_len > 0) {
            fwrite(result->out, 1, result->out_len, out);
            if (result->out[result->out_len - 1] != '\n') {
                fputc('\n', out);
            }
        } else {
            fputs("(empty)\n", out);
        }
        fprintf(out, "child stderr (%zu bytes%s):\n", result->err_len,
                result->err_truncated ? ", truncated" : "");
        if (result->err_len > 0) {
            fwrite(result->err, 1, result->err_len, out);
            if (result->err[result->err_len - 1] != '\n') {
                fputc('\n', out);
            }
        } else {
            fputs("(empty)\n", out);
        }
    }
}
