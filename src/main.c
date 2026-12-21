#include "report.h"
#include "tracer.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define VERSION "0.1.0"
#define EXIT_PROCTAPE 125 /* our own failure, as in env(1) or timeout(1) */

static const char usage[] =
    "Usage: proctape [options] [--] command [args...]\n"
    "\n"
    "Run a command, record every process it creates, and save the recording\n"
    "as an interactive HTML timeline.\n"
    "\n"
    "Options:\n"
    "  -o, --output FILE  where to save (default: proctape.html, - for stdout);\n"
    "                     a name ending in .json selects JSON\n"
    "  -j, --json         write JSON instead of HTML\n"
    "  -t, --tree         also print the process tree to stderr; without -o,\n"
    "                     no file is written\n"
    "  -d, --detach       stop recording when the command exits, even if it\n"
    "                     left background processes behind\n"
    "  -n, --no-args      record program names only, not their arguments\n"
    "  -q, --quiet        no summary line\n"
    "  -h, --help         show this help\n"
    "  -V, --version      show the version\n"
    "\n"
    "The exit status is that of the command (128 + N if signal N killed it),\n"
    "127 if it was not found, 126 if it could not be run, and 125 if proctape\n"
    "itself failed.\n";

/*
 * Open the report before running anything: finding out that the path is wrong
 * after a ten-minute build would be cruel. An existing file is not emptied yet.
 */
static int open_output(const char *path, bool *created)
{
    *created = false;
    if (strcmp(path, "-") == 0)
        return fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    if (fd >= 0)
        *created = true;
    else if (errno == EEXIST)
        fd = open(path, O_WRONLY | O_CLOEXEC);
    return fd;
}

/* Returns false, with errno set, if the report could not be written fully. */
static bool write_output(int fd, bool json, const struct trace *t)
{
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
        lseek(fd, 0, SEEK_CUR) == 0 && ftruncate(fd, 0) != 0)
        return false;
    FILE *out = fdopen(fd, "w");
    if (!out)
        return false;
    if (json)
        report_json(out, t);
    else
        report_html(out, t);
    bool ok = !ferror(out);
    return fclose(out) == 0 && ok;
}

static void print_summary(const struct trace *t, const char *path)
{
    char buf[32];
    size_t n = t->proc_count;
    fprintf(stderr, "proctape: %zu process%s in %s", n, n == 1 ? "" : "es",
            format_duration(t->duration, buf, sizeof buf));
    if (path)
        fprintf(stderr, ", saved to %s", path);
    putc('\n', stderr);
}

int main(int argc, char **argv)
{
    static const struct option options[] = {
        {"output", required_argument, NULL, 'o'},
        {"json", no_argument, NULL, 'j'},
        {"tree", no_argument, NULL, 't'},
        {"detach", no_argument, NULL, 'd'},
        {"no-args", no_argument, NULL, 'n'},
        {"quiet", no_argument, NULL, 'q'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };
    struct tracer_options opt = {.keep_args = true};
    const char *path = NULL;
    bool json = false, tree = false, quiet = false;
    int c;

    /* '+': stop at the first non-option, the rest belongs to the command. */
    while ((c = getopt_long(argc, argv, "+o:jtdnqhV", options, NULL)) != -1) {
        switch (c) {
        case 'o': path = optarg; break;
        case 'j': json = true; break;
        case 't': tree = true; break;
        case 'd': opt.stop_with_root = true; break;
        case 'n': opt.keep_args = false; break;
        case 'q': quiet = true; break;
        case 'h': fputs(usage, stdout); return 0;
        case 'V': puts("proctape " VERSION); return 0;
        default:
            fputs("Try 'proctape --help'.\n", stderr);
            return EXIT_PROCTAPE;
        }
    }
    if (optind == argc) {
        fputs(usage, stderr);
        return EXIT_PROCTAPE;
    }
    if (path && strlen(path) > 5 && !strcmp(path + strlen(path) - 5, ".json"))
        json = true;
    if (!path && (!tree || json))
        path = json ? "proctape.json" : "proctape.html";

    int fd = -1;
    bool created = false;
    if (path && (fd = open_output(path, &created)) < 0) {
        fprintf(stderr, "proctape: cannot write %s: %s\n", path, strerror(errno));
        return EXIT_PROCTAPE;
    }

    struct trace trace = {0};
    int err = tracer_run(argv + optind, &opt, &trace);
    int status;
    if (err) {
        bool started = trace.proc_count > 0;
        fprintf(stderr, "proctape: %s %s: %s\n",
                started ? "cannot run" : "cannot trace", argv[optind],
                strerror(err));
        if (created)
            unlink(path);
        if (fd >= 0)
            close(fd);
        status = !started ? EXIT_PROCTAPE : err == ENOENT ? 127 : 126;
    } else {
        status = trace_exit_code(&trace);
        if (tree)
            report_tree(stderr, &trace);
        if (path && !write_output(fd, json, &trace)) {
            fprintf(stderr, "proctape: cannot write %s: %s\n", path,
                    strerror(errno));
            status = EXIT_PROCTAPE;
        } else if (!quiet) {
            print_summary(&trace, path && strcmp(path, "-") ? path : NULL);
        }
    }
    trace_free(&trace);
    return status;
}
