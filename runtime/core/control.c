/**
 * @file control.c
 * @brief The control bridge (relift/control.h): the values mods publish, the newline-delimited JSON protocol over
 * them (status, get, list, subscribe, unsubscribe) and the thread that serves clients through the transport of the
 * host (control_posix.c, control_win.c). The protocol functions do no I/O, so tests drive them with plain lines.
 */
#include "control_int.h"
#include "json_view.h"

#include "core.h"

#include <relift/fps.h>
#include <relift/frame.h>
#include <relift/settings.h>

#include <pthread.h>
#include <relift/thread_name.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PROTOCOL 1
#define TICK_MS 5

typedef struct value {
    char name[RL_CONTROL_NAME_MAX + 1];
    char *text;
    uint64_t frame;
    uint64_t seq;
    uint32_t gen;
} value;

static struct {
    pthread_mutex_t lock;
    value v[RL_CTL_VALUES];
    uint32_t n;
    uint64_t seq;
    uint32_t clients;
    /* the bridge's own state */
    pthread_t thread;
    bool running, test_on;
    char path[512];
    uint64_t started_ns;
} g = { .lock = PTHREAD_MUTEX_INITIALIZER };

/** @brief Set by the bridge's thread each tick: a subscription is due; cleared by a publish. */
static int g_want;
/** @brief The bridge listens (or a test turned publishing on). */
static int g_on;
/** @brief The bridge was asked to start once (a failure is logged once, not at every frame). */
static int g_tried;

/* ---- text buffers */

static bool buf_room(rl_ctl_buf *b, size_t more)
{
    if (b->failed)
        return false;
    if (b->n + more + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->n + more + 1)
            cap *= 2;
        if (cap > RL_CTL_OUT_MAX) {
            b->failed = true;
            return false;
        }
        char *p = realloc(b->p, cap);
        if (!p) {
            b->failed = true;
            return false;
        }
        b->p = p;
        b->cap = cap;
    }
    return true;
}

