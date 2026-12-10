/* monitor.c - fork/exec under limits, /proc sampling, wall-clock watchdog.
 *
 * The runner is the parent of the command it supervises:
 *
 *   parent --fork--> child --setrlimit--> execvp --> command
 *     |                |                                 |
 *     |                +-- exec error pipe (CLOEXEC) ----+
 *     +-- wait4(WNOHANG) + /proc/<pid> sampling + pipes for output
 */
#define _GNU_SOURCE
#include "monitor.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "util.h"

#define SAMPLE_INTERVAL_MS 1
#define FINAL_DRAIN_MS 300
#define DEFAULT_CAPTURE_LIMIT (256u * 1024u)

typedef struct {
    int fd;
    char *buf;
    size_t len;
    int truncated;
    int eof;
} stream_t;

static int stream_append(stream_t *stream, const char *data, size_t n, size_t limit)
{
    if (stream->len >= limit) {
        stream->truncated = 1;
        return 0;
    }
    size_t room = limit - stream->len;
    size_t take = n < room ? n : room;
    char *grown = realloc(stream->buf, stream->len + take + 1);
    if (grown == NULL) {
        return -1;
    }
    memcpy(grown + stream->len, data, take);
    stream->len += take;
    grown[stream->len] = '\0';
    stream->buf = grown;
    if (take < n) {
        stream->truncated = 1;
    }
    return 0;
}

static void stream_read_ready(stream_t *stream, size_t limit)
{
    if (stream->fd < 0 || stream->eof) {
        return;
    }
    char chunk[8192];
    for (;;) {
        ssize_t n = read(stream->fd, chunk, sizeof chunk);
        if (n > 0) {
            if (stream_append(stream, chunk, (size_t)n, limit) != 0) {
                stream->eof = 1;
                return;
            }
            continue;
        }
        if (n == 0) {
            stream->eof = 1;
            return;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return;
        }
        stream->eof = 1;
        return;
    }
}

/* Waits up to timeout_ms for output on the open streams and reads what is there. */
static void drain_streams(stream_t *streams, int count, size_t limit, int timeout_ms)
{
    struct pollfd fds[2];
    stream_t *owners[2];
    int nfds = 0;
    for (int i = 0; i < count; i++) {
        if (streams[i].fd >= 0 && !streams[i].eof) {
            fds[nfds].fd = streams[i].fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            owners[nfds] = &streams[i];
            nfds++;
        }
    }
    if (nfds == 0) {
        if (timeout_ms > 0) {
            struct timespec ts = { 0, (long)timeout_ms * 1000000L };
            nanosleep(&ts, NULL);
        }
        return;
    }
    int ready = poll(fds, (nfds_t)nfds, timeout_ms);
    if (ready <= 0) {
        return;
    }
    for (int i = 0; i < nfds; i++) {
        if (fds[i].revents != 0) {
            stream_read_ready(owners[i], limit);
        }
    }
}

static void child_fail(int status_fd, const char *message)
{
    if (status_fd >= 0) {
        size_t len = strlen(message);
        ssize_t ignored = write(status_fd, message, len);
        (void)ignored;
    }
    _exit(127);
}

static int open_redirect(const char *path, const char *what, char *err, size_t errlen)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        snprintf(err, errlen, "cannot open %s file '%s': %s", what, path, strerror(errno));
    }
    return fd;
}

