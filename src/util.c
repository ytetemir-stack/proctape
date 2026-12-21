#include "util.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void *xrealloc(void *ptr, size_t size)
{
    void *p = realloc(ptr, size ? size : 1);
    if (!p) {
        fputs("proctape: out of memory\n", stderr);
        exit(125);
    }
    return p;
}

char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    return memcpy(xrealloc(NULL, n), s, n);
}

void *grow(void *items, size_t len, size_t *cap, size_t item_size)
{
    if (len == *cap) {
        *cap = *cap ? *cap * 2 : 4;
        items = xrealloc(items, *cap * item_size);
    }
    memset((char *)items + len * item_size, 0, item_size);
    return items;
}

int64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

char *format_duration(int64_t ns, char *buf, size_t size)
{
    double v = (double)ns;
    if (ns >= 60 * (int64_t)1000000000)
        snprintf(buf, size, "%dm %04.1fs", (int)(v / 60e9),
                 v / 1e9 - 60.0 * (int)(v / 60e9));
    else if (ns >= 1000000000)
        snprintf(buf, size, "%.2f s", v / 1e9);
    else if (ns >= 1000000)
        snprintf(buf, size, "%.1f ms", v / 1e6);
    else
        snprintf(buf, size, "%.0f us", v / 1e3);
    return buf;
}

char *signal_name(int sig, char *buf, size_t size)
{
    static const struct {
        int num;
        const char *name;
    } names[] = {
        {SIGHUP, "HUP"},   {SIGINT, "INT"},       {SIGQUIT, "QUIT"},
        {SIGILL, "ILL"},   {SIGTRAP, "TRAP"},     {SIGABRT, "ABRT"},
        {SIGBUS, "BUS"},   {SIGFPE, "FPE"},       {SIGKILL, "KILL"},
        {SIGUSR1, "USR1"}, {SIGSEGV, "SEGV"},     {SIGUSR2, "USR2"},
        {SIGPIPE, "PIPE"}, {SIGALRM, "ALRM"},     {SIGTERM, "TERM"},
        {SIGCHLD, "CHLD"}, {SIGCONT, "CONT"},     {SIGSTOP, "STOP"},
        {SIGTSTP, "TSTP"}, {SIGTTIN, "TTIN"},     {SIGTTOU, "TTOU"},
        {SIGURG, "URG"},   {SIGXCPU, "XCPU"},     {SIGXFSZ, "XFSZ"},
        {SIGPROF, "PROF"}, {SIGVTALRM, "VTALRM"}, {SIGWINCH, "WINCH"},
        {SIGIO, "IO"},     {SIGPWR, "PWR"},       {SIGSYS, "SYS"},
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (names[i].num == sig) {
            snprintf(buf, size, "SIG%s", names[i].name);
            return buf;
        }
    }
    snprintf(buf, size, "SIG%d", sig);
    return buf;
}
