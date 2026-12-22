/** @file menu_notices.c
 * @brief Readers for sections of the package's runtime-NOTICES aggregate.
 */
#include "menu_notices.h"
#include "menu_notice_sha256.h"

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

/* Unicode White_Space, independent of host locale and JS string trimming. Input was validated as UTF-8. */
static bool space(unsigned c)
{
    return c == 0x20 || (c >= 9 && c <= 13) || c == 0x85 || c == 0xa0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f ||
           c == 0x205f || c == 0x3000;
}

static unsigned codepoint(const char **at)
{
    const unsigned char *p = (const unsigned char *)*at;
    unsigned c = *p++;
    if (c >= 0x80) {
        unsigned more = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        c &= 0x7f >> (more + 1);
        while (more--)
            c = (c << 6) | (*p++ & 0x3f);
    }
    *at = (const char *)p;
    return c;
}

static bool https(const char *url)
{
    if (strncmp(url, "https://", 8) || !url[8] || strchr("/?#:@", url[8]))
        return false;
    for (const char *p = url; *p;) {
        unsigned c = codepoint(&p);
        if (c < 0x21 || (c >= 0x7f && c <= 0x9f) || c == '\\' || space(c))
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
    while (p < end)
        if (!space(codepoint(&p))) {
            section->body_len = (size_t)(end - section->body);
            return true;
        }
    return false;
}

/* Use the same display newline rule after validating either package format. */
static size_t normalize_newlines(char *out, const char *in, size_t len)
{
    size_t n = 0;
    for (size_t i = 0; i < len; i++)
        if (in[i] != '\r' || i + 1 == len || in[i + 1] != '\n')
            out[n++] = in[i];
    return n;
}

/* Parse the docgen output, not arbitrary Markdown. Fenced bytes are opaque to the metadata parser. */
static const char k_md_title[] = "# Third-party licenses\n";
static const char k_md_open[] = "<!-- docgen:output exec=\"scripts/licenses/render.sh\" code=false -->";
static const char k_md_close[] = "<!-- /docgen:output -->";
static const char k_component[] = "<!-- relift:component ";
static const char k_component_end[] = "<!-- relift:end-component ";

static bool is_line(const char *line, const char *e, const char *text)
{
    return (size_t)(e - line) == strlen(text) && starts(line, e, text);
}

static bool runtime_artifact(const char *p)
{
    while (*p) {
        while (*p == ' ' || *p == ',')
            p++;
        const char *end = strchr(p, ',');
        if (!end)
            end = p + strlen(p);
        const char *item_end = end;
        while (item_end > p && item_end[-1] == ' ')
            item_end--;
        if (is_line(p, item_end, "runtime"))
            return true;
        p = end;
    }
    return false;
}

static bool frame_id(const char *p, const char *e)
{
    static const char chars[] = "abcdefghijklmnopqrstuvwxyz0123456789.-";
    if (p == e || *p == '.' || *p == '-')
        return false;
    for (; p < e; p++)
        if (!strchr(chars, *p))
            return false;
    return true;
}

typedef struct {
    const char *id, *sha;
    size_t id_len, len;
} notice_frame;

static bool digest_hex(const char *p)
{
    for (size_t i = 0; i < 64; i++)
        if (!strchr("0123456789abcdef", p[i]))
            return false;
    return true;
}

static bool parse_frame(const char *p, const char *e, notice_frame *frame)
{
    const char *s = memchr(p, ' ', (size_t)(e - p));
    if (!s || !frame_id(p, s))
        return false;
    *frame = (notice_frame){ .id = p, .id_len = (size_t)(s - p) };
    s++;
    if (s == e || *s < '1' || *s > '9')
        return false;
    for (; s < e && *s >= '0' && *s <= '9'; s++) {
        frame->len = frame->len * 10 + (*s - '0');
        if (frame->len >= RL_NOTICES_LIMIT)
            return false;
    }
    if (e - s != 69 || *s != ' ' || memcmp(s + 65, " -->", 4) || !digest_hex(s + 1))
        return false;
    frame->sha = s + 1;
    return true;
}

static char *frame_payload(char *body, const char *end, const notice_frame *frame)
{
    if (frame->len >= (size_t)(end - body))
        return NULL;
    char *p = body + frame->len;
    rl_notice text = { .body = body };
    if (p[-1] != '\n' || !finish(&text, p) || !notice_sha_matches(body, frame->len, frame->sha))
        return NULL;
    return p;
}

static char *frame_end(char *p, const char *end, const char *marker, const notice_frame *frame)
{
    char *e = line_end(p, end);
    size_t len = strlen(marker);
    if ((size_t)(e - p) != len + frame->id_len + 4 || !starts(p, e, marker) ||
        memcmp(p + len, frame->id, frame->id_len) || memcmp(e - 4, " -->", 4))
        return NULL;
    return e + 1;
}

static char *fenced_payload(char *p, const char *end, const notice_frame *frame, char **body)
{
    char *e = line_end(p, end);
    size_t ticks = strspn(p, "`");
    if (ticks < 3 || !is_line(p + ticks, e, "text"))
        return NULL;
    *body = e + 1;
    p = frame_payload(*body, end, frame);
    if (!p)
        return NULL;
    e = line_end(p, end);
    return (size_t)(e - p) == ticks && strspn(p, "`") == ticks ? e + 1 : NULL;
}

static const char k_original[] = "<!-- relift:original ";
static const char k_cargo[] = "<!-- relift:cargo-identities-v1 ";
static const char k_cargo_end[] = "<!-- relift:end-cargo-identities-v1 ";
static const char k_rust_text[] = "<!-- relift:rust-text ";

/* These annotations identify original ZIP members, not the page's display copies. */
static bool original_annotation(const char *p, const char *e)
{
    p += sizeof k_original - 1;
    const char *id_end = memchr(p, ' ', (size_t)(e - p));
    if (!id_end || !frame_id(p, id_end))
        return false;
    p = id_end + 1;
    const char *source_end = memchr(p, ' ', (size_t)(e - p));
    if (!source_end || p == source_end)
        return false;
    for (; p < source_end; p++)
        if ((unsigned char)*p <= ' ' || *p == '<' || *p == '>')
            return false;
    p++;
    if (p == e || *p < '1' || *p > '9')
        return false;
    for (; p < e && *p >= '0' && *p <= '9'; p++) {}
    if (e - p < 71 || *p != ' ' || !digest_hex(p + 1) || p[65] != ' ' || memcmp(e - 4, " -->", 4))
        return false;
    for (p += 66; p < e - 4; p++)
        if (!strchr("abcdefghijklmnopqrstuvwxyz0123456789+.-", *p))
            return false;
    return true;
}

static char *skip_cargo_frame(char *p, char *e, const char *end, const char *id)
{
    notice_frame frame;
    if (!id || !parse_frame(p + sizeof k_cargo - 1, e, &frame) ||
        strlen(id) != frame.id_len || memcmp(frame.id, id, frame.id_len))
        return NULL;
    p = e + 1;
    e = line_end(p, end);
    if (!is_line(p, e, "<!--"))
        return NULL;
    const char *body = e + 1;
    p = frame_payload(e + 1, end, &frame);
    if (!p || !starts(p, end, "-->\n"))
        return NULL;
    for (const char *s = body; s < p; s++)
        if (starts(s, p, "<!--") || starts(s, p, "-->"))
            return NULL;
    return frame_end(p + 4, end, k_cargo_end, &frame);
}

static char *skip_rust_text(char *p, char *e, const char *end)
{
    notice_frame frame;
    if (!parse_frame(p + sizeof k_rust_text - 1, e, &frame))
        return NULL;
    p = e + 1;
    e = line_end(p, end);
    if (!starts(p, e, "### ") || (size_t)(e - p - 4) != frame.id_len)
        return NULL;
    for (size_t i = 0; i < frame.id_len; i++)
        if (frame.id[i] != (p[i + 4] == ' ' ? '-' : p[i + 4]))
            return NULL;
    p = e + 1;
    if (p == end || *p++ != '\n')
        return NULL;
    e = line_end(p, end);
    if (e - p <= 9 || !starts(p, e, "Sources: ") || memchr(p, '\r', (size_t)(e - p)))
        return NULL;
    p = e + 1;
    if (p == end || *p++ != '\n')
        return NULL;
    char *body;
    return fenced_payload(p, end, &frame, &body);
}

/* Skipped inventory frames never become in-game rows. Their payload is opaque. */
static const struct { const char *heading, *kind, *cargo_id; } inventories[] = {
    { "## Relift CLI Rust dependencies", "Inventory: cargo", "cli-cargo-identities" },
    { "## Relift launcher Rust dependencies", "Inventory: cargo", "launcher-cargo-identities" },
    { "## Relift launcher npm dependencies", "Inventory: npm", NULL },
    { "## Rust standard library and runtime", "Inventory: rust-toolchain", NULL },
};

static char *skip_inventory(char *p, const char *end, const char *kind, const char *cargo_id)
{
    while (p < end && *p == '\n')
        p++;
    char *e = line_end(p, end);
    if (!is_line(p, e, kind))
        return NULL;
    bool saw_cargo = false, saw_table = false;
    size_t fence = 0;
    for (p = e + 1; p < end; p = e + 1) {
        e = line_end(p, end);
        size_t ticks = strspn(p, "`");
        if (fence) {
            if (ticks == fence && p + ticks == e)
                fence = 0;
        } else if (ticks >= 3 && is_line(p + ticks, e, "text")) {
            fence = ticks;
        } else if (starts(p, e, "## ") || starts(p, e, k_component) || is_line(p, e, k_md_close)) {
            break;
        } else if (is_line(p, e, "| Name | Version | License expression | Release targets | Full texts |")) {
            if (cargo_id && !saw_cargo)
                return NULL;
            saw_table = true;
        } else if (starts(p, e, k_cargo)) {
            if (saw_table || saw_cargo || !(p = skip_cargo_frame(p, e, end, cargo_id)))
                return NULL;
            saw_cargo = true;
            e = p - 1;
        } else if (starts(p, e, k_rust_text)) {
            if (!saw_table || !(p = skip_rust_text(p, e, end)))
                return NULL;
            e = p - 1;
        } else if (starts(p, e, k_original)) {
            if (!saw_table || !original_annotation(p, e))
                return NULL;
        } else if (starts(p, e, "<!-- relift:") || (ticks >= 3 && p + ticks == e) ||
                   is_line(p, e, k_md_open)) {
            return NULL;
        }
    }
    return fence || (cargo_id && (!saw_cargo || !saw_table)) ? NULL : p;
}

static char *parse_component(rl_notices *n, char *p, const char *end, const char **id)
{
    char *e = line_end(p, end);
    notice_frame frame;
    if (!parse_frame(p + sizeof k_component - 1, e, &frame))
        return NULL;
    p = e + 1;
    e = line_end(p, end);
    if ((size_t)(e - p) != frame.id_len + 3 || !starts(p, e, "## ") || memcmp(p + 3, frame.id, frame.id_len))
        return NULL;
    *id = line_value(p + 3, e);
    rl_notice doc = { .group = !strcmp(*id, "screen-shaders") ? NOTICE_SHADERS :
                               !strcmp(*id, "noto-cjk") || !strncmp(*id, "noto-cjk-", 9) ? NOTICE_FONTS :
                               NOTICE_COMPONENTS };
    p = e + 1;
    if (p == end || *p++ != '\n')
        return NULL;
    const char *fields[] = { "Name: ", "Version: ", "SPDX: ", "Source: ", "Artifacts: " };
    const char *values[sizeof fields / sizeof *fields];
    for (size_t i = 0; i < sizeof fields / sizeof *fields; i++) {
        e = line_end(p, end);
        size_t prefix = strlen(fields[i]);
        if ((size_t)(e - p) <= prefix || !starts(p, e, fields[i]) || memchr(p, '\r', (size_t)(e - p)))
            return NULL;
        values[i] = line_value(p + prefix, e);
        p = e + 1;
    }
    doc.title = values[0];
    doc.license = values[2];
    const char *source = values[3], *artifacts = values[4];
    if (p == end || *p++ != '\n')
        return NULL;
    char *body;
    p = fenced_payload(p, end, &frame, &body);
    if (!p || !(p = frame_end(p, end, k_component_end, &frame)))
        return NULL;
    doc.body = body;
    if (runtime_artifact(artifacts)) {
        doc.body_len = normalize_newlines(body, body, frame.len);
        if (https(source)) {
            doc.first_link = n->nlinks;
            doc.nlinks = 1;
            n->links[n->nlinks++] = (rl_notice_link){ "Source", source };
        }
        n->items[n->count++] = doc;
    }
    return p;
}

static int compare_ids(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static bool parse_markdown(rl_notices *n, char *data, const char *end)
{
    char *p = data, *e;
    bool page = starts(p, end, k_md_title);
    if (!page && !starts(p, end, k_component))
        return false;
    if (page) {
        for (; p < end; p = e + 1) {
            e = line_end(p, end);
            if (is_line(p, e, k_md_open))
                break;
            if (memchr(p, '\r', (size_t)(e - p)) || starts(p, e, "## ") ||
                starts(p, e, "<!-- relift:") || is_line(p, e, k_md_close))
                return false;
        }
        if (p == end)
            return false;
        p = e + 1;
    }
    size_t capacity = 0;
    for (char *line = p; line < end; line = e + 1) {
        e = line_end(line, end);
        capacity += starts(line, e, k_component);
    }
    if (!capacity)
        return false;
    n->items = calloc(capacity, sizeof *n->items);
    n->links = calloc(capacity, sizeof *n->links);
    const char **ids = calloc(capacity, sizeof *ids);
    bool ok = false, closed = false;
    size_t nids = 0, next_inventory = 0;
    if (!n->items || !n->links || !ids)
        goto done;
    while (p < end) {
        e = line_end(p, end);
        if (p == e) {
            p++;
        } else if (closed) {
            goto done;
        } else if (page && is_line(p, e, k_md_close)) {
            closed = true;
            p = e + 1;
        } else if (!next_inventory && starts(p, e, k_original)) {
            if (!original_annotation(p, e))
                goto done;
            p = e + 1;
        } else if (!next_inventory && starts(p, e, k_component)) {
            p = parse_component(n, p, end, &ids[nids++]);
            if (!p)
                goto done;
        } else {
            /* An inventory need not be present, but no unknown section or repeated heading is allowed. */
            size_t i = next_inventory;
            while (i < sizeof inventories / sizeof *inventories && !is_line(p, e, inventories[i].heading))
                i++;
            if (i == sizeof inventories / sizeof *inventories)
                goto done;
            next_inventory = i + 1;
            p = skip_inventory(e + 1, end, inventories[i].kind, inventories[i].cargo_id);
            if (!p)
                goto done;
        }
    }
    if (!n->count || (page && !closed))
        goto done;
    qsort(ids, nids, sizeof *ids, compare_ids);
    for (size_t i = 1; i < nids; i++)
        if (!strcmp(ids[i - 1], ids[i]))
            goto done;
    ok = true;
done:
    free(ids);
    return ok;
}

bool rl_notices_parse(rl_notices *n, const char *text, size_t len)
{
    clear(n);
    if (!text)
        return false;
    n->invalid = true;
    if (!len || len >= RL_NOTICES_LIMIT || text[len - 1] != '\n' || memchr(text, 0, len) ||
        !valid_utf8((const unsigned char *)text, len))
        return false;
    char *data = malloc(len + 1);
    if (!data)
        return false;
    n->storage = data;
    const char *input_end = text + len;
    if (starts(text, input_end, "# Third-party licenses") || starts(text, input_end, k_component) ||
        starts(text, input_end, "## ")) {
        /* Canonical Markdown framing hashes the renderer's exact LF bytes. Never hash normalized input. */
        memcpy(data, text, len);
        data[len] = 0;
        if (!parse_markdown(n, data, data + len))
            goto invalid;
        goto parsed;
    }
    /* The legacy aggregate accepts CRLF and displays the normalized body, including its final LF. */
    len = normalize_newlines(data, text, len);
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
parsed:
    qsort(n->items, (size_t)n->count, sizeof *n->items, by_group);
    n->invalid = false;
    return true;

invalid:
    clear(n);
    n->invalid = true;
    return false;
}