static void put(rl_ctl_buf *b, const char *s, size_t n)
{
    if (!buf_room(b, n))
        return;
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

static void puts_(rl_ctl_buf *b, const char *s) { put(b, s, strlen(s)); }

static void putf(rl_ctl_buf *b, const char *fmt, ...) RL_PRINTF(2, 3);
static void putf(rl_ctl_buf *b, const char *fmt, ...)
{
    char t[256];
    va_list a;
    va_start(a, fmt);
    int k = vsnprintf(t, sizeof t, fmt, a);
    va_end(a);
    if (k > 0)
        put(b, t, (size_t)k < sizeof t ? (size_t)k : sizeof t - 1);
}

void rl_ctl_buf_free(rl_ctl_buf *b)
{
    free(b->p);
    memset(b, 0, sizeof *b);
}

/* ---- JSON: just enough to read a request and to check a published value */

typedef struct member {
    const char *key;
    size_t key_n;
    const char *val;
    size_t val_n;
} member;

static const char *skip_ws(const char *p, const char *e)
{
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    return p;
}

/** @brief Skips the string at p (a quote), returns after its closing quote, NULL when it is not one. */
static const char *skip_string(const char *p, const char *e)
{
    if (p >= e || *p != '"')
        return NULL;
    for (p++; p < e; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"')
            return p + 1;
        if (c < 0x20)
            return NULL;
        if (c == '\\') {
            if (++p >= e)
                return NULL;
            if (*p == 'u') {
                for (int i = 0; i < 4; i++)
                    if (++p >= e || !((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f') || (*p >= 'A' && *p <= 'F')))
                        return NULL;
            } else if (!strchr("\"\\/bfnrt", *p)) {
                return NULL;
            }
        }
    }
    return NULL;
}

static const char *skip_value(const char *p, const char *e, int depth);

static const char *skip_number(const char *p, const char *e)
{
    const char *s = p;
    if (p < e && *p == '-')
        p++;
    if (p >= e || *p < '0' || *p > '9')
        return NULL;
    if (*p == '0')
        p++;
    else
        while (p < e && *p >= '0' && *p <= '9')
            p++;
    if (p < e && *p == '.') {
        p++;
        if (p >= e || *p < '0' || *p > '9')
            return NULL;
        while (p < e && *p >= '0' && *p <= '9')
            p++;
    }
    if (p < e && (*p == 'e' || *p == 'E')) {
        p++;
        if (p < e && (*p == '+' || *p == '-'))
            p++;
        if (p >= e || *p < '0' || *p > '9')
            return NULL;
        while (p < e && *p >= '0' && *p <= '9')
            p++;
    }
    return p > s ? p : NULL;
}

static const char *skip_value(const char *p, const char *e, int depth)
{
    if (depth > 32)
        return NULL;
    p = skip_ws(p, e);
    if (p >= e)
        return NULL;
    if (*p == '"')
        return skip_string(p, e);
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']';
        p = skip_ws(p + 1, e);
        if (p < e && *p == close)
            return p + 1;
        for (;;) {
            if (close == '}') {
                p = skip_string(skip_ws(p, e), e);
                if (!p)
                    return NULL;
                p = skip_ws(p, e);
                if (p >= e || *p != ':')
                    return NULL;
                p++;
            }
            p = skip_value(p, e, depth + 1);
            if (!p)
                return NULL;
            p = skip_ws(p, e);
            if (p < e && *p == ',') {
                p++;
                continue;
            }
            return p < e && *p == close ? p + 1 : NULL;
        }
    }
    if ((size_t)(e - p) >= 4 && !memcmp(p, "true", 4))
        return p + 4;
    if ((size_t)(e - p) >= 5 && !memcmp(p, "false", 5))
        return p + 5;
    if ((size_t)(e - p) >= 4 && !memcmp(p, "null", 4))
        return p + 4;
    return skip_number(p, e);
}

/** @brief Whether s (n bytes) is exactly one JSON value. */
static bool json_ok(const char *s, size_t n)
{
    const char *e = s + n, *p = skip_value(s, e, 0);
    return p && skip_ws(p, e) == e;
}

/** @brief The members of the object in line into m (at most max); the count, or -1 when it is not an object. */
static int parse_object(const char *line, size_t n, member *m, int max)
{
    const char *e = line + n, *p = skip_ws(line, e);
    if (p >= e || *p != '{')
        return -1;
    p = skip_ws(p + 1, e);
    int k = 0;
    if (p < e && *p == '}')
        return skip_ws(p + 1, e) == e ? 0 : -1;
    for (;;) {
        const char *ks = skip_ws(p, e), *ke = skip_string(ks, e);
        if (!ke)
            return -1;
        p = skip_ws(ke, e);
        if (p >= e || *p != ':')
            return -1;
        const char *vs = skip_ws(p + 1, e), *ve = skip_value(vs, e, 0);
        if (!ve)
            return -1;
        if (k < max) {
            m[k].key = ks + 1;
            m[k].key_n = (size_t)(ke - ks) - 2;
            m[k].val = vs;
            m[k].val_n = (size_t)(ve - vs);
            k++;
        }
        p = skip_ws(ve, e);
        if (p < e && *p == ',') {
            p++;
            continue;
        }
        return p < e && *p == '}' && skip_ws(p + 1, e) == e ? k : -1;
    }
}

static const member *find(const member *m, int n, const char *key)
{
    for (int i = 0; i < n; i++)
        if (m[i].key_n == strlen(key) && !memcmp(m[i].key, key, m[i].key_n))
            return &m[i];
    return NULL;
}

/** @brief The string member's text with no escapes into out; false when it is not such a string or is too long. */
static bool as_string(const member *m, char *out, size_t cap)
{
    if (!m || m->val_n < 2 || m->val[0] != '"' || m->val_n - 2 >= cap)
        return false;
    memcpy(out, m->val + 1, m->val_n - 2);
    out[m->val_n - 2] = 0;
    return !memchr(out, '\\', m->val_n - 2);
}

rl_json_view rl_json_get(rl_json_view object, const char *key)
{
    member fields[33];
    if (!object.data || memchr(object.data, 0, object.size))
        return (rl_json_view){0};
    int count = parse_object(object.data, object.size, fields, 33);
    if (count < 1 || count > 32)
        return (rl_json_view){0};
    for (int i = 0; i < count; ++i) {
        if (memchr(fields[i].key, '\\', fields[i].key_n))
            return (rl_json_view){0};
        for (int j = 0; j < i; ++j)
            if (fields[j].key_n == fields[i].key_n && !memcmp(fields[j].key, fields[i].key, fields[i].key_n))
                return (rl_json_view){0};
    }
    if (!key)
        return object;
    const member *m = find(fields, count, key);
    return m ? (rl_json_view){m->val, m->val_n} : (rl_json_view){0};
}

int rl_json_next(rl_json_view *array, rl_json_view *element)
{
    if (!array->data || !array->size)
        return -1;
    const char *p = array->data, *end = p + array->size;
    if (*p == ']' && array->size == 1)
        return 0;
    if (*p != '[' && *p != ',')
        return -1;
    p = skip_ws(p + 1, end);
    if (p == end - 1 && *p == ']')
        return 0;
    const char *after = skip_value(p, end, 0);
    if (!after)
        return -1;
    *element = (rl_json_view){p, (size_t)(after - p)};
    p = skip_ws(after, end);
    *array = (rl_json_view){p, (size_t)(end - p)};
    return 1;
}

static bool as_int(const member *m, int64_t *v)
{
    if (!m || m->val_n == 0 || m->val_n > 18)
        return false;
    char t[24];
    memcpy(t, m->val, m->val_n);
    t[m->val_n] = 0;
    char *end;
    long long x = strtoll(t, &end, 10);
    if (*end)
        return false;
    *v = x;
    return true;
}

static bool as_bool(const member *m, bool *v)
{
    if (!m)
        return false;
    if (m->val_n == 4 && !memcmp(m->val, "true", 4))
        *v = true;
    else if (m->val_n == 5 && !memcmp(m->val, "false", 5))
        *v = false;
    else
        return false;
    return true;
}

static bool name_ok(const char *s)
{
    size_t n = strlen(s);
    if (!n || n > RL_CONTROL_NAME_MAX)
        return false;
    for (; *s; s++)
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_' || *s == '.' ||
              *s == '-'))
            return false;
    return true;
}

/* ---- the values */

bool relift_control_wants(void)
{
    return __atomic_load_n(&g_on, __ATOMIC_RELAXED) && __atomic_load_n(&g_want, __ATOMIC_RELAXED);
}

bool relift_publish(const char *name, const char *json)
{
    if (!__atomic_load_n(&g_on, __ATOMIC_RELAXED) || !name || !json || !name_ok(name))
        return false;
    size_t n = strlen(json);
    if (!n || n > RL_CONTROL_VALUE_MAX || memchr(json, '\n', n) || memchr(json, '\r', n) || !json_ok(json, n))
        return false;
    uint64_t frame = rl_frame_count();
    pthread_mutex_lock(&g.lock);
    value *v = NULL;
    for (uint32_t i = 0; i < g.n; i++)
        if (!strcmp(g.v[i].name, name))
            v = &g.v[i];
    if (!v) {
        if (g.n == RL_CTL_VALUES) {
            pthread_mutex_unlock(&g.lock);
            return false;
        }
        v = &g.v[g.n++];
        snprintf(v->name, sizeof v->name, "%s", name);
    }
    if (!v->text || strcmp(v->text, json)) {
        char *t = malloc(n + 1);
        if (!t) {
            pthread_mutex_unlock(&g.lock);
            return false;
        }
        memcpy(t, json, n + 1);
        free(v->text);
        v->text = t;
        v->gen++;
    }
    v->frame = frame;
    v->seq = ++g.seq;
    pthread_mutex_unlock(&g.lock);
    __atomic_store_n(&g_want, 0, __ATOMIC_RELAXED);
    return true;
}

void rl_ctl_reset_values(void)
{
    pthread_mutex_lock(&g.lock);
    for (uint32_t i = 0; i < g.n; i++)
        free(g.v[i].text);
    memset(g.v, 0, sizeof g.v);
    g.n = 0;
    g.seq = 0;
    pthread_mutex_unlock(&g.lock);
    __atomic_store_n(&g_want, 0, __ATOMIC_RELAXED);
}

void rl_ctl_test_enable(bool on)
{
    __atomic_store_n(&g_on, on ? 1 : 0, __ATOMIC_RELAXED);
    g.test_on = on;
}

void rl_ctl_set_clients(uint32_t n)
{
    pthread_mutex_lock(&g.lock);
    g.clients = n;
    pthread_mutex_unlock(&g.lock);
}

/* ---- the protocol */

void rl_ctl_client_init(rl_ctl_client *c) { memset(c, 0, sizeof *c); }

static void reply_head(rl_ctl_buf *out, const char *id, size_t id_n, bool ok)
{
    puts_(out, "{\"id\":");
    if (id_n)
        put(out, id, id_n);
    else
        puts_(out, "null");
    putf(out, ",\"ok\":%s,\"frame\":%llu", ok ? "true" : "false", (unsigned long long)rl_frame_count());
}

static void error(rl_ctl_buf *out, const char *id, size_t id_n, const char *code, const char *message)
{
    reply_head(out, id, id_n, false);
    putf(out, ",\"error\":\"%s\",\"message\":\"%s\"}\n", code, message);
}

void rl_ctl_too_long(rl_ctl_buf *out) { error(out, NULL, 0, "too_long", "a request line is at most 65536 bytes"); }

/** @brief Appends "name":value for value i (lock held), with a comma before it unless first. */
static void put_member(rl_ctl_buf *out, const value *v, bool *first)
{
    if (!*first)
        puts_(out, ",");
    *first = false;
    putf(out, "\"%s\":", v->name);
    puts_(out, v->text);
}

static bool watched(const rl_ctl_client *c, const char *name)
{
    if (!c->nwatch)
        return true;
    for (uint32_t i = 0; i < c->nwatch; i++)
        if (!strcmp(c->watch[i], name))
            return true;
    return false;
}

static void cmd_status(rl_ctl_buf *out)
{
    rl_fps_summary s;
    rl_fps_get(&s);
    uint64_t up = (rl_clock_ns() - g.started_ns) / 1000000ull;
    pthread_mutex_lock(&g.lock);
    putf(out, ",\"protocol\":%d,\"fps\":%.1f,\"uptime\":%.1f,\"clients\":%u,\"values\":{", PROTOCOL, (double)s.fps,
         (double)up / 1000.0, g.clients);
    bool first = true;
    for (uint32_t i = 0; i < g.n; i++)
        put_member(out, &g.v[i], &first);
    puts_(out, "}}\n");
    pthread_mutex_unlock(&g.lock);
    __atomic_store_n(&g_want, 1, __ATOMIC_RELAXED);
}

static void cmd_get(const member *m, int nm, rl_ctl_buf *out, const char *id, size_t id_n)
{
    char name[RL_CONTROL_NAME_MAX + 1];
    if (!as_string(find(m, nm, "name"), name, sizeof name) || !name_ok(name)) {
        error(out, id, id_n, "bad_request", "name: a published value's name");
        return;
    }
    pthread_mutex_lock(&g.lock);
    const value *v = NULL;
    for (uint32_t i = 0; i < g.n; i++)
        if (!strcmp(g.v[i].name, name))
            v = &g.v[i];
    if (!v) {
        pthread_mutex_unlock(&g.lock);
        __atomic_store_n(&g_want, 1, __ATOMIC_RELAXED);
        error(out, id, id_n, "not_found", "no such value");
        return;
    }
    reply_head(out, id, id_n, true);
    putf(out, ",\"name\":\"%s\",\"at\":%llu,\"value\":", v->name, (unsigned long long)v->frame);
    puts_(out, v->text);
    puts_(out, "}\n");
    pthread_mutex_unlock(&g.lock);
}

static void cmd_list(rl_ctl_buf *out)
{
    pthread_mutex_lock(&g.lock);
    puts_(out, ",\"names\":[");
    for (uint32_t i = 0; i < g.n; i++)
        putf(out, "%s\"%s\"", i ? "," : "", g.v[i].name);
    puts_(out, "]}\n");
    pthread_mutex_unlock(&g.lock);
}

static void cmd_subscribe(rl_ctl_client *c, const member *m, int nm, rl_ctl_buf *out, const char *id, size_t id_n)
{
    int64_t every = 60;
    const member *e = find(m, nm, "every");
    if (e && (!as_int(e, &every) || every < 1 || every > 216000)) {
        error(out, id, id_n, "bad_request", "every: 1 to 216000 presents");
        return;
    }
    bool changed = false;
    const member *ch = find(m, nm, "changed");
    if (ch && !as_bool(ch, &changed)) {
        error(out, id, id_n, "bad_request", "changed: true or false");
        return;
    }
    rl_ctl_client next = *c;
    next.nwatch = 0;
    const member *w = find(m, nm, "watch");
    if (w) {
        const char *p = skip_ws(w->val, w->val + w->val_n), *end = w->val + w->val_n;
        if (p >= end || *p != '[') {
            error(out, id, id_n, "bad_request", "watch: a list of names");
            return;
        }
        p = skip_ws(p + 1, end);
        while (p < end && *p != ']') {
            const char *q = skip_string(p, end);
            member one = { NULL, 0, p, q ? (size_t)(q - p) : 0 };
            if (!q || next.nwatch == RL_CTL_WATCH || !as_string(&one, next.watch[next.nwatch], sizeof next.watch[0]) ||
                !name_ok(next.watch[next.nwatch])) {
                error(out, id, id_n, "bad_request", "watch: at most 32 names");
                return;
            }
            next.nwatch++;
            p = skip_ws(q, end);
            if (p < end && *p == ',')
                p = skip_ws(p + 1, end);
        }
    }
    next.subscribed = true;
    next.changed_only = changed;
    next.every = (uint32_t)every;
    next.first = true;
    next.last_frame = 0;
    next.last_seq = 0;
    memset(next.seen_gen, 0, sizeof next.seen_gen);
    *c = next;
    reply_head(out, id, id_n, true);
    putf(out, ",\"every\":%u,\"changed\":%s,\"watch\":%u}\n", c->every, c->changed_only ? "true" : "false", c->nwatch);
}

void rl_ctl_handle(rl_ctl_client *c, const char *line, size_t n, rl_ctl_buf *out)
{
    member m[16];
    int nm = parse_object(line, n, m, 16);
    if (nm < 0) {
        const char *e = line + n, *p = skip_value(line, e, 0);
        bool valid = p && skip_ws(p, e) == e;
        error(out, NULL, 0, valid ? "bad_request" : "bad_json", valid ? "a request is an object" : "not JSON");
        return;
    }
    const member *idm = find(m, nm, "id");
    const char *id = idm ? idm->val : NULL;
    size_t id_n = idm ? idm->val_n : 0;
    if (id_n > 200) {
        error(out, NULL, 0, "bad_request", "id: under 200 characters");
        return;
    }
    char cmd[24];
    if (!as_string(find(m, nm, "cmd"), cmd, sizeof cmd)) {
        error(out, id, id_n, "bad_request", "cmd: a command name");
        return;
    }
    if (!strcmp(cmd, "status")) {
        reply_head(out, id, id_n, true);
        cmd_status(out);
    } else if (!strcmp(cmd, "get")) {
        cmd_get(m, nm, out, id, id_n);
    } else if (!strcmp(cmd, "list")) {
        reply_head(out, id, id_n, true);
        cmd_list(out);
    } else if (!strcmp(cmd, "subscribe")) {
        cmd_subscribe(c, m, nm, out, id, id_n);
    } else if (!strcmp(cmd, "unsubscribe")) {
        c->subscribed = false;
        reply_head(out, id, id_n, true);
        puts_(out, "}\n");
    } else {
        error(out, id, id_n, "unknown_cmd", "no such command");
    }
}

bool rl_ctl_due(const rl_ctl_client *c, uint64_t frame)
{
    return c->subscribed && (c->first || frame >= c->last_frame + c->every);
}

bool rl_ctl_event(rl_ctl_client *c, uint64_t frame, rl_ctl_buf *out)
{
    if (!rl_ctl_due(c, frame))
        return false;
    pthread_mutex_lock(&g.lock);
    bool any = false, fresh = false;
    for (uint32_t i = 0; i < g.n; i++) {
        if (!watched(c, g.v[i].name))
            continue;
        any = true;
        if (g.v[i].seq > c->last_seq)
            fresh = true;
    }
    bool send = c->changed_only ? false : (any && fresh);
    if (c->changed_only)
        for (uint32_t i = 0; i < g.n; i++)
            if (watched(c, g.v[i].name) && c->seen_gen[i] != g.v[i].gen)
                send = true;
    if (!send) {
        pthread_mutex_unlock(&g.lock);
        return false;
    }
    putf(out, "{\"event\":\"values\",\"frame\":%llu,\"values\":{", (unsigned long long)frame);
    bool first = true;
    for (uint32_t i = 0; i < g.n; i++) {
        if (!watched(c, g.v[i].name))
            continue;
        if (c->changed_only && c->seen_gen[i] == g.v[i].gen)
            continue;
        put_member(out, &g.v[i], &first);
        c->seen_gen[i] = g.v[i].gen;
    }
    puts_(out, "}}\n");
    c->last_seq = g.seq;
    pthread_mutex_unlock(&g.lock);
    c->first = false;
    c->last_frame = frame;
    return true;
}

/* ---- the bridge's thread */

typedef struct conn {
    bool open;
    rl_ctl_client proto;
    char *line;
    size_t n, cap;
    bool skipping;
} conn;

static conn g_conn[RL_CTL_CLIENTS];

static void drop(int id)
{
    rl_ctl_io_close_client(id);
    free(g_conn[id].line);
    memset(&g_conn[id], 0, sizeof g_conn[id]);
}

static bool send_all(int id, rl_ctl_buf *b)
{
    bool ok = !b->failed && (!b->n || rl_ctl_io_write(id, b->p, b->n));
    b->n = 0;
    return ok;
}

/** @brief Takes the bytes a client sent: whole lines are handled, a line over the limit is skipped to its end. */
static bool feed(int id, const char *data, size_t n)
{
    conn *c = &g_conn[id];
    rl_ctl_buf out = { 0 };
    bool ok = true;
    for (size_t i = 0; i < n && ok; i++) {
        if (!__atomic_load_n(&g.running, __ATOMIC_ACQUIRE))
            break;
        char ch = data[i];
        if (ch == '\n') {
            if (c->skipping) {
                c->skipping = false;
                rl_ctl_too_long(&out);
            } else if (c->n) {
                rl_ctl_handle(&c->proto, c->line, c->n, &out);
            }
            c->n = 0;
            ok = send_all(id, &out);
            continue;
        }
        if (c->skipping)
            continue;
        if (c->n == RL_CTL_LINE_MAX) {
            c->skipping = true;
            c->n = 0;
            continue;
        }
        if (c->n + 1 > c->cap) {
            size_t cap = c->cap ? c->cap * 2 : 512;
            char *p = realloc(c->line, cap);
            if (!p) {
                ok = false;
                break;
            }
            c->line = p;
            c->cap = cap;
        }
        c->line[c->n++] = ch;
    }
    rl_ctl_buf_free(&out);
    return ok;
}

static void *serve(void *arg)
{
    rl_thread_name("relift-control");
    (void)arg;
    char buf[4096];
    while (__atomic_load_n(&g.running, __ATOMIC_ACQUIRE)) {
        for (int id; __atomic_load_n(&g.running, __ATOMIC_ACQUIRE) && (id = rl_ctl_io_accept()) >= 0;) {
            if (id >= RL_CTL_CLIENTS) {
                rl_ctl_io_close_client(id);
                continue;
            }
            free(g_conn[id].line);
            memset(&g_conn[id], 0, sizeof g_conn[id]);
            g_conn[id].open = true;
            rl_ctl_client_init(&g_conn[id].proto);
        }
        uint32_t open = 0;
        for (int id = 0; id < RL_CTL_CLIENTS; id++)
            open += g_conn[id].open;
        rl_ctl_set_clients(open);
        open = 0;
        bool want = false;
        uint64_t frame = rl_frame_count();
        for (int id = 0; id < RL_CTL_CLIENTS; id++) {
            conn *c = &g_conn[id];
            if (!c->open)
                continue;
            long got;
            bool alive = true;
            while (alive && __atomic_load_n(&g.running, __ATOMIC_ACQUIRE) &&
                   (got = rl_ctl_io_read(id, buf, sizeof buf)) != 0) {
                if (got < 0 || !feed(id, buf, (size_t)got))
                    alive = false;
            }
            if (!__atomic_load_n(&g.running, __ATOMIC_ACQUIRE))
                break;
            if (alive) {
                rl_ctl_buf ev = { 0 };
                if (rl_ctl_event(&c->proto, frame, &ev))
                    alive = send_all(id, &ev);
                rl_ctl_buf_free(&ev);
            }
            if (!alive) {
                drop(id);
                continue;
            }
            open++;
            want |= rl_ctl_due(&c->proto, frame);
        }
        rl_ctl_set_clients(open);
        if (want)
            __atomic_store_n(&g_want, 1, __ATOMIC_RELAXED);
        if (__atomic_load_n(&g.running, __ATOMIC_ACQUIRE))
            rl_ctl_io_wait(TICK_MS);
    }
    for (int id = 0; id < RL_CTL_CLIENTS; id++)
        if (g_conn[id].open)
            drop(id);
    return NULL;
}

void rl_control_start(void)
{
    if (__atomic_load_n(&g.running, __ATOMIC_ACQUIRE))
        return;
    const char *path = rl_setting_str("control.socket");
    if (!path || !*path || __atomic_exchange_n(&g_tried, 1, __ATOMIC_ACQ_REL))
        return;
    char err[256] = "";
    if (!rl_ctl_io_open(path, err, sizeof err)) {
        rl_log(RL_LOG_WARN, "control", "off (%s)", err);
        return;
    }
    snprintf(g.path, sizeof g.path, "%s", path);
    g.started_ns = rl_clock_ns();
    __atomic_store_n(&g.running, true, __ATOMIC_RELEASE);
    __atomic_store_n(&g_on, 1, __ATOMIC_RELAXED);
    if (pthread_create(&g.thread, NULL, serve, NULL)) {
        __atomic_store_n(&g.running, false, __ATOMIC_RELEASE);
        __atomic_store_n(&g_on, 0, __ATOMIC_RELAXED);
        rl_ctl_io_close();
        rl_log(RL_LOG_WARN, "control", "off (the bridge's thread did not start)");
        return;
    }
    rl_log(RL_LOG_INFO, "control", "listening on %s", path);
}

void rl_control_stop(void)
{
    bool was = __atomic_exchange_n(&g.running, false, __ATOMIC_ACQ_REL);
    if (was) {
        pthread_join(g.thread, NULL);
        rl_ctl_io_close();
    }
    __atomic_store_n(&g_on, g.test_on ? 1 : 0, __ATOMIC_RELAXED);
    g.path[0] = 0;
    __atomic_store_n(&g_tried, 0, __ATOMIC_RELAXED);
    rl_ctl_reset_values();
    rl_ctl_set_clients(0);
}

const char *rl_control_path(void) { return g.path; }