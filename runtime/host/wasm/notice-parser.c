/* A narrow wire ABI for the standalone browser's copy of the shared C parser. */
#include "menu_notices.h"
#include <stdlib.h>

#define EXPORT(name) __attribute__((export_name(#name)))
static rl_notices notes;

EXPORT(limit) size_t notice_limit(void) { return RL_NOTICES_LIMIT; }

EXPORT(input) char *notice_input(size_t len)
{
    return len && len < RL_NOTICES_LIMIT ? malloc(len) : NULL;
}

/* Takes ownership of input, including on failure. */
EXPORT(parse) int notice_parse(char *buf, size_t len)
{
    bool ok = rl_notices_parse(&notes, buf, len);
    free(buf);
    return ok ? notes.count : -1;
}

EXPORT(clear) void notice_clear(void) { rl_notices_parse(&notes, NULL, 0); }
EXPORT(group) const char *notice_group(int i) { return rl_notice_groups[notes.items[i].group]; }
EXPORT(title) const char *notice_title(int i) { return notes.items[i].title; }
EXPORT(license) const char *notice_license(int i) { return notes.items[i].license; }
EXPORT(body) const char *notice_body(int i) { return notes.items[i].body; }
EXPORT(body_len) size_t notice_body_len(int i) { return notes.items[i].body_len; }
EXPORT(link_count) size_t notice_link_count(int i) { return notes.items[i].nlinks; }
EXPORT(link_label) const char *notice_link_label(int i, size_t j) { return notes.links[notes.items[i].first_link + j].label; }
EXPORT(link_url) const char *notice_link_url(int i, size_t j) { return notes.links[notes.items[i].first_link + j].url; }
