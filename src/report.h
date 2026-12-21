#ifndef PROCTAPE_REPORT_H
#define PROCTAPE_REPORT_H

#include "trace.h"

#include <stdio.h>

/* The recording as JSON. The format is documented in docs/FORMAT.md. */
void report_json(FILE *out, const struct trace *t);

/* A self-contained HTML page: the viewer with the JSON inside. */
void report_html(FILE *out, const struct trace *t);

/* An indented process tree for the terminal. */
void report_tree(FILE *out, const struct trace *t);

#endif
