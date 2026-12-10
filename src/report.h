/* report.h - verdict classification and report rendering. */
#ifndef RLRUN_REPORT_H
#define RLRUN_REPORT_H

#include <stdio.h>

#include "limit.h"
#include "monitor.h"

/* Exit codes double as verdict identifiers, so a script or the GUI can tell
 * what happened without parsing text. */
enum {
    RLRUN_OK = 0,          /* command finished inside its limits */
    RLRUN_EXIT_NONZERO = 1,/* command failed on its own, no limit reached */
    RLRUN_USAGE = 2,       /* bad arguments, nothing was run */
    RLRUN_EXEC_FAILED = 3, /* command could not be started */
    RLRUN_CPU_LIMIT = 4,   /* CPU time limit reached */
    RLRUN_MEM_LIMIT = 5,   /* address space limit reached */
    RLRUN_NOFILE_LIMIT = 6,/* open-file limit reached */
    RLRUN_TIMEOUT = 7,     /* wall-clock limit reached, runner stopped it */
    RLRUN_SIGNALED = 8,    /* killed by an unrelated signal */
    RLRUN_FSIZE_LIMIT = 9, /* file-size limit reached */
    RLRUN_AMBIGUOUS = 10   /* --attribute stats: evidence too weak to name a limit */
};

typedef struct {
    int code;
    const char *name;      /* stable machine name, e.g. "cpu-limit" */
    const char *headline;  /* short human phrase, e.g. "CPU LIMIT EXCEEDED" */
    char reason[320];      /* one sentence explaining the evidence */
    double confidence;     /* attribution confidence, 0..1, when has_confidence */
    int has_confidence;    /* set by the statistical rule only */
} verdict_t;

void report_classify(const limits_t *limits, const run_opts_t *opts, const run_result_t *result,
                     verdict_t *verdict);

void report_text(FILE *out, const char *label, char *const argv[], const limits_t *limits,
                 const run_opts_t *opts, const run_result_t *result, const verdict_t *verdict,
                 int show_capture);

void report_json(FILE *out, const char *label, char *const argv[], const limits_t *limits,
                 const run_opts_t *opts, const run_result_t *result, const verdict_t *verdict);

#endif /* RLRUN_REPORT_H */
