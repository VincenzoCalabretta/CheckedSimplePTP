#include "gate.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct parser {
    const char *s;
    size_t len;
    size_t pos;
};

struct metric {
    uint64_t count;
    uint64_t covered;
    uint64_t notcovered;
};

struct summary {
    struct metric functions;
    struct metric regions;
    struct metric lines;
    struct metric branches;
    struct metric mcdc;
};

struct file_entry {
    char name[512];
    struct summary summary;
    bool valid;
};

struct manifest {
    char **names;
    bool *seen;
    size_t count;
};

static void skip_ws(struct parser *p)
{
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            p->pos++;
        } else {
            break;
        }
    }
}

static int consume_char(struct parser *p, char expected)
{
    skip_ws(p);
    if (p->pos >= p->len || p->s[p->pos] != expected) {
        return -1;
    }
    p->pos++;
    return 0;
}

static int parse_string(struct parser *p, char *out, size_t cap)
{
    size_t used = 0;

    skip_ws(p);
    if (p->pos >= p->len || p->s[p->pos] != '"') {
        return -1;
    }
    p->pos++;
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->s[p->pos++];
        if (c == '"') {
            if (out != NULL && cap > 0u) {
                out[used < cap ? used : cap - 1u] = '\0';
            }
            return 0;
        }
        if (c == '\\') {
            if (p->pos >= p->len) {
                return -1;
            }
            char esc = p->s[p->pos++];
            if (esc == 'u') {
                for (unsigned i = 0; i < 4u; i++) {
                    if (p->pos >= p->len || p->s[p->pos] == '"') {
                        return -1;
                    }
                    p->pos++;
                }
                c = '?';
            } else {
                switch (esc) {
                case '"':
                case '\\':
                case '/':
                    c = (unsigned char)esc;
                    break;
                case 'b':
                    c = '\b';
                    break;
                case 'f':
                    c = '\f';
                    break;
                case 'n':
                    c = '\n';
                    break;
                case 'r':
                    c = '\r';
                    break;
                case 't':
                    c = '\t';
                    break;
                default:
                    return -1;
                }
            }
        }
        if (out != NULL && used + 1u < cap) {
            out[used++] = (char)c;
        }
    }
    return -1;
}

static int skip_value(struct parser *p);

static int skip_array(struct parser *p)
{
    if (consume_char(p, '[') != 0) {
        return -1;
    }
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == ']') {
        p->pos++;
        return 0;
    }
    for (;;) {
        if (skip_value(p) != 0) {
            return -1;
        }
        skip_ws(p);
        if (p->pos >= p->len) {
            return -1;
        }
        if (p->s[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->s[p->pos] == ']') {
            p->pos++;
            return 0;
        }
        return -1;
    }
}

static int skip_object(struct parser *p)
{
    if (consume_char(p, '{') != 0) {
        return -1;
    }
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == '}') {
        p->pos++;
        return 0;
    }
    for (;;) {
        if (parse_string(p, NULL, 0u) != 0 || consume_char(p, ':') != 0 ||
            skip_value(p) != 0) {
            return -1;
        }
        skip_ws(p);
        if (p->pos >= p->len) {
            return -1;
        }
        if (p->s[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->s[p->pos] == '}') {
            p->pos++;
            return 0;
        }
        return -1;
    }
}

static int skip_value(struct parser *p)
{
    skip_ws(p);
    if (p->pos >= p->len) {
        return -1;
    }
    switch (p->s[p->pos]) {
    case '"':
        return parse_string(p, NULL, 0u);
    case '{':
        return skip_object(p);
    case '[':
        return skip_array(p);
    default:
        break;
    }
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' ||
            c == 'E' || c == 't' || c == 'r' || c == 'u' || c == 'e' ||
            c == 'f' || c == 'a' || c == 'l' || c == 's' || c == 'n') {
            p->pos++;
        } else {
            break;
        }
    }
    return p->pos == 0u ? -1 : 0;
}

