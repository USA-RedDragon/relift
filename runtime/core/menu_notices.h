#ifndef RELIFT_MENU_NOTICES_H
#define RELIFT_MENU_NOTICES_H

#include <stdbool.h>
#include <stddef.h>

enum { NOTICE_SHADERS, NOTICE_FONTS, NOTICE_COMPONENTS, NOTICE_OTHER, NOTICE_GROUPS };
#define RL_NOTICES_LIMIT (16u * 1024u * 1024u)
#define RL_NOTICE_MISSING "The bundled license notices file is missing."
extern const char *const rl_notice_groups[NOTICE_GROUPS];

typedef struct rl_notice_link {
    const char *label, *url;
} rl_notice_link;

typedef struct rl_notice {
    const char *title, *license, *body;
    size_t body_len, first_link, nlinks;
    int group;
} rl_notice;

typedef struct rl_notices {
    char *storage;
    rl_notice *items;
    rl_notice_link *links;
    int count;
    size_t nlinks;
    bool invalid;
} rl_notices;

bool rl_notices_parse(rl_notices *n, const char *text, size_t len);

#endif
