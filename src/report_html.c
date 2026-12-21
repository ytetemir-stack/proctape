#include "report.h"

#include <string.h>

extern const char viewer_html[], viewer_html_end[]; /* viewer.S */

void report_html(FILE *out, const struct trace *t)
{
    static const char marker[] = "__PROCTAPE_TRACE__";
    const char *data = strstr(viewer_html, marker);
    if (!data)
        return;
    const char *rest = data + sizeof marker - 1;
    fwrite(viewer_html, 1, (size_t)(data - viewer_html), out);
    report_json(out, t);
    fwrite(rest, 1, (size_t)(viewer_html_end - rest), out);
}
