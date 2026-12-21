#include "procfs.h"
#include "util.h"

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Longest command line kept per exec. Linker calls can reach megabytes. */
#define MAX_CMDLINE (32 * 1024)

/* Read at most size - 1 bytes and NUL-terminate. Returns -1 on failure. */
static ssize_t read_proc(pid_t pid, const char *file, char *buf, size_t size)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/%s", (int)pid, file);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t len = 0;
    while (len < size - 1) {
        ssize_t n = read(fd, buf + len, size - 1 - len);
        if (n <= 0)
            break;
        len += (size_t)n;
    }
    close(fd);
    buf[len] = '\0';
    return (ssize_t)len;
}

static char *read_proc_link(pid_t pid, const char *file)
{
    char path[64], target[PATH_MAX];
    snprintf(path, sizeof path, "/proc/%d/%s", (int)pid, file);
    ssize_t n = readlink(path, target, sizeof target - 1);
    if (n < 0)
        return NULL;
    target[n] = '\0';
    return xstrdup(target);
}

/* Value of a "Key:\t123" line in /proc/<pid>/status, -1 if absent. */
static long status_field(const char *status, const char *key)
{
    size_t n = strlen(key);
    for (const char *line = status; line; line = strchr(line, '\n')) {
        if (*line == '\n')
            line++;
        if (strncmp(line, key, n) == 0 && line[n] == ':')
            return strtol(line + n + 1, NULL, 10);
    }
    return -1;
}

bool procfs_ids(pid_t tid, pid_t *tgid, pid_t *ppid)
{
    char status[4096];
    if (read_proc(tid, "status", status, sizeof status) <= 0)
        return false;
    *tgid = (pid_t)status_field(status, "Tgid");
    *ppid = (pid_t)status_field(status, "PPid");
    return *tgid > 0;
}

long procfs_peak_rss_kb(pid_t pid)
{
    char status[4096];
    if (read_proc(pid, "status", status, sizeof status) <= 0)
        return -1;
    return status_field(status, "VmHWM");
}

int64_t procfs_cpu_ns(pid_t pid)
{
    clockid_t clock;
    struct timespec ts;
    if (clock_getcpuclockid(pid, &clock) != 0 || clock_gettime(clock, &ts) != 0)
        return -1;
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

void procfs_thread_name(pid_t tid, char out[16])
{
    if (read_proc(tid, "comm", out, 16) < 0)
        out[0] = '\0';
    out[strcspn(out, "\n")] = '\0';
}

void procfs_image(pid_t pid, struct image *out, bool keep_args)
{
    out->exe = read_proc_link(pid, "exe");
    out->cwd = read_proc_link(pid, "cwd");

    char *buf = xrealloc(NULL, MAX_CMDLINE + 1);
    ssize_t len = read_proc(pid, "cmdline", buf, MAX_CMDLINE + 1);
    size_t cap = 0;
    /* Arguments are NUL-separated; a trailing piece without NUL was cut. */
    for (ssize_t pos = 0; pos < len;) {
        size_t n = strlen(buf + pos);
        *PUSH(out->argv, out->argc, cap) = xstrdup(buf + pos);
        pos += (ssize_t)n + 1;
        if (!keep_args)
            break;
    }
    out->truncated = keep_args && len == MAX_CMDLINE;
    free(buf);
}
