/* attribute.h - statistical violation attribution with a reported confidence.
 *
 * The legacy rule in report.c asks one question: "was the peak at least 90% of
 * the limit?" This module replaces that single threshold with a decision rule
 * that separates three answers: attribute (confident), ambiguous (the evidence
 * sits inside the measurement noise of the boundary, so it says so instead of
 * guessing), and not this limit.
 */
#ifndef RLRUN_ATTRIBUTE_H
#define RLRUN_ATTRIBUTE_H

#include <stddef.h>

#include "limit.h"
#include "monitor.h"

/* Decision boundaries and measurement noise, expressed as a fraction of the
 * configured limit. They are named constants so the research note can point at
 * the exact numbers the experiment used. */
#define ATTRIB_MEM_BOUNDARY 0.90 /* legacy threshold, kept as the null boundary */
#define ATTRIB_MEM_NOISE 0.02    /* sampling noise around the boundary */
#define ATTRIB_Z_ACCEPT 2.326    /* one-sided 99%: attribute */
#define ATTRIB_Z_BAND 0.0        /* one-sided 50%: below this the limit is not implicated */

typedef enum {
    ATTRIB_OK = 0,
    ATTRIB_EXEC_FAILED,
    ATTRIB_TIMEOUT,
    ATTRIB_CPU,
    ATTRIB_MEMORY,
    ATTRIB_NOFILE,
    ATTRIB_FSIZE,
    ATTRIB_SIGNALED,
    ATTRIB_NONZERO,
    ATTRIB_AMBIGUOUS
} attrib_choice_t;

typedef struct {
    attrib_choice_t choice;
    double confidence;      /* 0..1, rounded to three decimals */
    double z;               /* test statistic for the memory decision */
    double ratio;           /* evidence / limit for the resource tested */
    char basis[96];         /* why the rule landed here */
    char detail[288];       /* numbers behind the decision */
} attribution_t;

/* Applies the statistical rule to one observed run. */
void attribute_decide(const limits_t *limits, const run_opts_t *opts, const run_result_t *res,
                      attribution_t *out);

/* Stable machine name for a choice, e.g. "memory-limit" or "ambiguous". */
const char *attribute_name(attrib_choice_t choice);

/* Short human headline, e.g. "MEMORY LIMIT EXCEEDED". */
const char *attribute_headline(attrib_choice_t choice);

#endif /* RLRUN_ATTRIBUTE_H */
