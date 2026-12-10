/* calibrate.c - adaptive limit calibration from recorded runs.
 *
 * Method (three sentences, as required):
 *   1. Collect the CPU seconds and peak memory of every earlier run of the same
 *      command, and take the q-quantile of each (q = 0.95 by default).
 *   2. Multiply by a margin (x1.25 CPU, x1.15 memory) and round up, so ordinary
 *      variation in a healthy run does not trip the limit.
 *   3. Report, for that rule, how many of the recorded runs it would have
 *      failed on, plus a Clopper-Pearson upper bound on the true failure rate
 *      at 95% confidence, so the suggestion carries a stated risk instead of a
 *      bare number.
 */
#define _GNU_SOURCE
#include "calibrate.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

#define CALIB_MIN_SAMPLES 3
#define CALIB_MIB 1048576ULL

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a;
    double y = *(const double *)b;
    return (x > y) - (x < y);
}

/* Copies the JSON string that follows `key` in one log line. This is a field
 * scanner, not a JSON parser: the log format is written by report_json in this
 * same program, so the field shapes are known. Returns 0 on success. */
static int json_string_field(const char *line, const char *key, char *out, size_t outlen)
{
    const char *at = strstr(line, key);
    if (at == NULL) {
        return -1;
    }
    at += strlen(key);
    while (*at == ' ' || *at == ':' || *at == '[') {
        at++;
    }
    if (*at != '"') {
        return -1;
    }
    at++;
    size_t i = 0;
    while (*at != '\0' && *at != '"' && i + 1 < outlen) {
        if (*at == '\\' && at[1] != '\0') {
            at++;
        }
        out[i++] = *at++;
    }
    out[i] = '\0';
    return 0;
}

/* Reads a non-negative number that follows `key`. Returns 0 on success. */
static int json_number_field(const char *line, const char *key, double *out)
{
    const char *at = strstr(line, key);
    if (at == NULL) {
        return -1;
    }
    at += strlen(key);
    while (*at == ' ' || *at == ':') {
        at++;
    }
    if (!isdigit((unsigned char)*at) && *at != '-' && *at != '+') {
        return -1;
    }
    char *end = NULL;
    double value = strtod(at, &end);
    if (end == at || value < 0.0) {
        return -1;
    }
    *out = value;
    return 0;
}

/* Linear-interpolated quantile of a sorted copy. */
static double quantile_of(double *values, int count, double q)
{
    if (count <= 0) {
        return 0.0;
    }
    qsort(values, (size_t)count, sizeof *values, cmp_double);
    if (q <= 0.0) {
        return values[0];
    }
    if (q >= 1.0) {
        return values[count - 1];
    }
    double pos = q * (double)(count - 1);
    int lo = (int)pos;
    double frac = pos - (double)lo;
    if (lo + 1 >= count) {
        return values[count - 1];
    }
    return values[lo] + frac * (values[lo + 1] - values[lo]);
}

/* P(X <= k) for X ~ Binomial(n, p). n is a few hundred at most, so the terms
 * are summed directly instead of through a special function. */
static double binom_cdf(int k, int n, double p)
{
    if (k < 0) {
        return 0.0;
    }
    if (k >= n) {
        return 1.0;
    }
    if (p <= 0.0) {
        return 1.0;
    }
    if (p >= 1.0) {
        return 0.0;
    }
    double term = pow(1.0 - p, (double)n);
    double sum = term;
    for (int i = 1; i <= k; i++) {
        term *= (double)(n - i + 1) / (double)i;
        term *= p / (1.0 - p);
        sum += term;
    }
    return sum > 1.0 ? 1.0 : sum;
}

/* Clopper-Pearson upper bound on the exceedance probability when k of n
 * recorded runs went over the suggested limit: the p for which
 * P(X <= k | n, p) equals the tail budget (1 - confidence). The CDF falls as p
 * rises, so a bisection finds the crossing point. */
