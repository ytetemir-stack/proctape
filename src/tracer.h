#ifndef PROCTAPE_TRACER_H
#define PROCTAPE_TRACER_H

#include "trace.h"

struct tracer_options {
    bool keep_args;      /* store full command lines, not only argv[0] */
    bool stop_with_root; /* stop recording when the command itself exits */
};

/*
 * Run argv and record it and all its descendants into *out.
 * Returns 0, or the errno that prevented the command from being started.
 */
int tracer_run(char **argv, const struct tracer_options *opt, struct trace *out);

#endif
