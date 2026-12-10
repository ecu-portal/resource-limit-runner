/* main.c - command line interface for the Resource Limit Runner.
 *
 * Project 76, Systems Programming: run a command under CPU, memory and
 * open-file limits set with setrlimit(), and report which limit (if any)
 * the command reached.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "attribute.h"
#include "calibrate.h"
#include "limit.h"
#include "monitor.h"
#include "report.h"
#include "util.h"

#define RLRUN_VERSION "1.0.0"

typedef struct {
    limits_t limits;
    run_opts_t run;
    const char *label;
    const char *json_path;
    const char *log_path;
    int format_json;
    int quiet;

    /* Adaptive calibration and statistical attribution (research additions).
     * All defaults keep the original behaviour when the options are absent. */
    const char *calib_history;
    double calib_quantile;
    double calib_margin_cpu;
    double calib_margin_mem;
    int calibrate_only;
    int attribute_stats;
} options_t;

static void print_usage(FILE *out)
{
    fputs(
        "Resource Limit Runner " RLRUN_VERSION
        " - run a command under resource limits and report violations\n"
        "\n"
        "Usage:\n"
        "  rlrun [OPTIONS] -- COMMAND [ARGUMENT...]\n"
        "  rlrun [OPTIONS] --shell 'COMMAND STRING'\n"
        "  rlrun --conf FILE [OPTIONS] -- COMMAND [ARGUMENT...]\n"
        "\n"
        "Limits (at least one is required):\n"
        "  -c, --cpu SECONDS      RLIMIT_CPU: total CPU time, whole seconds\n"
        "  -m, --mem SIZE         RLIMIT_AS: address space, e.g. 64M, 512K, 1073741824\n"
        "  -n, --nofile N         RLIMIT_NOFILE: maximum open file descriptors\n"
        "  -f, --fsize SIZE       RLIMIT_FSIZE: largest file the command may create\n"
        "\n"
        "Runner behaviour:\n"
        "  -w, --wall SECONDS     wall-clock timeout, enforced by the runner\n"
        "  -k, --kill-grace SEC   wait this long after SIGTERM before SIGKILL (default 1.0)\n"
        "  -C, --capture          capture the command's stdout/stderr and show them in the report\n"
        "  -o, --stdout FILE      write the command's stdout to FILE (without --capture)\n"
        "  -e, --stderr FILE      write the command's stderr to FILE (without --capture)\n"
        "  -L, --label TEXT       name this run in the report (used by the GUI history)\n"
        "      --conf FILE        read options from FILE (key = value lines); CLI wins\n"
        "      --json FILE        also write the JSON report to FILE ('-' means stdout)\n"
        "      --log FILE         append one JSON line per run to FILE\n"
        "      --format FORMAT    report format on stdout: text (default) or json\n"
        "      --calibrate-history FILE\n"
        "                         learn limits from a previous --log file for this command\n"
        "      --calibrate        print the learned limits and exit without running\n"
        "      --calibrate-quantile Q   quantile of past peaks to use (default 0.95)\n"
        "      --calibrate-margin-cpu M multiplier on the CPU quantile (default 1.25)\n"
        "      --calibrate-margin-mem M multiplier on the memory quantile (default 1.15)\n"
        "      --attribute RULE   attribution rule: legacy (default) or stats\n"
        "  -q, --quiet            do not print the report, only the exit code\n"
        "  -V, --version          print the version\n"
        "  -h, --help             print this help\n"
        "\n"
        "Exit codes:\n"
        "  0 within limits      1 command failed      2 bad arguments\n"
        "  3 could not start    4 CPU limit           5 memory limit\n"
        "  6 open-file limit    7 wall timeout        8 killed by signal\n"
        "  9 file-size limit   10 attribution uncertain (--attribute stats)\n"
        "\n"
        "Examples:\n"
        "  rlrun --cpu 2 -- ./busy-loop\n"
        "  rlrun --mem 64M --nofile 32 -- ./my-program --flag\n"
        "  rlrun --cpu 5 --mem 128M --capture --format json -- python3 work.py\n",
        out);
}