static int parse_u64(struct parser *p, uint64_t *value)
{
    uint64_t v = 0;
    bool any = false;

    skip_ws(p);
    while (p->pos < p->len && p->s[p->pos] >= '0' && p->s[p->pos] <= '9') {
        v = v * 10u + (uint64_t)(p->s[p->pos] - '0');
        p->pos++;
        any = true;
    }
    if (!any) {
        return -1;
    }
    *value = v;
    return 0;
}

static int parse_metric(struct parser *p, struct metric *metric)
{
    bool have_notcovered = false;
    uint64_t value = 0;

    if (consume_char(p, '{') != 0) {
        return -1;
    }
    memset(metric, 0, sizeof(*metric));
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == '}') {
        p->pos++;
        return 0;
    }
    for (;;) {
        char key[32];

        if (parse_string(p, key, sizeof(key)) != 0 || consume_char(p, ':') != 0) {
            return -1;
        }
        if (strcmp(key, "count") == 0) {
            if (parse_u64(p, &value) != 0) {
                return -1;
            }
            metric->count = value;
        } else if (strcmp(key, "covered") == 0) {
            if (parse_u64(p, &value) != 0) {
                return -1;
            }
            metric->covered = value;
        } else if (strcmp(key, "notcovered") == 0) {
            if (parse_u64(p, &value) != 0) {
                return -1;
            }
            metric->notcovered = value;
            have_notcovered = true;
        } else if (skip_value(p) != 0) {
            return -1;
        }
        skip_ws(p);
        if (p->pos >= p->len) {
            return -1;
        }
        if (p->s[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->s[p->pos] == '}') {
            p->pos++;
            if (!have_notcovered) {
                metric->notcovered =
                    metric->count >= metric->covered ? metric->count - metric->covered : 0u;
            }
            return 0;
        }
        return -1;
    }
}

static int parse_summary(struct parser *p, struct summary *summary)
{
    if (consume_char(p, '{') != 0) {
        return -1;
    }
    memset(summary, 0, sizeof(*summary));
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == '}') {
        p->pos++;
        return 0;
    }
    for (;;) {
        char key[32];

        if (parse_string(p, key, sizeof(key)) != 0 || consume_char(p, ':') != 0) {
            return -1;
        }
        if (strcmp(key, "functions") == 0) {
            if (parse_metric(p, &summary->functions) != 0) {
                return -1;
            }
        } else if (strcmp(key, "regions") == 0) {
            if (parse_metric(p, &summary->regions) != 0) {
                return -1;
            }
        } else if (strcmp(key, "lines") == 0) {
            if (parse_metric(p, &summary->lines) != 0) {
                return -1;
            }
        } else if (strcmp(key, "branches") == 0) {
            if (parse_metric(p, &summary->branches) != 0) {
                return -1;
            }
        } else if (strcmp(key, "mcdc") == 0) {
            if (parse_metric(p, &summary->mcdc) != 0) {
                return -1;
            }
        } else if (skip_value(p) != 0) {
            return -1;
        }
        skip_ws(p);
        if (p->pos >= p->len) {
            return -1;
        }
        if (p->s[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->s[p->pos] == '}') {
            p->pos++;
            return 0;
        }
        return -1;
    }
}

static int parse_file(struct parser *p, struct file_entry *entry)
{
    if (consume_char(p, '{') != 0) {
        return -1;
    }
    entry->name[0] = '\0';
    memset(&entry->summary, 0, sizeof(entry->summary));
    entry->valid = false;
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == '}') {
        p->pos++;
        return 0;
    }
    for (;;) {
        char key[32];

        if (parse_string(p, key, sizeof(key)) != 0 || consume_char(p, ':') != 0) {
            return -1;
        }
        if (strcmp(key, "filename") == 0) {
            if (parse_string(p, entry->name, sizeof(entry->name)) != 0) {
                return -1;
            }
        } else if (strcmp(key, "summary") == 0) {
            if (parse_summary(p, &entry->summary) != 0) {
                return -1;
            }
            entry->valid = true;
        } else if (skip_value(p) != 0) {
            return -1;
        }
        skip_ws(p);
        if (p->pos >= p->len) {
            return -1;
        }
        if (p->s[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->s[p->pos] == '}') {
            p->pos++;
            return 0;
        }
        return -1;
    }
}

