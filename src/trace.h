/* The recording: everything the tracer learns, and what the reports read. */
#ifndef PROCTAPE_TRACE_H
#define PROCTAPE_TRACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* All times are nanoseconds since the start of the recording. */
#define STILL_RUNNING (-1)
#define NO_PARENT ((size_t)-1)

/* One successful execve: from `time` on the process runs this program. */
struct image {
    int64_t time;
    char **argv;
    size_t argc;
    bool truncated; /* argv was longer than we are willing to store */
    char *exe;      /* resolved path, NULL if unknown */
    char *cwd;      /* NULL if unknown */
};

struct signal_event {
    int64_t time;
    int sig;
    pid_t sender; /* 0 when the kernel sent it */
};

/* A job-control stop (Ctrl+Z, SIGSTOP, ...). */
struct pause {
    int64_t from, to; /* to == STILL_RUNNING while it is stopped */
};

/* A thread other than the main one. */
struct thread {
    pid_t tid;
    int64_t start, end;
    char name[16];
};

enum birth { BIRTH_ROOT, BIRTH_FORK, BIRTH_VFORK, BIRTH_CLONE };

struct proc {
    pid_t pid;
    size_t parent; /* index of the creator, NO_PARENT for the root */
    enum birth birth;
    bool birth_confirmed; /* the creator's fork event has been seen */
    int64_t start, end;
    int wait_status; /* valid once end != STILL_RUNNING */
    int64_t cpu_ns;  /* -1 if unknown */
    long peak_rss_kb; /* -1 if unknown */

    struct image *images;
    size_t image_count, image_cap;
    struct signal_event *signals;
    size_t signal_count, signal_cap;
    size_t signals_dropped;
    struct pause *pauses;
    size_t pause_count, pause_cap;
    struct thread *threads;
    size_t thread_count, thread_cap;
};

struct trace {
    char **command; /* as given by the user; borrowed, not freed */
    size_t command_len; /* 1 if arguments are not to be recorded */
    char *cwd;
    int64_t started_at_ms; /* wall clock, Unix time */
    int64_t duration;
    struct proc *procs; /* procs[0] is the command itself */
    size_t proc_count, proc_cap;
};

void trace_free(struct trace *t);

/* The program `p` was running at `time`, following forks up to the parent. */
const struct image *trace_image_at(const struct trace *t, const struct proc *p,
                                   int64_t time);

/* Exit code as a shell would report it: 128 + n for a fatal signal n. */
int trace_exit_code(const struct trace *t);

#endif