static double tail_upper_bound(int k, int n, double confidence)
{
    if (n <= 0) {
        return 1.0;
    }
    double budget = 1.0 - confidence;
    double lo = 0.0;
    double hi = 1.0;
    for (int i = 0; i < 80; i++) {
        double mid = 0.5 * (lo + hi);
        if (binom_cdf(k, n, mid) > budget) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return 0.5 * (lo + hi);
}

static int push(double **values, int *count, int *capacity, double value)
{
    if (*count == *capacity) {
        int next = *capacity == 0 ? 32 : *capacity * 2;
        double *grown = realloc(*values, (size_t)next * sizeof **values);
        if (grown == NULL) {
            return -1;
        }
        *values = grown;
        *capacity = next;
    }
    (*values)[(*count)++] = value;
    return 0;
}

int calibrate_from_history(const char *path, const char *command_key, double quantile,
                           double margin_cpu, double margin_mem, calibrate_t *out, char *err,
                           size_t errlen)
{
    memset(out, 0, sizeof *out);
    if (quantile <= 0.0 || quantile >= 1.0) {
        snprintf(err, errlen, "calibration quantile must be between 0 and 1 exclusive");
        return -1;
    }
    if (margin_cpu < 1.0 || margin_mem < 1.0) {
        snprintf(err, errlen, "calibration margins must be 1.0 or larger");
        return -1;
    }

    FILE *file = fopen(path, "r");
    if (file == NULL) {
        snprintf(err, errlen, "cannot read history %s: %s", path, strerror(errno));
        return -1;
    }

    double *cpu = NULL;
    double *mem = NULL;
    int cpu_count = 0;
    int mem_count = 0;
    int cpu_cap = 0;
    int mem_cap = 0;
    char line[8192];
    while (fgets(line, sizeof line, file) != NULL) {
        char first[512];
        if (json_string_field(line, "\"command\":[", first, sizeof first) != 0) {
            continue;
        }
        if (strcmp(first, command_key) != 0) {
            continue;
        }
        double value = 0.0;
        double user_seconds = 0.0;
        double sys_seconds = 0.0;
        if (json_number_field(line, "\"cpu_user_seconds\":", &user_seconds) == 0 &&
            json_number_field(line, "\"cpu_system_seconds\":", &sys_seconds) == 0) {
            value = user_seconds + sys_seconds;
            if (push(&cpu, &cpu_count, &cpu_cap, value) != 0) {
                fclose(file);
                free(cpu);
                free(mem);
                snprintf(err, errlen, "out of memory while reading history");
                return -1;
            }
        }
        double rss_bytes = 0.0;
        double vm_bytes = 0.0;
        if (json_number_field(line, "\"peak_rss_bytes\":", &rss_bytes) == 0 &&
            json_number_field(line, "\"peak_vm_bytes\":", &vm_bytes) == 0) {
            value = rss_bytes > vm_bytes ? rss_bytes : vm_bytes;
            if (push(&mem, &mem_count, &mem_cap, value) != 0) {
                fclose(file);
                free(cpu);
                free(mem);
                snprintf(err, errlen, "out of memory while reading history");
                return -1;
            }
        }
    }
    fclose(file);

    int samples = cpu_count < mem_count ? cpu_count : mem_count;
    if (samples < CALIB_MIN_SAMPLES) {
        snprintf(err, errlen,
                 "history for \"%s\" has %d usable run%s; at least %d are needed to calibrate",
                 command_key, samples, samples == 1 ? "" : "s", CALIB_MIN_SAMPLES);
        free(cpu);
        free(mem);
        return -1;
    }

    out->samples = samples;
    out->quantile = quantile;
    out->cpu_margin = margin_cpu;
    out->mem_margin = margin_mem;

    out->have_cpu = cpu_count >= CALIB_MIN_SAMPLES;
    if (out->have_cpu) {
        out->cpu_quantile_value = quantile_of(cpu, cpu_count, quantile);
        double suggested = ceil(out->cpu_quantile_value * margin_cpu);
        if (suggested < 1.0) {
            suggested = 1.0;
        }
        out->cpu_seconds = (unsigned long long)suggested;
        for (int i = 0; i < cpu_count; i++) {
            if (cpu[i] > (double)out->cpu_seconds) {
                out->cpu_over++;
            }
        }
        out->cpu_risk = tail_upper_bound(out->cpu_over, cpu_count, CALIB_CONFIDENCE);
    }

    out->have_mem = mem_count >= CALIB_MIN_SAMPLES;
    if (out->have_mem) {
        out->mem_quantile_value = quantile_of(mem, mem_count, quantile);
        double suggested = ceil(out->mem_quantile_value * margin_mem);
        double mib = ceil(suggested / (double)CALIB_MIB);
        if (mib < 1.0) {
            mib = 1.0;
        }
        out->mem_bytes = (uint64_t)mib * CALIB_MIB;
        for (int i = 0; i < mem_count; i++) {
            if (mem[i] > (double)out->mem_bytes) {
                out->mem_over++;
            }
        }
        out->mem_risk = tail_upper_bound(out->mem_over, mem_count, CALIB_CONFIDENCE);
    }

    free(cpu);
    free(mem);
    return 0;
}

void calibrate_render(const calibrate_t *cal, const char *command_key, FILE *out)
{
    fprintf(out, "calibration for \"%s\" from %d recorded run%s (quantile %.2f)\n", command_key,
            cal->samples, cal->samples == 1 ? "" : "s", cal->quantile);
    if (cal->have_cpu) {
        fprintf(out,
                "  cpu : p%.0f = %.3f s, margin x%.2f -> limit %llu s\n"
                "        runs above it: %d of %d (%.1f%%); with %.0f%% confidence at most "
                "%.1f%% of future runs exceed it\n",
                cal->quantile * 100.0, cal->cpu_quantile_value, cal->cpu_margin,
                cal->cpu_seconds, cal->cpu_over, cal->samples,
                100.0 * (double)cal->cpu_over / (double)cal->samples, CALIB_CONFIDENCE * 100.0,
                100.0 * cal->cpu_risk);
    }
    if (cal->have_mem) {
        char raw[32];
        char limit[32];
        util_format_bytes((uint64_t)cal->mem_quantile_value, raw, sizeof raw);
        util_format_bytes(cal->mem_bytes, limit, sizeof limit);
        fprintf(out,
                "  mem : p%.0f = %s, margin x%.2f -> limit %s\n"
                "        runs above it: %d of %d (%.1f%%); with %.0f%% confidence at most "
                "%.1f%% of future runs exceed it\n",
                cal->quantile * 100.0, raw, cal->mem_margin, limit, cal->mem_over, cal->samples,
                100.0 * (double)cal->mem_over / (double)cal->samples, CALIB_CONFIDENCE * 100.0,
                100.0 * cal->mem_risk);
    }
    fputs("  risk: the bound is exact for exchangeable runs of the same command; it does not\n"
          "        cover a run that behaves differently from everything in the history\n",
          out);
}
