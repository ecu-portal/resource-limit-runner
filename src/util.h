/* util.h - small helpers shared by the runner modules.
 *
 * Resource Limit Runner (project 76, Systems Programming).
 */
#ifndef RLRUN_UTIL_H
#define RLRUN_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* Parse a byte size with an optional K/M/G suffix ("64M", "512K", "1048576").
 * Returns 0 on success, -1 on failure with a message in err. */
int util_parse_size(const char *text, uint64_t *out, char *err, size_t errlen);

/* Parse a non-negative decimal number of seconds ("2", "0.5"). */
int util_parse_seconds(const char *text, double *out, char *err, size_t errlen);

/* Parse a non-negative integer. */
int util_parse_ull(const char *text, unsigned long long *out, char *err, size_t errlen);

/* Monotonic clock in seconds, used for wall-clock accounting. */
double util_now(void);

/* Name of a signal number, e.g. "SIGXCPU", or "SIG<n>" when unknown. */
const char *util_signal_name(int sig);

/* Human readable byte count: "1.5 MiB". */
void util_format_bytes(uint64_t bytes, char *buf, size_t len);

/* Read a file holding a single integer (used for /proc entries).
 * Returns 0 on success. */
int util_read_ll(const char *path, long long *out);

/* Number of open descriptors held by pid, or -1 when it cannot be read. */
int util_count_fds(pid_t pid);

/* Peak/current virtual and resident size of pid in KiB, 0 when unknown. */
void util_read_vm(pid_t pid, long long *vm_peak_kb, long long *vm_rss_kb);

#endif /* RLRUN_UTIL_H */
