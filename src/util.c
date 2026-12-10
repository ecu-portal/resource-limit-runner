/* util.c - small helpers shared by the runner modules. */
#define _GNU_SOURCE
#include "util.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int util_parse_ull(const char *text, unsigned long long *out, char *err, size_t errlen)
{
    if (text == NULL || *text == '\0') {
        snprintf(err, errlen, "empty number");
        return -1;
    }
    if (text[0] == '-' || text[0] == '+') {
        snprintf(err, errlen, "'%s' must be a positive whole number", text);
        return -1;
    }
    errno = 0;
    char *end = NULL;
    unsigned long long value = strtoull(text, &end, 10);
    if (errno == ERANGE) {
        snprintf(err, errlen, "'%s' is too large", text);
        return -1;
    }
    if (end == text || *end != '\0') {
        snprintf(err, errlen, "'%s' is not a whole number", text);
        return -1;
    }
    *out = value;
    return 0;
}

int util_parse_size(const char *text, uint64_t *out, char *err, size_t errlen)
{
    if (text == NULL || *text == '\0') {
        snprintf(err, errlen, "empty size");
        return -1;
    }
    char digits[32];
    size_t i = 0;
    while (text[i] != '\0' && isdigit((unsigned char)text[i])) {
        if (i + 1 >= sizeof digits) {
            snprintf(err, errlen, "'%s' is too large", text);
            return -1;
        }
        digits[i] = text[i];
        i++;
    }
    if (i == 0) {
        snprintf(err, errlen, "'%s' does not start with a number", text);
        return -1;
    }
    digits[i] = '\0';

    unsigned long long base = 0;
    if (util_parse_ull(digits, &base, err, errlen) != 0) {
        return -1;
    }

    /* Suffix: K, M, G, T, optionally followed by B or iB ("64M", "64MB", "64MiB"). */
    const char *suffix = text + i;
    unsigned long long mult = 1;
    if (*suffix != '\0') {
        switch (tolower((unsigned char)*suffix)) {
        case 'k': mult = 1024ULL; break;
        case 'm': mult = 1024ULL * 1024ULL; break;
        case 'g': mult = 1024ULL * 1024ULL * 1024ULL; break;
        case 't': mult = 1024ULL * 1024ULL * 1024ULL * 1024ULL; break;
        default:
            snprintf(err, errlen, "unknown size suffix in '%s' (use K, M or G)", text);
            return -1;
        }
        suffix++;
        if (*suffix == 'i' || *suffix == 'I') {
            suffix++;
        }
        if (*suffix == 'b' || *suffix == 'B') {
            suffix++;
        }
        if (*suffix != '\0') {
            snprintf(err, errlen, "unexpected characters '%s' in size '%s'", suffix, text);
            return -1;
        }
    }
    if (base != 0 && base > UINT64_MAX / mult) {
        snprintf(err, errlen, "'%s' is too large", text);
        return -1;
    }
    *out = (uint64_t)base * mult;
    return 0;
}

int util_parse_seconds(const char *text, double *out, char *err, size_t errlen)
{
    if (text == NULL || *text == '\0') {
        snprintf(err, errlen, "empty number of seconds");
        return -1;
    }
    if (text[0] == '-' || text[0] == '+') {
        snprintf(err, errlen, "'%s' must be a positive number of seconds", text);
        return -1;
    }
    errno = 0;
    char *end = NULL;
    double value = strtod(text, &end);
    if (end == text || *end != '\0' || errno == ERANGE) {
        snprintf(err, errlen, "'%s' is not a number of seconds", text);
        return -1;
    }
    if (value < 0.0 || value > 1e9) {
        snprintf(err, errlen, "'%s' is outside the accepted range", text);
        return -1;
    }
    *out = value;
    return 0;
}

double util_now(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0.0;
    }
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

const char *util_signal_name(int sig)
{
    switch (sig) {
    case SIGHUP:   return "SIGHUP";
    case SIGINT:   return "SIGINT";
    case SIGQUIT:  return "SIGQUIT";
    case SIGILL:   return "SIGILL";
    case SIGTRAP:  return "SIGTRAP";
    case SIGABRT:  return "SIGABRT";
    case SIGBUS:   return "SIGBUS";
    case SIGFPE:   return "SIGFPE";
    case SIGKILL:  return "SIGKILL";
    case SIGUSR1:  return "SIGUSR1";
    case SIGSEGV:  return "SIGSEGV";
    case SIGUSR2:  return "SIGUSR2";
    case SIGPIPE:  return "SIGPIPE";
    case SIGALRM:  return "SIGALRM";
    case SIGTERM:  return "SIGTERM";
    case SIGCHLD:  return "SIGCHLD";
    case SIGXCPU:  return "SIGXCPU";
    case SIGXFSZ:  return "SIGXFSZ";
    case SIGSTOP:  return "SIGSTOP";
    case SIGSYS:   return "SIGSYS";
    default:       break;
    }
    static char unknown[16];
    snprintf(unknown, sizeof unknown, "SIG%d", sig);
    return unknown;
}

void util_format_bytes(uint64_t bytes, char *buf, size_t len)
{
    static const char *units[] = { "B", "KiB", "MiB", "GiB", "TiB" };
    double value = (double)bytes;
    size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < sizeof units / sizeof units[0]) {
        value /= 1024.0;
        unit++;
    }
    if (unit == 0) {
        snprintf(buf, len, "%.0f %s", value, units[unit]);
    } else {
        snprintf(buf, len, "%.1f %s", value, units[unit]);
    }
}

int util_read_ll(const char *path, long long *out)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    char buf[64];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) {
        return -1;
    }
    buf[n] = '\0';
    char *end = NULL;
    errno = 0;
    long long value = strtoll(buf, &end, 10);
    if (errno != 0 || end == buf) {
        return -1;
    }
    *out = value;
    return 0;
}

int util_count_fds(pid_t pid)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%ld/fd", (long)pid);
    DIR *dir = opendir(path);
    if (dir == NULL) {
        return -1;
    }
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        count++;
    }
    closedir(dir);
    return count;
}

void util_read_vm(pid_t pid, long long *vm_peak_kb, long long *vm_rss_kb)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%ld/status", (long)pid);
    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        return;
    }
    char line[256];
    long long vm_size = 0;
    while (fgets(line, sizeof line, fp) != NULL) {
        long long value = 0;
        if (sscanf(line, "VmPeak: %lld kB", &value) == 1) {
            if (value > *vm_peak_kb) {
                *vm_peak_kb = value;
            }
        } else if (sscanf(line, "VmSize: %lld kB", &value) == 1) {
            vm_size = value;
        } else if (sscanf(line, "VmRSS: %lld kB", &value) == 1) {
            if (value > *vm_rss_kb) {
                *vm_rss_kb = value;
            }
        } else if (sscanf(line, "VmHWM: %lld kB", &value) == 1) {
            if (value > *vm_rss_kb) {
                *vm_rss_kb = value;
            }
        }
    }
    fclose(fp);
    /* Kernels without VmPeak fall back to the current VmSize sample. */
    if (*vm_peak_kb == 0 && vm_size > 0) {
        *vm_peak_kb = vm_size;
    }
}