/* One place that turns "key = value" into fields, shared by the config file
 * parser and the command line so both accept the same names and the same
 * validation. */
static int apply_option(options_t *opts, const char *key, const char *value, char *err,
                        size_t errlen)
{
    if (strcmp(key, "cpu") == 0) {
        unsigned long long v = 0;
        if (util_parse_ull(value, &v, err, errlen) != 0) {
            return -1;
        }
        opts->limits.has_cpu = 1;
        opts->limits.cpu = v;
        return 0;
    }
    if (strcmp(key, "mem") == 0 || strcmp(key, "memory") == 0) {
        uint64_t v = 0;
        if (util_parse_size(value, &v, err, errlen) != 0) {
            return -1;
        }
        opts->limits.has_mem = 1;
        opts->limits.mem = v;
        return 0;
    }
    if (strcmp(key, "nofile") == 0) {
        unsigned long long v = 0;
        if (util_parse_ull(value, &v, err, errlen) != 0) {
            return -1;
        }
        opts->limits.has_nofile = 1;
        opts->limits.nofile = v;
        return 0;
    }
    if (strcmp(key, "fsize") == 0) {
        uint64_t v = 0;
        if (util_parse_size(value, &v, err, errlen) != 0) {
            return -1;
        }
        opts->limits.has_fsize = 1;
        opts->limits.fsize = v;
        return 0;
    }
    if (strcmp(key, "wall") == 0) {
        double v = 0.0;
        if (util_parse_seconds(value, &v, err, errlen) != 0) {
            return -1;
        }
        opts->run.wall_seconds = v;
        return 0;
    }
    if (strcmp(key, "kill-grace") == 0 || strcmp(key, "kill_grace") == 0) {
        double v = 0.0;
        if (util_parse_seconds(value, &v, err, errlen) != 0) {
            return -1;
        }
        opts->run.kill_grace_seconds = v;
        return 0;
    }
    if (strcmp(key, "capture") == 0) {
        opts->run.capture = (value == NULL || strcmp(value, "no") != 0) ? 1 : 0;
        return 0;
    }
    if (strcmp(key, "quiet") == 0) {
        opts->quiet = (value == NULL || strcmp(value, "no") != 0) ? 1 : 0;
        return 0;
    }
    if (strcmp(key, "label") == 0) {
        opts->label = value;
        return 0;
    }
    if (strcmp(key, "stdout") == 0) {
        opts->run.stdout_path = value;
        return 0;
    }
    if (strcmp(key, "stderr") == 0) {
        opts->run.stderr_path = value;
        return 0;
    }
    if (strcmp(key, "format") == 0) {
        if (strcmp(value, "json") == 0) {
            opts->format_json = 1;
        } else if (strcmp(value, "text") == 0) {
            opts->format_json = 0;
        } else {
            snprintf(err, errlen, "format must be 'text' or 'json'");
            return -1;
        }
        return 0;
    }
    snprintf(err, errlen, "unknown option '%s'", key);
    return -1;
}

static int load_config(options_t *opts, const char *path, char *err, size_t errlen)
{
    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        snprintf(err, errlen, "cannot open config file '%s': %s", path, strerror(errno));
        return -1;
    }
    char line[512];
    int line_number = 0;
    int result = 0;
    while (fgets(line, sizeof line, fp) != NULL) {
        line_number++;
        char *text = line;
        while (*text == ' ' || *text == '\t') {
            text++;
        }
        char *comment = strchr(text, '#');
        if (comment != NULL) {
            *comment = '\0';
        }
        size_t len = strlen(text);
        while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r' || text[len - 1] == ' ' ||
                           text[len - 1] == '\t')) {
            text[--len] = '\0';
        }
        if (len == 0) {
            continue;
        }
        char *equals = strchr(text, '=');
        if (equals == NULL) {
            snprintf(err, errlen, "%s:%d: expected 'key = value'", path, line_number);
            result = -1;
            break;
        }
        *equals = '\0';
        char *key = text;
        char *value = equals + 1;
        size_t key_len = strlen(key);
        while (key_len > 0 && (key[key_len - 1] == ' ' || key[key_len - 1] == '\t')) {
            key[--key_len] = '\0';
        }
        while (*value == ' ' || *value == '\t') {
            value++;
        }
        char inner[256];
        if (apply_option(opts, key, value, inner, sizeof inner) != 0) {
            snprintf(err, errlen, "%s:%d: %s", path, line_number, inner);
            result = -1;
            break;
        }
    }
    fclose(fp);
    return result;
}

