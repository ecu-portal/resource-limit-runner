/* limit.h - the set of resource limits a run is configured with. */
#ifndef RLRUN_LIMIT_H
#define RLRUN_LIMIT_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int has_cpu;                 /* CPU seconds */
    unsigned long long cpu;
    int has_mem;                 /* address space, bytes */
    uint64_t mem;
    int has_nofile;              /* open descriptors */
    unsigned long long nofile;
    int has_fsize;               /* largest file the process may create, bytes */
    uint64_t fsize;
} limits_t;

/* Checks the values against the runner's own hard limits and sane ranges.
 * Called in the parent before forking. Returns 0 on success, -1 with a
 * human readable message in err otherwise. */
int limits_validate(const limits_t *limits, char *err, size_t errlen);

/* Applies the configured limits to the calling process. Called in the child
 * between fork() and exec(). Returns 0 on success, -1 with a message. */
int limits_apply(const limits_t *limits, char *err, size_t errlen);

/* Number of limits configured. */
int limits_count(const limits_t *limits);

#endif /* RLRUN_LIMIT_H */
