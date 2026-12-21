/*
 * The ptrace event loop.
 *
 * The command is attached with PTRACE_SEIZE and every descendant is attached
 * by the kernel through the PTRACE_O_TRACE{FORK,VFORK,CLONE} options. Only
 * process lifecycle events stop the tracees; system calls run at full speed.
 */
#include "tracer.h"
#include "procfs.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* A program driven by a fast timer can receive millions of signals. */
#define MAX_SIGNALS_PER_PROC 2000

/* How many ptrace events to handle before looking at our own signals. */
#define EVENT_BATCH 256

#define MAIN_THREAD ((size_t)-1)

/* What a tid means. The newest task wins when the kernel reuses a number. */
struct task {
    pid_t tid; /* 0 marks an empty hash slot */
    size_t proc;
    size_t thread; /* index in proc->threads, or MAIN_THREAD */
    bool alive;
};

struct tracer {
    struct trace *trace;
    const struct tracer_options *opt;
    int64_t t0;
    struct task *tasks; /* open-addressing hash table keyed by tid */
    size_t task_count, task_cap;
    size_t alive;
    bool detaching;
};

/* ---- tid -> task table ------------------------------------------------ */

static struct task *task_slot(struct task *tasks, size_t cap, pid_t tid)
{
    size_t i = ((size_t)tid * 2654435761u) & (cap - 1);
    while (tasks[i].tid != 0 && tasks[i].tid != tid)
        i = (i + 1) & (cap - 1);
    return &tasks[i];
}

static struct task *task_find(struct tracer *tr, pid_t tid)
{
    if (tr->task_cap == 0)
        return NULL;
    struct task *t = task_slot(tr->tasks, tr->task_cap, tid);
    return t->tid ? t : NULL;
}

static struct task *task_set(struct tracer *tr, struct task value)
{
    if (tr->task_count * 2 >= tr->task_cap) {
        size_t cap = tr->task_cap ? tr->task_cap * 2 : 64;
        struct task *bigger = xrealloc(NULL, cap * sizeof *bigger);
        memset(bigger, 0, cap * sizeof *bigger);
        for (size_t i = 0; i < tr->task_cap; i++)
            if (tr->tasks[i].tid)
                *task_slot(bigger, cap, tr->tasks[i].tid) = tr->tasks[i];
        free(tr->tasks);
        tr->tasks = bigger;
        tr->task_cap = cap;
    }
    struct task *t = task_slot(tr->tasks, tr->task_cap, value.tid);
    if (t->tid == 0)
        tr->task_count++;
    *t = value;
    return t;
}

/* ---- recording -------------------------------------------------------- */

static int64_t elapsed(const struct tracer *tr)
{
    return now_ns() - tr->t0;
}

static struct task *add_proc(struct tracer *tr, pid_t pid, size_t parent)
{
    struct trace *t = tr->trace;
    struct proc *p = PUSH(t->procs, t->proc_count, t->proc_cap);
    p->pid = pid;
    p->parent = parent;
    p->birth = BIRTH_CLONE;
    p->start = elapsed(tr);
    p->end = STILL_RUNNING;
    p->cpu_ns = -1;
    p->peak_rss_kb = -1;
    tr->alive++;
    return task_set(tr, (struct task){pid, t->proc_count - 1, MAIN_THREAD, true});
}

static struct task *add_thread(struct tracer *tr, pid_t tid, size_t proc)
{
    struct proc *p = &tr->trace->procs[proc];
    struct thread *th = PUSH(p->threads, p->thread_count, p->thread_cap);
    th->tid = tid;
    th->start = elapsed(tr);
    th->end = STILL_RUNNING;
    tr->alive++;
    return task_set(tr, (struct task){tid, proc, p->thread_count - 1, true});
}

/*
 * First sight of a tid. `creator` is the process that created it when we know
 * it from a fork event, NO_PARENT when the child showed up on its own first.
 */
static struct task *add_task(struct tracer *tr, pid_t tid, size_t creator)
{
    pid_t tgid = tid, ppid = 0;
    procfs_ids(tid, &tgid, &ppid);
    if (tgid != tid) {
        struct task *leader = task_find(tr, tgid);
        if (leader)
            return add_thread(tr, tid, leader->proc);
    }
    if (creator == NO_PARENT) {
        struct task *parent = task_find(tr, ppid);
        creator = parent ? parent->proc : 0;
    }
    return add_proc(tr, tid, creator);
}

