#include "report.h"
#include "util.h"

#include <inttypes.h>
#include <string.h>
#include <sys/wait.h>

/*
 * Length of the valid UTF-8 sequence at s, 0 if it is not one. Command lines
 * are arbitrary bytes, JSON is not.
 */
static size_t utf8_len(const unsigned char *s)
{
    size_t n;
    unsigned min, code;
    if (s[0] < 0x80)
        return 1;
    if ((s[0] & 0xe0) == 0xc0)
        n = 2, min = 0x80, code = s[0] & 0x1f;
    else if ((s[0] & 0xf0) == 0xe0)
        n = 3, min = 0x800, code = s[0] & 0x0f;
    else if ((s[0] & 0xf8) == 0xf0)
        n = 4, min = 0x10000, code = s[0] & 0x07;
    else
        return 0;
    for (size_t i = 1; i < n; i++) {
        if ((s[i] & 0xc0) != 0x80)
            return 0;
        code = code << 6 | (s[i] & 0x3f);
    }
    if (code < min || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff))
        return 0;
    return n;
}

static void put_string(FILE *out, const char *str)
{
    if (!str) {
        fputs("null", out);
        return;
    }
    putc('"', out);
    for (const unsigned char *s = (const unsigned char *)str; *s;) {
        size_t n = utf8_len(s);
        if (n == 0) {
            fputs("\\ufffd", out);
            s++;
        } else if (n > 1) {
            fwrite(s, 1, n, out);
            s += n;
        } else {
            /* '<' is escaped so that "</script>" cannot end the HTML block. */
            if (*s == '"' || *s == '\\')
                fprintf(out, "\\%c", *s);
            else if (*s < 0x20 || *s == '<' || *s == 0x7f)
                fprintf(out, "\\u%04x", *s);
            else
                putc(*s, out);
            s++;
        }
    }
    putc('"', out);
}

/* A time or a counter; negative means "unknown" or "not yet" and is null. */
static void put_number(FILE *out, int64_t n)
{
    if (n < 0)
        fputs("null", out);
    else
        fprintf(out, "%" PRId64, n);
}

static void put_image(FILE *out, const struct image *im)
{
    fprintf(out, "{\"t\":%" PRId64 ",\"argv\":[", im->time);
    for (size_t i = 0; i < im->argc; i++) {
        if (i)
            putc(',', out);
        put_string(out, im->argv[i]);
    }
    fputs("],\"exe\":", out);
    put_string(out, im->exe);
    fputs(",\"cwd\":", out);
    put_string(out, im->cwd);
    fprintf(out, ",\"truncated\":%s}", im->truncated ? "true" : "false");
}

static void put_proc(FILE *out, const struct proc *p)
{
    static const char *const births[] = {"root", "fork", "vfork", "clone"};
    char name[16];

    fprintf(out, "{\"pid\":%d,\"parent\":", (int)p->pid);
    put_number(out, p->parent == NO_PARENT ? -1 : (int64_t)p->parent);
    fprintf(out, ",\"birth\":\"%s\",\"start\":%" PRId64 ",\"end\":",
            births[p->birth], p->start);
    put_number(out, p->end);

    bool exited = p->end != STILL_RUNNING && WIFEXITED(p->wait_status);
    bool killed = p->end != STILL_RUNNING && WIFSIGNALED(p->wait_status);
    fputs(",\"exit\":", out);
    put_number(out, exited ? WEXITSTATUS(p->wait_status) : -1);
    fputs(",\"killed_by\":", out);
    put_string(out, killed ? signal_name(WTERMSIG(p->wait_status), name,
                                         sizeof name)
                           : NULL);
    fprintf(out, ",\"core\":%s",
            killed && WCOREDUMP(p->wait_status) ? "true" : "false");
    fputs(",\"cpu\":", out);
    put_number(out, p->cpu_ns);
    fputs(",\"rss_kb\":", out);
    put_number(out, p->peak_rss_kb);

    fputs(",\"execs\":[", out);
    for (size_t i = 0; i < p->image_count; i++) {
        if (i)
            putc(',', out);
        put_image(out, &p->images[i]);
    }
    fputs("],\"signals\":[", out);
    for (size_t i = 0; i < p->signal_count; i++) {
        const struct signal_event *ev = &p->signals[i];
        fprintf(out, "%s{\"t\":%" PRId64 ",\"sig\":\"%s\",\"from\":",
                i ? "," : "", ev->time, signal_name(ev->sig, name, sizeof name));
        put_number(out, ev->sender > 0 ? ev->sender : -1);
        putc('}', out);
    }
    fprintf(out, "],\"signals_dropped\":%zu,\"pauses\":[", p->signals_dropped);
    for (size_t i = 0; i < p->pause_count; i++) {
        fprintf(out, "%s{\"from\":%" PRId64 ",\"to\":", i ? "," : "",
                p->pauses[i].from);
        put_number(out, p->pauses[i].to);
        putc('}', out);
    }
    fputs("],\"threads\":[", out);
    for (size_t i = 0; i < p->thread_count; i++) {
        const struct thread *th = &p->threads[i];
        fprintf(out, "%s{\"tid\":%d,\"start\":%" PRId64 ",\"end\":",
                i ? "," : "", (int)th->tid, th->start);
        put_number(out, th->end);
        fputs(",\"name\":", out);
        put_string(out, th->name);
        putc('}', out);
    }
    fputs("]}", out);
}

void report_json(FILE *out, const struct trace *t)
{
    fputs("{\"format\":1,\"command\":[", out);
    for (size_t i = 0; i < t->command_len; i++) {
        if (i)
            putc(',', out);
        put_string(out, t->command[i]);
    }
    fputs("],\"cwd\":", out);
    put_string(out, t->cwd);
    fprintf(out,
            ",\"started_at_ms\":%" PRId64 ",\"duration\":%" PRId64
            ",\"procs\":[\n",
            t->started_at_ms, t->duration);
    for (size_t i = 0; i < t->proc_count; i++) {
        if (i)
            fputs(",\n", out);
        put_proc(out, &t->procs[i]);
    }
    fputs("\n]}\n", out);
}
