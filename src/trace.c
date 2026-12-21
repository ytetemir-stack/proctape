#include "trace.h"

#include <stdlib.h>
#include <sys/wait.h>

void trace_free(struct trace *t)
{
    for (size_t i = 0; i < t->proc_count; i++) {
        struct proc *p = &t->procs[i];
        for (size_t j = 0; j < p->image_count; j++) {
            struct image *im = &p->images[j];
            for (size_t k = 0; k < im->argc; k++)
                free(im->argv[k]);
            free(im->argv);
            free(im->exe);
            free(im->cwd);
        }
        free(p->images);
        free(p->signals);
        free(p->pauses);
        free(p->threads);
    }
    free(t->procs);
    free(t->cwd);
}

const struct image *trace_image_at(const struct trace *t, const struct proc *p,
                                   int64_t time)
{
    for (;;) {
        for (size_t i = p->image_count; i-- > 0;)
            if (p->images[i].time <= time)
                return &p->images[i];
        if (p->parent == NO_PARENT)
            return NULL;
        /* Not exec'd yet: still a copy of whatever the parent was. */
        time = p->start;
        p = &t->procs[p->parent];
    }
}

int trace_exit_code(const struct trace *t)
{
    const struct proc *root = &t->procs[0];
    if (root->end == STILL_RUNNING)
        return 0;
    if (WIFSIGNALED(root->wait_status))
        return 128 + WTERMSIG(root->wait_status);
    return WEXITSTATUS(root->wait_status);
}