static void end_task(struct tracer *tr, struct task *task, int wait_status)
{
    struct proc *p = &tr->trace->procs[task->proc];
    int64_t now = elapsed(tr);
    if (task->thread != MAIN_THREAD) {
        p->threads[task->thread].end = now;
    } else {
        p->end = now;
        p->wait_status = wait_status;
        if (p->pause_count && p->pauses[p->pause_count - 1].to == STILL_RUNNING)
            p->pauses[p->pause_count - 1].to = now;
    }
    task->alive = false;
    tr->alive--;
}

static void on_new_child(struct tracer *tr, pid_t creator_tid, enum birth birth)
{
    unsigned long msg;
    if (ptrace(PTRACE_GETEVENTMSG, creator_tid, 0, &msg) != 0)
        return;
    pid_t tid = (pid_t)msg;
    size_t creator = task_find(tr, creator_tid)->proc;

    /*
     * The child may have reported its first stop, or even have exited, before
     * we got the creator's event. Then the record exists and only needs the
     * right parent. Otherwise a known tid is an old one being reused.
     */
    struct task *task = task_find(tr, tid);
    bool seen = task && (task->thread != MAIN_THREAD
                             ? task->alive
                             : !tr->trace->procs[task->proc].birth_confirmed);
    if (!seen)
        task = add_task(tr, tid, creator);
    if (task->thread == MAIN_THREAD) {
        struct proc *p = &tr->trace->procs[task->proc];
        p->parent = creator;
        p->birth = birth;
        p->birth_confirmed = true;
    }
}

static void on_exec(struct tracer *tr, struct task *task)
{
    /* exec from a secondary thread: that thread takes over the main tid. */
    unsigned long msg;
    pid_t pid = task->tid;
    if (ptrace(PTRACE_GETEVENTMSG, pid, 0, &msg) == 0 && (pid_t)msg != pid) {
        struct task *old = task_find(tr, (pid_t)msg);
        if (old && old->alive)
            end_task(tr, old, 0);
    }
    struct proc *p = &tr->trace->procs[task->proc];
    struct image *im = PUSH(p->images, p->image_count, p->image_cap);
    im->time = elapsed(tr);
    procfs_image(pid, im, tr->opt->keep_args);
}

/* Last look at a task that is about to die: its /proc entry is still full. */
static void on_exiting(struct tracer *tr, struct task *task)
{
    struct proc *p = &tr->trace->procs[task->proc];
    int64_t cpu = procfs_cpu_ns(p->pid);
    if (cpu > p->cpu_ns)
        p->cpu_ns = cpu;
    long rss = procfs_peak_rss_kb(task->tid);
    if (rss > p->peak_rss_kb)
        p->peak_rss_kb = rss;
    if (task->thread != MAIN_THREAD)
        procfs_thread_name(task->tid, p->threads[task->thread].name);
}

static void on_signal(struct tracer *tr, struct task *task, int sig)
{
    struct proc *p = &tr->trace->procs[task->proc];
    if (p->signal_count == MAX_SIGNALS_PER_PROC) {
        p->signals_dropped++;
        return;
    }
    siginfo_t info = {0};
    struct signal_event *ev = PUSH(p->signals, p->signal_count, p->signal_cap);
    ev->time = elapsed(tr);
    ev->sig = sig;
    if (ptrace(PTRACE_GETSIGINFO, task->tid, 0, &info) == 0 &&
        (info.si_code == SI_USER || info.si_code == SI_TKILL ||
         info.si_code == SI_QUEUE || sig == SIGCHLD))
        ev->sender = info.si_pid;
}

static void on_pause(struct tracer *tr, struct task *task)
{
    struct proc *p = &tr->trace->procs[task->proc];
    if (task->thread != MAIN_THREAD ||
        (p->pause_count && p->pauses[p->pause_count - 1].to == STILL_RUNNING))
        return;
    struct pause *pause = PUSH(p->pauses, p->pause_count, p->pause_cap);
    pause->from = elapsed(tr);
    pause->to = STILL_RUNNING;
}

