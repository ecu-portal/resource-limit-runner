/* monitor.h - running a child process under limits and observing it. */
#ifndef RLRUN_MONITOR_H
#define RLRUN_MONITOR_H

#include <stddef.h>
#include <sys/types.h>

#include "limit.h"

typedef struct {
    int capture;                /* pipe and record the child's output */
    const char *stdout_path;    /* redirect stdout to this file (ignored when capturing) */
    const char *stderr_path;    /* redirect stderr to this file (ignored when capturing) */
    double wall_seconds;        /* 0 = no wall-clock timeout */
    double kill_grace_seconds;  /* delay between SIGTERM and SIGKILL on timeout */
    size_t capture_limit;       /* bytes kept per stream */
} run_opts_t;

typedef struct {
    int started;                /* 1 when exec() succeeded */
    char exec_error[256];       /* message when the child could not start */

    int exited;                 /* 1 when the child exited normally */
    int exit_code;              /* meaningful when exited */
    int signaled;               /* 1 when the child died from a signal */
    int term_signal;            /* signal number when signaled */

    int timed_out;              /* wall-clock limit reached and the child was signalled */
    int killed_after_grace;     /* SIGKILL was needed after SIGTERM */

    double wall_seconds;
    double cpu_user_seconds;
    double cpu_sys_seconds;

    long long peak_vm_kb;
    long long peak_rss_kb;
    int peak_open_fds;

    char *out;
    size_t out_len;
    int out_truncated;
    char *err;
    size_t err_len;
    int err_truncated;
} run_result_t;

/* Forks, applies the limits, execs argv, waits for the child while sampling
 * /proc, and fills res. Returns 0 when the run was observed end to end, -1 on
 * a runner-side failure (fork, pipe) with errno set. */
int runner_execute(char *const argv[], const limits_t *limits, const run_opts_t *opts,
                   run_result_t *res);

/* Frees buffers owned by res. */
void run_result_free(run_result_t *res);

#endif /* RLRUN_MONITOR_H */
