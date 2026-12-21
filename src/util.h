#ifndef PROCTAPE_UTIL_H
#define PROCTAPE_UTIL_H

#include <stddef.h>
#include <stdint.h>

/* Allocation helpers: they never return NULL, the process exits instead. */
void *xrealloc(void *ptr, size_t size);
char *xstrdup(const char *s);

/*
 * Make room for one more element in a growable array and return a pointer to
 * it, zeroed. `items`, `len` and `cap` are the usual three fields.
 */
#define PUSH(items, len, cap) \
    ((items) = grow((items), (len), &(cap), sizeof *(items)), &(items)[(len)++])
void *grow(void *items, size_t len, size_t *cap, size_t item_size);

/* CLOCK_MONOTONIC in nanoseconds. */
int64_t now_ns(void);

/* "1.24 s", "38.1 ms", "512 us". Returns buf. */
char *format_duration(int64_t ns, char *buf, size_t size);

/* "SIGTERM", or "SIG<n>" when the number has no name. Returns buf. */
char *signal_name(int sig, char *buf, size_t size);

#endif