static const char *find_config_argument(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--conf") == 0 && i + 1 < argc) {
            return argv[i + 1];
        }
        if (strncmp(argv[i], "--conf=", 7) == 0) {
            return argv[i] + 7;
        }
    }
    return NULL;
}

static int write_json_file(const char *path, const char *label, char *const argv[],
                           const limits_t *limits, const run_opts_t *opts,
                           const run_result_t *result, const verdict_t *verdict)
{
    FILE *fp = NULL;
    int is_stdout = (strcmp(path, "-") == 0);
    if (is_stdout) {
        fp = stdout;
    } else {
        fp = fopen(path, "a");
        if (fp == NULL) {
            fprintf(stderr, "rlrun: cannot open '%s': %s\n", path, strerror(errno));
            return -1;
        }
    }
    report_json(fp, label, argv, limits, opts, result, verdict);
    if (is_stdout) {
        fflush(fp);
    } else {
        fclose(fp);
    }
    return 0;
}

/* Maps a statistical attribution choice onto the stable exit-code contract. */
static int verdict_code_for(attrib_choice_t choice)
{
    switch (choice) {
    case ATTRIB_OK: return RLRUN_OK;
    case ATTRIB_EXEC_FAILED: return RLRUN_EXEC_FAILED;
    case ATTRIB_TIMEOUT: return RLRUN_TIMEOUT;
    case ATTRIB_CPU: return RLRUN_CPU_LIMIT;
    case ATTRIB_MEMORY: return RLRUN_MEM_LIMIT;
    case ATTRIB_NOFILE: return RLRUN_NOFILE_LIMIT;
    case ATTRIB_FSIZE: return RLRUN_FSIZE_LIMIT;
    case ATTRIB_SIGNALED: return RLRUN_SIGNALED;
    case ATTRIB_NONZERO: return RLRUN_EXIT_NONZERO;
    case ATTRIB_AMBIGUOUS: return RLRUN_AMBIGUOUS;
    }
    return RLRUN_USAGE;
}

