/* calibrate.h - suggested limits learned from the history of earlier runs.
 *
 * The rule is deliberately simple enough to state in one sentence: take a high
 * quantile of the peaks this command produced before, multiply it by a safety
 * margin, and report how often that rule would have been wrong on the same
 * history, with a finite-sample upper bound on the future failure rate.
 */
#ifndef RLRUN_CALIBRATE_H
#define RLRUN_CALIBRATE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Confidence level used for the risk bound (one-sided). */
#define CALIB_CONFIDENCE 0.95

typedef struct {
    int samples;                /* matching history records used */
    double quantile;            /* quantile requested, e.g. 0.95 */

    int have_cpu;
    double cpu_quantile_value;  /* raw quantile of observed CPU seconds */
    unsigned long long cpu_seconds; /* suggested limit, whole seconds, >= 1 */
    double cpu_margin;
    int cpu_over;               /* history runs above the suggestion */
    double cpu_risk;            /* upper bound on the future exceedance rate */

    int have_mem;
    double mem_quantile_value;  /* raw quantile of observed peak bytes */
    uint64_t mem_bytes;         /* suggested limit, rounded up to MiB, >= 1 MiB */
    double mem_margin;
    int mem_over;
    double mem_risk;
} calibrate_t;

/* Reads a JSON-lines run log (the file written by --log) and derives limits for
 * the command whose first argv element is command_key. Returns 0 on success,
 * -1 with a message in err otherwise (missing file, no matching runs, fewer
 * than three samples). */
int calibrate_from_history(const char *path, const char *command_key, double quantile,
                           double margin_cpu, double margin_mem, calibrate_t *out, char *err,
                           size_t errlen);

/* Human readable explanation of the suggestion, printed by --calibrate. */
void calibrate_render(const calibrate_t *cal, const char *command_key, FILE *out);

#endif /* RLRUN_CALIBRATE_H */
