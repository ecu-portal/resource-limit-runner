/* limit.c - validation and application of resource limits. */
#define _GNU_SOURCE
#include "limit.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>

/* The runner refuses CPU limits below one second (RLIMIT_CPU counts whole
 * seconds) and address-space limits below 1 MiB, which no real program can
 * start with. */
#define MIN_CPU_SECONDS 1ULL
#define MAX_CPU_SECONDS 86400ULL
#define MIN_MEM_BYTES (1024ULL * 1024ULL)
#define MIN_NOFILE 3ULL
#define MAX_NOFILE 1048576ULL

static int check_against_hard(int resource, const char *name, unsigned long long requested,
                              char *err, size_t errlen)
{
    struct rlimit current;
    if (getrlimit(resource, &current) != 0) {
        snprintf(err, errlen, "cannot read the current %s limit: %s", name, strerror(errno));
        return -1;
    }
    if (current.rlim_max != RLIM_INFINITY && requested > (unsigned long long)current.rlim_max) {
        snprintf(err, errlen,
                 "requested %s limit (%llu) is above this system's hard limit (%llu); "
                 "lower the value or raise the hard limit first (ulimit -H, or run as root)",
                 name, requested, (unsigned long long)current.rlim_max);
        return -1;
    }
    return 0;
}

int limits_count(const limits_t *limits)
{
    return limits->has_cpu + limits->has_mem + limits->has_nofile + limits->has_fsize;
}

int limits_validate(const limits_t *limits, char *err, size_t errlen)
{
    if (limits_count(limits) == 0) {
        snprintf(err, errlen,
                 "no limits given: set at least one of --cpu, --mem, --nofile or --fsize");
        return -1;
    }
    if (limits->has_cpu) {
        if (limits->cpu < MIN_CPU_SECONDS || limits->cpu > MAX_CPU_SECONDS) {
            snprintf(err, errlen, "CPU limit must be between %llu and %llu seconds",
                     MIN_CPU_SECONDS, MAX_CPU_SECONDS);
            return -1;
        }
        if (check_against_hard(RLIMIT_CPU, "CPU", limits->cpu + 1, err, errlen) != 0) {
            return -1;
        }
    }
    if (limits->has_mem) {
        if (limits->mem < MIN_MEM_BYTES) {
            snprintf(err, errlen, "memory limit must be at least 1 MiB");
            return -1;
        }
        if (check_against_hard(RLIMIT_AS, "address space", limits->mem, err, errlen) != 0) {
            return -1;
        }
    }
    if (limits->has_nofile) {
        if (limits->nofile < MIN_NOFILE || limits->nofile > MAX_NOFILE) {
            snprintf(err, errlen, "open-file limit must be between %llu and %llu",
                     MIN_NOFILE, MAX_NOFILE);
            return -1;
        }
        if (check_against_hard(RLIMIT_NOFILE, "open file", limits->nofile, err, errlen) != 0) {
            return -1;
        }
    }
    if (limits->has_fsize) {
        if (limits->fsize == 0) {
            snprintf(err, errlen, "file-size limit must be greater than zero");
            return -1;
        }
        if (check_against_hard(RLIMIT_FSIZE, "file size", limits->fsize, err, errlen) != 0) {
            return -1;
        }
    }
    return 0;
}

static int set_one(int resource, const char *name, rlim_t soft, rlim_t hard, char *err,
                   size_t errlen)
{
    struct rlimit value;
    value.rlim_cur = soft;
    value.rlim_max = hard;
    if (setrlimit(resource, &value) != 0) {
        snprintf(err, errlen, "setrlimit(%s) failed: %s", name, strerror(errno));
        return -1;
    }
    return 0;
}

int limits_apply(const limits_t *limits, char *err, size_t errlen)
{
    /* CPU: soft limit raises SIGXCPU, one second later the hard limit raises
     * SIGKILL. Two signals give the runner a clear way to tell "hit the limit"
     * from "killed for some other reason". */
    if (limits->has_cpu) {
        if (set_one(RLIMIT_CPU, "RLIMIT_CPU", (rlim_t)limits->cpu,
                    (rlim_t)(limits->cpu + 1), err, errlen) != 0) {
            return -1;
        }
    }
    if (limits->has_mem) {
        if (set_one(RLIMIT_AS, "RLIMIT_AS", (rlim_t)limits->mem, (rlim_t)limits->mem, err,
                    errlen) != 0) {
            return -1;
        }
    }
    if (limits->has_nofile) {
        if (set_one(RLIMIT_NOFILE, "RLIMIT_NOFILE", (rlim_t)limits->nofile,
                    (rlim_t)limits->nofile, err, errlen) != 0) {
            return -1;
        }
    }
    if (limits->has_fsize) {
        if (set_one(RLIMIT_FSIZE, "RLIMIT_FSIZE", (rlim_t)limits->fsize, (rlim_t)limits->fsize,
                    err, errlen) != 0) {
            return -1;
        }
    }
    return 0;
}