int runner_execute(char *const argv[], const limits_t *limits, const run_opts_t *opts,
                   run_result_t *res)
{
    memset(res, 0, sizeof *res);
    res->exit_code = -1;

    size_t limit_bytes = opts->capture_limit > 0 ? opts->capture_limit : DEFAULT_CAPTURE_LIMIT;

    int exec_pipe[2] = { -1, -1 };
    int out_pipe[2] = { -1, -1 };
    int err_pipe[2] = { -1, -1 };

    if (pipe2(exec_pipe, O_CLOEXEC) != 0) {
        return -1;
    }
    if (opts->capture) {
        if (pipe2(out_pipe, O_CLOEXEC) != 0 || pipe2(err_pipe, O_CLOEXEC) != 0) {
            int saved = errno;
            for (int i = 0; i < 2; i++) {
                if (exec_pipe[i] >= 0) close(exec_pipe[i]);
                if (out_pipe[i] >= 0) close(out_pipe[i]);
                if (err_pipe[i] >= 0) close(err_pipe[i]);
            }
            errno = saved;
            return -1;
        }
    }

    double started_at = util_now();
    pid_t pid = fork();
    if (pid < 0) {
        int saved = errno;
        for (int i = 0; i < 2; i++) {
            if (exec_pipe[i] >= 0) close(exec_pipe[i]);
            if (out_pipe[i] >= 0) close(out_pipe[i]);
            if (err_pipe[i] >= 0) close(err_pipe[i]);
        }
        errno = saved;
        return -1;
    }

    if (pid == 0) {
        /* ---- child: no dynamic allocation, no stdio buffering ---- */
        if (setpgid(0, 0) != 0) {
            /* Not fatal: the parent calls setpgid too. */
        }
        char err[256];
        if (opts->capture) {
            if (dup2(out_pipe[1], STDOUT_FILENO) < 0 || dup2(err_pipe[1], STDERR_FILENO) < 0) {
                child_fail(exec_pipe[1], "cannot redirect the child's output");
            }
            close(out_pipe[0]);
            close(err_pipe[0]);
            close(out_pipe[1]);
            close(err_pipe[1]);
        } else {
            if (opts->stdout_path != NULL) {
                int fd = open_redirect(opts->stdout_path, "stdout", err, sizeof err);
                if (fd < 0) {
                    child_fail(exec_pipe[1], err);
                }
                if (dup2(fd, STDOUT_FILENO) < 0) {
                    child_fail(exec_pipe[1], "cannot redirect stdout");
                }
                close(fd);
            }
            if (opts->stderr_path != NULL) {
                int fd = open_redirect(opts->stderr_path, "stderr", err, sizeof err);
                if (fd < 0) {
                    child_fail(exec_pipe[1], err);
                }
                if (dup2(fd, STDERR_FILENO) < 0) {
                    child_fail(exec_pipe[1], "cannot redirect stderr");
                }
                close(fd);
            }
        }
        if (limits_apply(limits, err, sizeof err) != 0) {
            child_fail(exec_pipe[1], err);
        }
        execvp(argv[0], argv);
        snprintf(err, sizeof err, "cannot run '%s': %s", argv[0], strerror(errno));
        child_fail(exec_pipe[1], err);
    }

    /* ---- parent ---- */
    setpgid(pid, pid); /* also done in the child; whichever runs first wins */

    close(exec_pipe[1]);
    exec_pipe[1] = -1;

    char exec_message[sizeof res->exec_error];
    ssize_t exec_len;
    do {
        exec_len = read(exec_pipe[0], exec_message, sizeof exec_message - 1);
    } while (exec_len < 0 && errno == EINTR);
    close(exec_pipe[0]);
    exec_pipe[0] = -1;
    if (exec_len > 0) {
        exec_message[exec_len] = '\0';
        res->started = 0;
        snprintf(res->exec_error, sizeof res->exec_error, "%s", exec_message);
    } else {
        res->started = 1;
    }

    stream_t streams[2];
    memset(streams, 0, sizeof streams);
    streams[0].fd = -1;
    streams[1].fd = -1;
    if (opts->capture) {
        close(out_pipe[1]);
        close(err_pipe[1]);
        streams[0].fd = out_pipe[0];
        streams[1].fd = err_pipe[0];
        for (int i = 0; i < 2; i++) {
            int flags = fcntl(streams[i].fd, F_GETFL, 0);
            if (flags >= 0) {
                fcntl(streams[i].fd, F_SETFL, flags | O_NONBLOCK);
            }
        }
    }

    int status = 0;
    struct rusage usage;
    memset(&usage, 0, sizeof usage);
    double wall_deadline = opts->wall_seconds > 0.0 ? started_at + opts->wall_seconds : 0.0;
    double kill_deadline = 0.0;
    int child_done = 0;

    while (!child_done) {
        drain_streams(streams, 2, limit_bytes, SAMPLE_INTERVAL_MS);

        pid_t waited = wait4(pid, &status, WNOHANG, &usage);
        if (waited == pid) {
            child_done = 1;
            break;
        }
        if (waited < 0 && errno != EINTR) {
            child_done = 1;
            break;
        }

        /* Virtual and resident peaks are sampled for every run: they make the
         * report useful and they are the evidence for memory attribution. The
         * descriptor table is only walked when an open-file limit is set. */
        util_read_vm(pid, &res->peak_vm_kb, &res->peak_rss_kb);
        if (limits->has_nofile) {
            int fds = util_count_fds(pid);
            if (fds > res->peak_open_fds) {
                res->peak_open_fds = fds;
            }
        }

        double now = util_now();
        if (wall_deadline > 0.0 && !res->timed_out && now >= wall_deadline) {
            res->timed_out = 1;
            kill(-pid, SIGTERM);
            kill(pid, SIGTERM);
            kill_deadline = now + opts->kill_grace_seconds;
        } else if (res->timed_out && !res->killed_after_grace && now >= kill_deadline) {
            res->killed_after_grace = 1;
            kill(-pid, SIGKILL);
            kill(pid, SIGKILL);
        }
    }

    /* The child is gone; collect anything still sitting in the pipes. */
    if (opts->capture) {
        double until = util_now() + (double)FINAL_DRAIN_MS / 1000.0;
        while ((!streams[0].eof || !streams[1].eof) && util_now() < until) {
            drain_streams(streams, 2, limit_bytes, 50);
        }
    }

    res->wall_seconds = util_now() - started_at;
    res->exited = WIFEXITED(status);
    res->exit_code = res->exited ? WEXITSTATUS(status) : -1;
    res->signaled = WIFSIGNALED(status);
    res->term_signal = res->signaled ? WTERMSIG(status) : 0;
    res->cpu_user_seconds = (double)usage.ru_utime.tv_sec + (double)usage.ru_utime.tv_usec / 1e6;
    res->cpu_sys_seconds = (double)usage.ru_stime.tv_sec + (double)usage.ru_stime.tv_usec / 1e6;
    /* ru_maxrss is in kilobytes on Linux and is a true high-water mark, so it
     * corrects for peaks shorter than one sampling interval. */
    if (usage.ru_maxrss > res->peak_rss_kb) {
        res->peak_rss_kb = usage.ru_maxrss;
    }

    for (int i = 0; i < 2; i++) {
        if (streams[i].fd >= 0) {
            close(streams[i].fd);
            streams[i].fd = -1;
        }
    }
    res->out = streams[0].buf;
    res->out_len = streams[0].len;
    res->out_truncated = streams[0].truncated;
    res->err = streams[1].buf;
    res->err_len = streams[1].len;
    res->err_truncated = streams[1].truncated;
    return 0;
}

void run_result_free(run_result_t *res)
{
    if (res == NULL) {
        return;
    }
    free(res->out);
    free(res->err);
    res->out = NULL;
    res->err = NULL;
}
