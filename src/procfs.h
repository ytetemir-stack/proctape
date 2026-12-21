/* Facts about a live (usually ptrace-stopped) process, read from /proc. */
#ifndef PROCTAPE_PROCFS_H
#define PROCTAPE_PROCFS_H

#include "trace.h"

/* Tgid and PPid of a task. Returns false if the task is already gone. */
bool procfs_ids(pid_t tid, pid_t *tgid, pid_t *ppid);

/* Fill argv, exe and cwd. With keep_args false only argv[0] is stored. */
void procfs_image(pid_t pid, struct image *out, bool keep_args);

/* Peak resident memory in KiB, -1 if unknown. */
long procfs_peak_rss_kb(pid_t pid);

/* CPU time used by all threads of a process, -1 if unknown. */
int64_t procfs_cpu_ns(pid_t pid);

/* Thread name (comm), at most 15 characters. */
void procfs_thread_name(pid_t tid, char out[16]);

#endif