int main(int argc, char **argv)
{
    options_t opts;
    memset(&opts, 0, sizeof opts);
    opts.run.kill_grace_seconds = 1.0;
    opts.run.capture_limit = 256u * 1024u;
    opts.calib_quantile = 0.95;
    opts.calib_margin_cpu = 1.25;
    opts.calib_margin_mem = 1.15;

    char err[512];

    const char *conf_path = find_config_argument(argc, argv);
    if (conf_path != NULL) {
        if (load_config(&opts, conf_path, err, sizeof err) != 0) {
            fprintf(stderr, "rlrun: %s\n", err);
            return RLRUN_USAGE;
        }
    }

    static const struct option long_options[] = {
        { "cpu", required_argument, NULL, 'c' },
        { "mem", required_argument, NULL, 'm' },
        { "memory", required_argument, NULL, 'm' },
        { "nofile", required_argument, NULL, 'n' },
        { "fsize", required_argument, NULL, 'f' },
        { "wall", required_argument, NULL, 'w' },
        { "kill-grace", required_argument, NULL, 'k' },
        { "capture", no_argument, NULL, 'C' },
        { "stdout", required_argument, NULL, 'o' },
        { "stderr", required_argument, NULL, 'e' },
        { "label", required_argument, NULL, 'L' },
        { "conf", required_argument, NULL, 1001 },
        { "json", required_argument, NULL, 1002 },
        { "log", required_argument, NULL, 1003 },
        { "format", required_argument, NULL, 1004 },
        { "shell", required_argument, NULL, 1005 },
        { "calibrate-history", required_argument, NULL, 1006 },
        { "calibrate", no_argument, NULL, 1007 },
        { "calibrate-quantile", required_argument, NULL, 1008 },
        { "calibrate-margin-cpu", required_argument, NULL, 1009 },
        { "calibrate-margin-mem", required_argument, NULL, 1010 },
        { "attribute", required_argument, NULL, 1011 },
        { "quiet", no_argument, NULL, 'q' },
        { "version", no_argument, NULL, 'V' },
        { "help", no_argument, NULL, 'h' },
        { NULL, 0, NULL, 0 },
    };

    const char *shell_command = NULL;
    int option = 0;
    while ((option = getopt_long(argc, argv, "c:m:n:f:w:k:Co:e:L:qVh", long_options, NULL)) != -1) {
        const char *key = NULL;
        switch (option) {
        case 'c': key = "cpu"; break;
        case 'm': key = "mem"; break;
        case 'n': key = "nofile"; break;
        case 'f': key = "fsize"; break;
        case 'w': key = "wall"; break;
        case 'k': key = "kill-grace"; break;
        case 'C':
            opts.run.capture = 1;
            break;
        case 'o': key = "stdout"; break;
        case 'e': key = "stderr"; break;
        case 'L': key = "label"; break;
        case 'q': opts.quiet = 1; break;
        case 'V':
            printf("rlrun %s\n", RLRUN_VERSION);
            return 0;
        case 'h':
            print_usage(stdout);
            return 0;
        case 1001:
            /* already loaded before the option loop */
            break;
        case 1002:
            opts.json_path = optarg;
            break;
        case 1003:
            opts.log_path = optarg;
            break;
        case 1004:
            key = "format";
            break;
        case 1005:
            shell_command = optarg;
            break;
        case 1006:
            opts.calib_history = optarg;
            break;
        case 1007:
            opts.calibrate_only = 1;
            break;
        case 1008:
            if (util_parse_seconds(optarg, &opts.calib_quantile, err, sizeof err) != 0 ||
                opts.calib_quantile <= 0.0 || opts.calib_quantile >= 1.0) {
                fputs("rlrun: --calibrate-quantile needs a value between 0 and 1\n", stderr);
                return RLRUN_USAGE;
            }
            break;
        case 1009:
            if (util_parse_seconds(optarg, &opts.calib_margin_cpu, err, sizeof err) != 0 ||
                opts.calib_margin_cpu < 1.0) {
                fputs("rlrun: --calibrate-margin-cpu needs a value of 1.0 or more\n", stderr);
                return RLRUN_USAGE;
            }
            break;
        case 1010:
            if (util_parse_seconds(optarg, &opts.calib_margin_mem, err, sizeof err) != 0 ||
                opts.calib_margin_mem < 1.0) {
                fputs("rlrun: --calibrate-margin-mem needs a value of 1.0 or more\n", stderr);
                return RLRUN_USAGE;
            }
            break;
        case 1011:
            if (strcmp(optarg, "stats") == 0) {
                opts.attribute_stats = 1;
            } else if (strcmp(optarg, "legacy") == 0) {
                opts.attribute_stats = 0;
            } else {
                fputs("rlrun: --attribute accepts legacy or stats\n", stderr);
                return RLRUN_USAGE;
            }
            break;
        case '?':
        default:
            fputs("rlrun: use --help for the option list\n", stderr);
            return RLRUN_USAGE;
        }
        if (key != NULL) {
            if (apply_option(&opts, key, optarg, err, sizeof err) != 0) {
                fprintf(stderr, "rlrun: %s\n", err);
                return RLRUN_USAGE;
            }
        }
    }

    if (opts.run.capture && (opts.run.stdout_path != NULL || opts.run.stderr_path != NULL)) {
        fputs("rlrun: --capture cannot be combined with --stdout/--stderr\n", stderr);
        return RLRUN_USAGE;
    }

    char *const *command = NULL;
    static char *shell_argv[4];
    if (shell_command != NULL) {
        if (optind < argc) {
            fputs("rlrun: give either --shell or a command, not both\n", stderr);
            return RLRUN_USAGE;
        }
        shell_argv[0] = (char *)"/bin/sh";
        shell_argv[1] = (char *)"-c";
        shell_argv[2] = (char *)shell_command;
        shell_argv[3] = NULL;
        command = shell_argv;
    } else {
        if (optind >= argc) {
            fputs("rlrun: no command given; see --help\n", stderr);
            return RLRUN_USAGE;
        }
        command = &argv[optind];
    }

    /* Adaptive calibration: the history key is the label when one was given,
     * otherwise the command itself, so runs of the same program are grouped. */
    const char *command_key = opts.label != NULL ? opts.label : command[0];
    calibrate_t cal;
    int calibrated = 0;
    if (opts.calib_history != NULL) {
        if (calibrate_from_history(opts.calib_history, command_key, opts.calib_quantile,
                                   opts.calib_margin_cpu, opts.calib_margin_mem, &cal, err,
                                   sizeof err) != 0) {
            fprintf(stderr, "rlrun: %s\n", err);
            return RLRUN_USAGE;
        }
        calibrated = 1;
        if (opts.calibrate_only) {
            calibrate_render(&cal, command_key, stdout);
            return RLRUN_OK;
        }
        /* A limit typed on the command line always wins over the learned one. */
        if (!opts.limits.has_cpu && cal.have_cpu) {
            opts.limits.has_cpu = 1;
            opts.limits.cpu = cal.cpu_seconds;
        }
        if (!opts.limits.has_mem && cal.have_mem) {
            opts.limits.has_mem = 1;
            opts.limits.mem = cal.mem_bytes;
        }
    } else if (opts.calibrate_only) {
        fputs("rlrun: --calibrate needs --calibrate-history FILE\n", stderr);
        return RLRUN_USAGE;
    }
    if (calibrated && !opts.quiet) {
        /* Explanatory text goes to stderr so a JSON report on stdout stays valid. */
        calibrate_render(&cal, command_key, stderr);
    }

    if (limits_validate(&opts.limits, err, sizeof err) != 0) {
        fprintf(stderr, "rlrun: %s\n", err);
        return RLRUN_USAGE;
    }

    run_result_t result;
    if (runner_execute(command, &opts.limits, &opts.run, &result) != 0) {
        fprintf(stderr, "rlrun: could not run the command: %s\n", strerror(errno));
        return RLRUN_USAGE;
    }

    verdict_t verdict;
    report_classify(&opts.limits, &opts.run, &result, &verdict);

    /* Optional statistical rule: same evidence, but a reported confidence and an
     * explicit "ambiguous" answer instead of a silent guess near the boundary. */
    if (opts.attribute_stats) {
        attribution_t attrib;
        attribute_decide(&opts.limits, &opts.run, &result, &attrib);
        verdict.code = verdict_code_for(attrib.choice);
        verdict.name = attribute_name(attrib.choice);
        verdict.headline = attribute_headline(attrib.choice);
        verdict.confidence = attrib.confidence;
        verdict.has_confidence = 1;
        snprintf(verdict.reason, sizeof verdict.reason, "%s; %.180s (confidence %.2f)",
                 attrib.basis, attrib.detail, attrib.confidence);
    }

    if (!opts.quiet) {
        if (opts.format_json) {
            report_json(stdout, opts.label, command, &opts.limits, &opts.run, &result, &verdict);
        } else {
            report_text(stdout, opts.label, command, &opts.limits, &opts.run, &result, &verdict,
                        opts.run.capture);
        }
    }
    if (opts.json_path != NULL) {
        write_json_file(opts.json_path, opts.label, command, &opts.limits, &opts.run, &result,
                        &verdict);
    }
    if (opts.log_path != NULL) {
        write_json_file(opts.log_path, opts.label, command, &opts.limits, &opts.run, &result,
                        &verdict);
    }

    run_result_free(&result);
    fflush(stdout);
    return verdict.code;
}