static int manifest_load(const char *text, struct manifest *manifest)
{
    size_t lines = 1;

    for (const char *c = text; *c != '\0'; c++) {
        if (*c == '\n') {
            lines++;
        }
    }
    manifest->names = calloc(lines, sizeof(manifest->names[0]));
    manifest->seen = calloc(lines, sizeof(manifest->seen[0]));
    manifest->count = 0;
    if (manifest->names == NULL || manifest->seen == NULL) {
        free(manifest->names);
        free(manifest->seen);
        return -1;
    }
    const char *start = text;
    while (*start != '\0') {
        const char *end = strchr(start, '\n');
        size_t len = end != NULL ? (size_t)(end - start) : strlen(start);
        while (len > 0u && (start[len - 1u] == '\r' || start[len - 1u] == ' ')) {
            len--;
        }
        if (len > 0u && start[0] != '#') {
            char *name = malloc(len + 1u);
            if (name == NULL) {
                goto fail;
            }
            memcpy(name, start, len);
            name[len] = '\0';
            manifest->names[manifest->count++] = name;
        }
        if (end == NULL) {
            break;
        }
        start = end + 1;
    }
    return 0;
fail:
    for (size_t i = 0; i < manifest->count; i++) {
        free(manifest->names[i]);
    }
    free(manifest->names);
    free(manifest->seen);
    return -1;
}

static void manifest_free(struct manifest *manifest)
{
    for (size_t i = 0; i < manifest->count; i++) {
        free(manifest->names[i]);
    }
    free(manifest->names);
    free(manifest->seen);
}

static int entry_evaluate(const struct file_entry *entry, struct manifest *manifest,
                          FILE *report, bool *failed)
{
    for (size_t i = 0; i < manifest->count; i++) {
        if (strcmp(entry->name, manifest->names[i]) != 0) {
            continue;
        }
        if (manifest->seen[i]) {
            (void)fprintf(report, "duplicate coverage entry: %s\n", entry->name);
            *failed = true;
            return 0;
        }
        manifest->seen[i] = true;
        if (!entry->valid) {
            (void)fprintf(report, "coverage entry has no summary: %s\n", entry->name);
            *failed = true;
            return 0;
        }
        const struct summary *s = &entry->summary;
        bool complete = s->functions.notcovered == 0u && s->regions.notcovered == 0u &&
                        s->lines.notcovered == 0u && s->branches.notcovered == 0u &&
                        s->mcdc.notcovered == 0u;
        (void)fprintf(report,
                      "%s: functions %llu/%llu regions %llu/%llu lines %llu/%llu "
                      "branches %llu/%llu mcdc %llu/%llu\n",
                      entry->name,
                      (unsigned long long)s->functions.covered,
                      (unsigned long long)s->functions.count,
                      (unsigned long long)s->regions.covered,
                      (unsigned long long)s->regions.count,
                      (unsigned long long)s->lines.covered,
                      (unsigned long long)s->lines.count,
                      (unsigned long long)s->branches.covered,
                      (unsigned long long)s->branches.count,
                      (unsigned long long)s->mcdc.covered,
                      (unsigned long long)s->mcdc.count);
        if (!complete) {
            (void)fprintf(report,
                          "INCOMPLETE %s: missed functions=%llu regions=%llu lines=%llu "
                          "branches=%llu mcdc=%llu\n",
                          entry->name,
                          (unsigned long long)s->functions.notcovered,
                          (unsigned long long)s->regions.notcovered,
                          (unsigned long long)s->lines.notcovered,
                          (unsigned long long)s->branches.notcovered,
                          (unsigned long long)s->mcdc.notcovered);
            *failed = true;
        }
        return 0;
    }
    return 0;
}

