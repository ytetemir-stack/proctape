#include "report.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

#define MAX_COMMAND 72 /* columns of command line to show */

/* Print the command on one line: control characters could garble a terminal. */
static void put_command(FILE *out, const struct image *im)
{
    size_t used = 0;
    for (size_t i = 0; i < im->argc; i++) {
        if (i && used < MAX_COMMAND) {
            putc(' ', out);
            used++;
        }
        for (const unsigned char *s = (const unsigned char *)im->argv[i]; *s;
             s++) {
            /* Never cut inside a UTF-8 character. */
            bool continuation = (*s & 0xc0) == 0x80;
            if (used >= MAX_COMMAND && !continuation) {
                fputs("...", out);
                return;
            }
            putc(*s < 0x20 || *s == 0x7f ? ' ' : *s, out);
            used += !continuation;
        }
    }
}

struct tree {
    FILE *out;
    const struct trace *trace;
    size_t *first_child, *next_sibling; /* NO_PARENT ends a list */
};

static void put_line(const struct tree *tree, const struct proc *p)
{
    FILE *out = tree->out;
    char buf[32];
    int64_t end = p->end == STILL_RUNNING ? tree->trace->duration : p->end;
    const struct image *im = trace_image_at(tree->trace, p, end);

    if (p->image_count == 0)
        fputs("(fork) ", out);
    if (im)
        put_command(out, im);
    fprintf(out, "  [%d] %s", (int)p->pid,
            format_duration(end - p->start, buf, sizeof buf));
    if (p->end == STILL_RUNNING)
        fputs(", still running", out);
    else if (WIFSIGNALED(p->wait_status))
        fprintf(out, ", killed by %s",
                signal_name(WTERMSIG(p->wait_status), buf, sizeof buf));
    else if (WEXITSTATUS(p->wait_status) != 0)
        fprintf(out, ", exit %d", WEXITSTATUS(p->wait_status));
    if (p->thread_count)
        fprintf(out, ", %zu threads", p->thread_count + 1);
    putc('\n', out);
}

/*
 * Depth-first without recursion: a fork chain can be thousands deep. The
 * indentation of a node is rebuilt from its ancestors.
 */
static void put_indent(const struct tree *tree, size_t i, size_t *path)
{
    const struct proc *procs = tree->trace->procs;
    size_t depth = 0;
    for (size_t a = i; procs[a].parent != NO_PARENT; a = procs[a].parent)
        path[depth++] = a;
    while (depth-- > 0) {
        bool last = tree->next_sibling[path[depth]] == NO_PARENT;
        if (depth == 0)
            fputs(last ? "`-- " : "|-- ", tree->out);
        else
            fputs(last ? "    " : "|   ", tree->out);
    }
}

void report_tree(FILE *out, const struct trace *t)
{
    size_t n = t->proc_count;
    size_t *links = xrealloc(NULL, 4 * n * sizeof *links);
    size_t *last_child = links + 2 * n, *path = links + 3 * n;
    struct tree tree = {out, t, links, links + n};

    for (size_t i = 0; i < 3 * n; i++)
        links[i] = NO_PARENT;
    for (size_t i = 1; i < n; i++) {
        size_t parent = t->procs[i].parent;
        if (last_child[parent] == NO_PARENT)
            tree.first_child[parent] = i;
        else
            tree.next_sibling[last_child[parent]] = i;
        last_child[parent] = i;
    }

    size_t i = 0;
    while (i != NO_PARENT) {
        put_indent(&tree, i, path);
        put_line(&tree, &t->procs[i]);
        if (tree.first_child[i] != NO_PARENT) {
            i = tree.first_child[i];
            continue;
        }
        while (i != NO_PARENT && tree.next_sibling[i] == NO_PARENT)
            i = t->procs[i].parent;
        if (i != NO_PARENT)
            i = tree.next_sibling[i];
    }
    free(links);
}