static void on_resume(struct tracer *tr, struct task *task)
{
    struct proc *p = &tr->trace->procs[task->proc];
    if (task->thread == MAIN_THREAD && p->pause_count &&
        p->pauses[p->pause_count - 1].to == STILL_RUNNING)
        p->pauses[p->pause_count - 1].to = elapsed(tr);
}

/* ---- event loop ------------------------------------------------------- */

static bool is_stop_signal(int sig)
{
    return sig == SIGSTOP || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU;
}

/* Handle one waitpid result and let the tracee go on. */
static void handle_status(struct tracer *tr, pid_t tid, int status)
{
    struct task *task = task_find(tr, tid);
    if (!task || !task->alive)
        task = add_task(tr, tid, NO_PARENT);

    if (WIFEXITED(status) || WIFSIGNALED(status)) {
        end_task(tr, task, status);
        return;
    }

    int sig = WSTOPSIG(status);
    int event = status >> 16;
    int deliver = 0;
    int resume = PTRACE_CONT;

    switch (event) {
    case PTRACE_EVENT_FORK:
        on_new_child(tr, tid, BIRTH_FORK);
        break;
    case PTRACE_EVENT_VFORK:
        on_new_child(tr, tid, BIRTH_VFORK);
        break;
    case PTRACE_EVENT_CLONE:
        on_new_child(tr, tid, BIRTH_CLONE);
        break;
    case PTRACE_EVENT_EXEC:
        on_exec(tr, task);
        break;
    case PTRACE_EVENT_EXIT:
        on_exiting(tr, task);
        break;
    case PTRACE_EVENT_STOP:
        if (is_stop_signal(sig)) {
            /* Group-stop: LISTEN keeps it stopped yet lets SIGCONT wake it. */
            on_pause(tr, task);
            resume = PTRACE_LISTEN;
        } else {
            on_resume(tr, task);
        }
        break;
    case 0:
        on_signal(tr, task, sig);
        deliver = sig;
        break;
    }

    /* These fail with ESRCH if the task was just killed; its exit follows. */
    if (tr->detaching) {
        /* `task` may be stale: on_new_child can move the table. */
        task = task_find(tr, tid);
        if (ptrace(PTRACE_DETACH, tid, 0, (long)deliver) == 0) {
            task->alive = false;
            tr->alive--;
        }
    } else {
        ptrace(resume, tid, 0, (long)deliver);
    }
}

/* Ask every live tracee to stop; handle_status then detaches it. */
static void begin_detach(struct tracer *tr)
{
    if (tr->detaching)
        return;
    tr->detaching = true;
    for (size_t i = 0; i < tr->task_cap; i++)
        if (tr->tasks[i].tid && tr->tasks[i].alive)
            ptrace(PTRACE_INTERRUPT, tr->tasks[i].tid, 0, 0);
}

/*
 * A signal sent to proctape itself. While the command runs it is passed on,
 * unless it came from the terminal, which has already signalled the command's
 * process group. Once the command is gone it means "stop recording".
 */
static void on_own_signal(struct tracer *tr, const siginfo_t *info)
{
    const struct proc *root = &tr->trace->procs[0];
    if (root->end != STILL_RUNNING)
        begin_detach(tr);
    else if (info->si_code != SI_KERNEL)
        kill(root->pid, info->si_signo);
}

static void event_loop(struct tracer *tr, const sigset_t *own_signals)
{
    static const struct timespec no_wait = {0, 0};
    const struct proc *root;
    bool told_user = false;

    for (;;) {
        int status = 0, handled = 0;
        pid_t tid = 0;
        while (handled < EVENT_BATCH &&
               (tid = waitpid(-1, &status, __WALL | WNOHANG)) > 0) {
            handle_status(tr, tid, status);
            handled++;
        }
        if (tid < 0 || (tr->detaching && tr->alive == 0))
            return;

        root = &tr->trace->procs[0];
        if (tid == 0 && root->end != STILL_RUNNING && !tr->detaching) {
            if (tr->opt->stop_with_root) {
                begin_detach(tr);
            } else if (!told_user && isatty(STDERR_FILENO)) {
                told_user = true;
                fputs("proctape: the command has finished, background processes "
                      "are still running; press Ctrl+C to stop recording\n",
                      stderr);
            }
        }

        /*
         * Every tracee state change queues SIGCHLD, which is blocked, so
         * nothing is lost between waitpid and here.
         */
        siginfo_t info;
        int sig = tid > 0 ? sigtimedwait(own_signals, &info, &no_wait)
                          : sigwaitinfo(own_signals, &info);
        if (sig > 0 && sig != SIGCHLD)
            on_own_signal(tr, &info);
    }
}

