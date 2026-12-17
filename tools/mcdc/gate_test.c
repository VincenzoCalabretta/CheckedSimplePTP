#include "gate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(int condition, const char *message)
{
    if (!condition) {
        (void)fprintf(stderr, "FAIL: %s\n", message);
        failures++;
    }
}

static int run(const char *json, const char *manifest)
{
    FILE *sink = tmpfile();
    int rc;

    if (sink == NULL) {
        return -2;
    }
    rc = mcdc_gate_check(json, strlen(json), manifest, sink);
    (void)fclose(sink);
    return rc;
}

static const char *entry(const char *name, unsigned branches_missed,
                         unsigned mcdc_missed, unsigned functions_missed,
                         unsigned regions_missed)
{
    static char buffers[4][1024];
    static unsigned next;
    char *b = buffers[next++ % 4u];

    (void)snprintf(b, 1024u,
                   "{\"filename\":\"%s\",\"summary\":{"
                   "\"functions\":{\"count\":3,\"covered\":%u,\"notcovered\":%u,\"percent\":0},"
                   "\"regions\":{\"count\":5,\"covered\":%u,\"notcovered\":%u,\"percent\":0},"
                   "\"lines\":{\"count\":5,\"covered\":5,\"notcovered\":0,\"percent\":0},"
                   "\"branches\":{\"count\":4,\"covered\":%u,\"notcovered\":%u,\"percent\":0},"
                   "\"mcdc\":{\"count\":2,\"covered\":%u,\"notcovered\":%u,\"percent\":0}}}",
                   name, 3u - functions_missed, functions_missed, 5u - regions_missed,
                   regions_missed, 4u - branches_missed, branches_missed,
                   2u - mcdc_missed, mcdc_missed);
    return b;
}

static void build(char *dst, size_t cap, const char *files)
{
    (void)snprintf(dst, cap, "{\"data\":[{\"files\":[%s],\"totals\":{}}],\"type\":\"x\"}", files);
}

int main(void)
{
    static char json[8192];
    char files[4096];

    (void)snprintf(files, sizeof(files), "%s,%s",
                   entry("src/a.c", 0u, 0u, 0u, 0u), entry("src/b.c", 0u, 0u, 0u, 0u));
    build(json, sizeof(json), files);
    check(run(json, "src/a.c\nsrc/b.c\n") == 0, "complete files pass");

    (void)snprintf(files, sizeof(files), "%s,%s",
                   entry("src/a.c", 1u, 0u, 0u, 0u), entry("src/b.c", 0u, 0u, 0u, 0u));
    build(json, sizeof(json), files);
    check(run(json, "src/a.c\nsrc/b.c\n") == 1, "missed branch fails");

    (void)snprintf(files, sizeof(files), "%s,%s",
                   entry("src/a.c", 0u, 0u, 0u, 0u), entry("src/b.c", 0u, 1u, 0u, 0u));
    build(json, sizeof(json), files);
    check(run(json, "src/a.c\nsrc/b.c\n") == 1, "missed MC/DC vector fails");

    (void)snprintf(files, sizeof(files), "%s,%s",
                   entry("src/a.c", 0u, 0u, 1u, 0u), entry("src/b.c", 0u, 0u, 0u, 0u));
    build(json, sizeof(json), files);
    check(run(json, "src/a.c\nsrc/b.c\n") == 1, "missed function fails");

    (void)snprintf(files, sizeof(files), "%s,%s",
                   entry("src/a.c", 0u, 0u, 0u, 1u), entry("src/b.c", 0u, 0u, 0u, 0u));
    build(json, sizeof(json), files);
    check(run(json, "src/a.c\nsrc/b.c\n") == 1, "missed region fails");

    (void)snprintf(files, sizeof(files), "%s", entry("src/a.c", 0u, 0u, 0u, 0u));
    build(json, sizeof(json), files);
    check(run(json, "src/a.c\nsrc/b.c\n") == 1, "missing file fails");

    (void)snprintf(files, sizeof(files), "%s,%s",
                   entry("src/a.c", 0u, 0u, 0u, 0u), entry("src/a.c", 0u, 0u, 0u, 0u));
    build(json, sizeof(json), files);
    check(run(json, "src/a.c\n") == 1, "duplicate file entry fails");

    /* llvm-cov omits "notcovered" for functions; derive it from count-covered. */
    const char *no_notcovered =
        "{\"data\":[{\"files\":[{\"filename\":\"src/a.c\",\"summary\":{"
        "\"functions\":{\"count\":3,\"covered\":2,\"percent\":66.6},"
        "\"regions\":{\"count\":1,\"covered\":1,\"notcovered\":0},"
        "\"branches\":{\"count\":1,\"covered\":1,\"notcovered\":0},"
        "\"mcdc\":{\"count\":1,\"covered\":1,\"notcovered\":0}}}],\"totals\":{}}]}";
    check(run(no_notcovered, "src/a.c\n") == 1, "missed function without notcovered field fails");
    const char *all_functions =
        "{\"data\":[{\"files\":[{\"filename\":\"src/a.c\",\"summary\":{"
        "\"functions\":{\"count\":3,\"covered\":3,\"percent\":100},"
        "\"regions\":{\"count\":1,\"covered\":1,\"notcovered\":0},"
        "\"branches\":{\"count\":1,\"covered\":1,\"notcovered\":0},"
        "\"mcdc\":{\"count\":1,\"covered\":1,\"notcovered\":0}}}],\"totals\":{}}]}";
    check(run(all_functions, "src/a.c\n") == 0, "complete functions without notcovered field pass");
    const char *missed_line =
        "{\"data\":[{\"files\":[{\"filename\":\"src/a.c\",\"summary\":{"
        "\"functions\":{\"count\":1,\"covered\":1,\"percent\":100},"
        "\"regions\":{\"count\":1,\"covered\":1,\"notcovered\":0},"
        "\"lines\":{\"count\":2,\"covered\":1,\"notcovered\":1,\"percent\":50},"
        "\"branches\":{\"count\":1,\"covered\":1,\"notcovered\":0},"
        "\"mcdc\":{\"count\":1,\"covered\":1,\"notcovered\":0}}}],\"totals\":{}}]}";
    check(run(missed_line, "src/a.c\n") == 1, "missed line fails");

    check(run("{", "src/a.c\n") == -1, "malformed JSON fails");

    if (failures != 0) {
        (void)fprintf(stderr, "%d gate tests failed\n", failures);
        return 1;
    }
    (void)printf("mcdc gate tests passed\n");
    return 0;
}
