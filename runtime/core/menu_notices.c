/** @file menu_notices.c
 * @brief Readers for sections of the package's runtime-NOTICES aggregate.
 */
#include "menu_int.h"

#include <stdlib.h>
#include <string.h>

const char *const rl_notice_groups[] = { "Screen shaders", "Game fonts", "Game components", "Other game notices" };
static const char k_format[] = "Relift runtime source-component notices\nRuntime notice format: 1\n";
static const char k_end[] = "---- End of relift runtime notices ----\n";

static char *line_end(char *p, const char *end)
{
    char *nl = memchr(p, '\n', (size_t)(end - p));
    return nl ? nl : (char *)end;
}

static char *line_value(char *p, char *e)
{
    if (e > p && e[-1] == '\r')
        e--;
    *e = '\0';
    return p;
}

static bool starts(const char *p, const char *e, const char *prefix)
{
    size_t n = strlen(prefix);
    return (size_t)(e - p) >= n && !memcmp(p, prefix, n);
}

static char *section_title_end(char *p, char *e)
{
    if (e > p && e[-1] == '\r')
        e--;
    return e - p > 12 && !memcmp(p, "===== ", 6) && !memcmp(e - 6, " =====", 6) ? e - 6 : NULL;
}

static bool https(const char *url)
{
    if (strncmp(url, "https://", 8) || !url[8] || url[8] == '/')
        return false;
    for (const unsigned char *p = (const unsigned char *)url; *p; p++)
        if (*p <= ' ' || *p == 127 || *p == '\\')
            return false;
    return true;
}

static int by_group(const void *a, const void *b)
{
    const rl_notice *x = a, *y = b;
    if (x->group != y->group)
        return x->group - y->group;
    /* Both title pointers are in the same file buffer. */
    return (x->title > y->title) - (x->title < y->title);
}

static bool valid_utf8(const unsigned char *p, size_t n)
{
    for (size_t i = 0; i < n;) {
        unsigned c = p[i++];
        if (c < 0x80)
            continue;
        if (c < 0xc2 || c > 0xf4)
            return false;
        size_t rest = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        if (rest > n - i)
            return false;
        unsigned first = p[i];
        /* Exclude overlong encodings, UTF-16 surrogates and values above U+10FFFF. */
        if ((c == 0xe0 && first < 0xa0) || (c == 0xed && first >= 0xa0) ||
            (c == 0xf0 && first < 0x90) || (c == 0xf4 && first >= 0x90))
            return false;
        for (size_t j = 0; j < rest; j++)
            if ((p[i++] & 0xc0u) != 0x80u)
                return false;
    }
    return true;
}

static void clear(rl_notices *n)
{
    free(n->storage);
    free(n->items);
    free(n->links);
    *n = (rl_notices){ 0 };
}

static bool finish(rl_notice *section, const char *end)
{
    if (!section)
        return true;
    const char *p = section->body;
    if (!p || p >= end)
        return false;
    for (; p < end; p++)
        if (*p != ' ' && *p != '\n' && *p != '\r' && *p != '\t') {
            section->body_len = (size_t)(end - section->body);
            return true;
        }
    return false;
}

bool rl_notices_parse(rl_notices *n, const char *text, size_t len)
{
    clear(n);
    if (!text)
        return false;
    n->invalid = true;
    if (!len || len > RL_NOTICES_LIMIT || text[len - 1] != '\n' || memchr(text, 0, len) ||
        !valid_utf8((const unsigned char *)text, len))
        return false;
    char *data = malloc(len + 1);
    if (!data)
        return false;
    n->storage = data;
    /* Normalize CRLF before treating the first and last lines as framing. */
    size_t normalized = 0;
    for (size_t i = 0; i < len; i++)
        if (text[i] != '\r' || i + 1 == len || text[i + 1] != '\n')
            data[normalized++] = text[i];
    len = normalized;
    if (starts(data, data + len, k_format)) {
        if (len < sizeof k_format + sizeof k_end - 2 ||
            memcmp(data + len - (sizeof k_end - 1), k_end, sizeof k_end - 1))
            goto invalid;
        len -= sizeof k_end - 1;
    }
    data[len] = 0;
    const char *end = data + len;
    size_t sections = 0, links = 0;
    char *line, *e;
    for (line = data; line < end; line = e < end ? e + 1 : e) {
        e = line_end(line, end);
        sections += section_title_end(line, e) != NULL;
        links += starts(line, e, "Link: ");
    }
    if (!sections)
        goto invalid;
    n->items = calloc(sections, sizeof *n->items);
    n->links = links ? calloc(links, sizeof *n->links) : NULL;
    if (!n->items || (links && !n->links))
        goto invalid;

    rl_notice *cur = NULL;
    bool metadata = false;
    for (line = data; line < end; line = e < end ? e + 1 : e) {
        e = line_end(line, end);
        char *te = section_title_end(line, e);
        if (te) {
            if (!finish(cur, line))
                goto invalid;
            *te = 0;
            cur = &n->items[n->count++];
            cur->title = line + 6;
            cur->license = "";
            cur->group = NOTICE_COMPONENTS;
            cur->first_link = n->nlinks;
            metadata = true;
        } else if (!metadata) {
            continue;
        } else if (starts(line, e, "Group: ")) {
            const char *group = line_value(line + 7, e);
            for (int i = 0; i < NOTICE_GROUPS; i++)
                if (!strcmp(group, rl_notice_groups[i]))
                    cur->group = i;
        } else if (starts(line, e, "License: ")) {
            cur->license = line_value(line + 9, e);
        } else if (starts(line, e, "Link: ")) {
            char *label = line_value(line + 6, e), *sep = strstr(label, " | ");
            if (sep && sep > label && https(sep + 3)) {
                *sep = 0;
                n->links[n->nlinks++] = (rl_notice_link){ label, sep + 3 };
                cur->nlinks++;
            }
        } else if (starts(line, e, "Source in relift: ")) {
            /* Generated package provenance, not part of the upstream text. */
        } else {
            metadata = false;
            if (line == e || (e - line == 1 && line[0] == '\r'))
                line = e; /* the initial header/body separator */
            else {
                cur->body = line;
                continue;
            }
        }
        cur->body = e < end ? e + 1 : e;
    }
    if (!finish(cur, end))
        goto invalid;
    qsort(n->items, (size_t)n->count, sizeof *n->items, by_group);
    n->invalid = false;
    return true;

invalid:
    clear(n);
    n->invalid = true;
    return false;
}