static int parse_data_value(struct parser *p, struct manifest *manifest,
                            FILE *report, bool *failed)
{
    if (consume_char(p, '[') != 0) {
        return -1;
    }
    skip_ws(p);
    if (p->pos < p->len && p->s[p->pos] == ']') {
        p->pos++;
        return 0;
    }
    for (;;) {
        if (consume_char(p, '{') != 0) {
            return -1;
        }
        skip_ws(p);
        if (p->pos < p->len && p->s[p->pos] == '}') {
            p->pos++;
        } else {
            for (;;) {
                char key[32];
                if (parse_string(p, key, sizeof(key)) != 0 || consume_char(p, ':') != 0) {
                    return -1;
                }
                if (strcmp(key, "files") == 0) {
                    if (consume_char(p, '[') != 0) {
                        return -1;
                    }
                    skip_ws(p);
                    if (!(p->pos < p->len && p->s[p->pos] == ']')) {
                        for (;;) {
                            struct file_entry entry;
                            if (parse_file(p, &entry) != 0) {
                                return -1;
                            }
                            if (entry_evaluate(&entry, manifest, report, failed) != 0) {
                                return -1;
                            }
                            skip_ws(p);
                            if (p->pos >= p->len) {
                                return -1;
                            }
                            if (p->s[p->pos] == ',') {
                                p->pos++;
                                continue;
                            }
                            if (p->s[p->pos] == ']') {
                                break;
                            }
                            return -1;
                        }
                    }
                    if (consume_char(p, ']') != 0) {
                        return -1;
                    }
                } else if (skip_value(p) != 0) {
                    return -1;
                }
                skip_ws(p);
                if (p->pos >= p->len) {
                    return -1;
                }
                if (p->s[p->pos] == ',') {
                    p->pos++;
                    continue;
                }
                if (p->s[p->pos] == '}') {
                    p->pos++;
                    break;
                }
                return -1;
            }
        }
        skip_ws(p);
        if (p->pos >= p->len) {
            return -1;
        }
        if (p->s[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->s[p->pos] == ']') {
            p->pos++;
            return 0;
        }
        return -1;
    }
}

int mcdc_gate_check(const char *json, size_t json_len, const char *manifest_text,
                    FILE *report)
{
    struct parser p = { json, json_len, 0 };
    struct manifest manifest;
    bool failed = false;

    if (manifest_load(manifest_text, &manifest) != 0) {
        (void)fprintf(report, "invalid manifest\n");
        return -1;
    }
    if (consume_char(&p, '{') != 0) {
        goto bad_json;
    }
    skip_ws(&p);
    if (!(p.pos < p.len && p.s[p.pos] == '}')) {
        for (;;) {
            char key[32];
            if (parse_string(&p, key, sizeof(key)) != 0 || consume_char(&p, ':') != 0) {
                goto bad_json;
            }
            if (strcmp(key, "data") == 0) {
                if (parse_data_value(&p, &manifest, report, &failed) != 0) {
                    goto bad_json;
                }
            } else if (skip_value(&p) != 0) {
                goto bad_json;
            }
            skip_ws(&p);
            if (p.pos >= p.len) {
                goto bad_json;
            }
            if (p.s[p.pos] == ',') {
                p.pos++;
                continue;
            }
            if (p.s[p.pos] == '}') {
                break;
            }
            goto bad_json;
        }
    }
    for (size_t i = 0; i < manifest.count; i++) {
        if (!manifest.seen[i]) {
            (void)fprintf(report, "MISSING %s from coverage report\n", manifest.names[i]);
            failed = true;
        }
    }
    manifest_free(&manifest);
    return failed ? 1 : 0;

bad_json:
    (void)fprintf(report, "malformed llvm-cov export JSON\n");
    manifest_free(&manifest);
    return -1;
}