/* ---- starting the command --------------------------------------------- */

/* Signal state the command must inherit as if proctape were not there. */
struct inherited {
    sigset_t mask;
    void (*on_child)(int);
    void (*on_ttou)(int);
};

static _Noreturn void run_child(char **argv, int go, int fail,
                                const struct inherited *old)
{
    char c;
    while (read(go, &c, 1) < 0 && errno == EINTR)
        ;
    signal(SIGCHLD, old->on_child);
    signal(SIGTTOU, old->on_ttou);
    sigprocmask(SIG_SETMASK, &old->mask, NULL);
    execvp(argv[0], argv);
    int err = errno;
    if (write(fail, &err, sizeof err) < 0)
        _exit(126);
    _exit(127);
}

int tracer_run(char **argv, const struct tracer_options *opt, struct trace *out)
{
    struct tracer tr = {.trace = out, .opt = opt};
    int go[2], fail[2], err = 0;
    struct inherited old;
    sigset_t own;

    if (pipe2(go, O_CLOEXEC) != 0)
        return errno;
    if (pipe2(fail, O_CLOEXEC) != 0) {
        err = errno;
        close(go[0]);
        close(go[1]);
        return err;
    }

    sigemptyset(&own);
    sigaddset(&own, SIGCHLD);
    sigaddset(&own, SIGINT);
    sigaddset(&own, SIGQUIT);
    sigaddset(&own, SIGTERM);
    sigaddset(&own, SIGHUP);
    sigprocmask(SIG_BLOCK, &own, &old.mask);
    /* An inherited SIG_IGN would make the kernel drop SIGCHLD. */
    old.on_child = signal(SIGCHLD, SIG_DFL);
    /* The command may take the terminal; our last message must not stop us. */
    old.on_ttou = signal(SIGTTOU, SIG_IGN);

    pid_t pid = fork();
    if (pid == 0) {
        close(go[1]);
        run_child(argv, go[0], fail[1], &old);
    }
    close(go[0]);
    close(fail[1]);

    const long options = PTRACE_O_TRACEFORK | PTRACE_O_TRACEVFORK |
                         PTRACE_O_TRACECLONE | PTRACE_O_TRACEEXEC |
                         PTRACE_O_TRACEEXIT;
    if (pid < 0 || ptrace(PTRACE_SEIZE, pid, 0, options) != 0) {
        err = errno;
        if (pid > 0) {
            kill(pid, SIGKILL);
            waitpid(pid, NULL, 0);
        }
        close(go[1]);
        close(fail[0]);
        sigprocmask(SIG_SETMASK, &old.mask, NULL);
        return err;
    }

    struct timespec wall;
    clock_gettime(CLOCK_REALTIME, &wall);
    out->command = argv;
    out->command_len = 1;
    while (opt->keep_args && argv[out->command_len])
        out->command_len++;
    out->cwd = getcwd(NULL, 0);
    out->started_at_ms = (int64_t)wall.tv_sec * 1000 + wall.tv_nsec / 1000000;
    tr.t0 = now_ns();
    add_proc(&tr, pid, NO_PARENT);
    out->procs[0].birth = BIRTH_ROOT;
    out->procs[0].birth_confirmed = true;

    close(go[1]); /* EOF lets the child exec */
    event_loop(&tr, &own);
    out->duration = elapsed(&tr);

    /* The pipe closes on a successful exec, so data means exec failed. */
    if (read(fail[0], &err, sizeof err) != (ssize_t)sizeof err)
        err = 0;
    close(fail[0]);
    free(tr.tasks);
    sigprocmask(SIG_SETMASK, &old.mask, NULL);
    return err;
}
