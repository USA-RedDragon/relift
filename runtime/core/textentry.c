/**
 * @file textentry.c
 * @brief Text entry (textentry.h): where the answer to a guest's request
 * for text comes from, and the panel's text and keys.
 */
#include "core.h"
#include "textentry_int.h"

#include <relift/settings.h>

#include <stdio.h>
#include <string.h>

/** @brief text_entry.panel choices. */
enum { PANEL_AUTO = 0, PANEL_ALWAYS = 1, PANEL_NEVER = 2 };

pthread_mutex_t rl_te_lock = PTHREAD_MUTEX_INITIALIZER;
rl_te_state rl_te;

static pthread_cond_t g_completed = PTHREAD_COND_INITIALIZER;
static pthread_t g_completer;
static const rl_text_entry_host *g_host;
static rl_text_entry_done_fn *g_done;
static void *g_user;
static const rl_text_entry_host *g_open_host;
static enum { ENTRY_IDLE, ENTRY_OPENING, ENTRY_SHOWN, ENTRY_FINISHING, ENTRY_COMPLETING } g_phase;
static uint64_t g_request;

size_t rl_te_utf8(const char *text, size_t remaining, uint32_t *cp)
{
    if (!remaining)
        return 0;
    const unsigned char *p = (const unsigned char *)text;
    uint32_t c = p[0];
    size_t n;
    uint32_t min;
    if (c < 0x80) {
        n = 1;
        min = 0;
    } else if (c >= 0xc2 && c <= 0xdf) {
        n = 2;
        min = 0x80;
        c &= 0x1f;
    } else if (c >= 0xe0 && c <= 0xef) {
        n = 3;
        min = 0x800;
        c &= 0x0f;
    } else if (c >= 0xf0 && c <= 0xf4) {
        n = 4;
        min = 0x10000;
        c &= 0x07;
    } else {
        return 0;
    }
    if (n > remaining)
        return 0;
    for (size_t i = 1; i < n; i++) {
        if ((p[i] & 0xc0) != 0x80)
            return 0;
        c = (c << 6) | (p[i] & 0x3f);
    }
    if (c < min || (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff)
        return 0;
    if (cp)
        *cp = c;
    return n;
}

uint32_t rl_te_chars(const char *s)
{
    size_t len = strlen(s), bytes;
    uint32_t n = 0;
    for (size_t i = 0; (bytes = rl_te_utf8(s + i, len - i, NULL)) != 0; i += bytes)
        n++;
    return n;
}

void rl_text_entry_set_host(const rl_text_entry_host *host)
{
    pthread_mutex_lock(&rl_te_lock);
    g_host = host;
    pthread_mutex_unlock(&rl_te_lock);
}

static void clip(char *out, size_t cap, const char *text, uint32_t max_chars)
{
    size_t n = 0, chars = 0, len = text ? strlen(text) : 0;
    while (n < len && (!max_chars || chars < max_chars)) {
        size_t bytes = rl_te_utf8(text + n, len - n, NULL);
        if (!bytes || bytes >= cap - n)
            break;
        n += bytes;
        chars++;
    }
    if (n)
        memcpy(out, text, n);
    out[n] = 0;
}


/** @brief Without a panel, numeric requests require an explicit, complete decimal answer. */
static bool settings_answer(const rl_text_entry_args *a, char *out)
{
    const char *set = rl_setting_str("text_entry.text");
    if (a->numeric) {
        size_t n = set ? strspn(set, "0123456789") : 0;
        if (!n || set[n] || n < a->min_chars || (a->max_chars && n > a->max_chars) || n >= RL_TEXT_ENTRY_MAX) {
            out[0] = 0;
            return false;
        }
    }
    bool use_default = (!set || !*set) && (!a->initial || !*a->initial);
    if (!set || !*set)
        set = use_default ? rl_setting_str("text_entry.default") : a->initial;
    clip(out, RL_TEXT_ENTRY_MAX, set, a->max_chars);
    if (use_default) {
        size_t n = strlen(out), want = a->min_chars;
        if (a->max_chars && want > a->max_chars)
            want = a->max_chars;
        size_t last = n ? n - 1 : 0;
        while (last && ((unsigned char)out[last] & 0xc0) == 0x80)
            last--;
        const char *pad = n ? out + last : "a";
        size_t bytes = n ? n - last : 1;
        for (size_t chars = rl_te_chars(out); chars < want && bytes < RL_TEXT_ENTRY_MAX - n; chars++) {
            memcpy(out + n, pad, bytes);
            n += bytes;
        }
        out[n] = 0;
    }
    return true;
}

static bool ascii_digit(char c) { return c >= '0' && c <= '9'; }

static void clip_digits(char *out, size_t cap, const char *text, uint32_t max_chars)
{
    size_t n = 0;
    if (text)
        for (size_t i = 0; text[i] && n + 1 < cap && (!max_chars || n < max_chars); i++)
            if (ascii_digit(text[i]))
                out[n++] = text[i];
    out[n] = 0;
}

/** @brief Fills the state for args (lock held). */
static void fill(const rl_text_entry_args *a)
{
    memset(&rl_te, 0, sizeof rl_te);
    rl_te.open = true;
    clip(rl_te.header, sizeof rl_te.header, a->header, 0);
    clip(rl_te.sub, sizeof rl_te.sub, a->sub, 0);
    clip(rl_te.guide, sizeof rl_te.guide, a->guide, 0);
    clip(rl_te.message, sizeof rl_te.message, a->message, 0);
    clip(rl_te.ok, sizeof rl_te.ok, a->ok_label && *a->ok_label ? a->ok_label : "OK", 0);
    rl_te.max_chars = a->max_chars;
    rl_te.min_chars = a->min_chars;
    rl_te.can_cancel = a->can_cancel;
    rl_te.secret = a->secret;
    rl_te.numeric = a->numeric;
    if (a->numeric)
        clip_digits(rl_te.text, sizeof rl_te.text, a->initial, a->max_chars);
    else
        clip(rl_te.text, sizeof rl_te.text, a->initial, a->max_chars);
    rl_te.caret = strlen(rl_te.text);
}

static void clear_request(void)
{
    g_done = NULL;
    g_user = NULL;
    g_open_host = NULL;
    g_phase = ENTRY_IDLE;
    rl_te.open = false;
}

static bool complete(bool confirmed, const rl_text_entry_args *fallback, char out[RL_TEXT_ENTRY_MAX])
{
    pthread_mutex_lock(&rl_te_lock);
    g_phase = ENTRY_COMPLETING;
    g_completer = pthread_self();
    rl_text_entry_done_fn *done = g_done;
    void *user = g_user;
    pthread_mutex_unlock(&rl_te_lock);
    if (done) {
        if (fallback)
            confirmed = settings_answer(fallback, out);
        else
            rl_log(RL_LOG_INFO, "text", "text entry: the player %s", confirmed ? "entered text" : "canceled");
        done(user, confirmed, out);
    }
    pthread_mutex_lock(&rl_te_lock);
    clear_request();
    pthread_cond_broadcast(&g_completed);
    pthread_mutex_unlock(&rl_te_lock);
    return done != NULL;
}

rl_text_entry_status rl_text_entry_open(const rl_text_entry_args *args, rl_text_entry_done_fn *done, void *user)
{
    pthread_mutex_lock(&rl_te_lock);
    if (g_phase != ENTRY_IDLE) {
        pthread_mutex_unlock(&rl_te_lock);
        return RL_TEXT_ENTRY_BUSY;
    }
    const char *set = rl_setting_str("text_entry.text");
    const rl_text_entry_host *host = g_host;
    uint32_t mode = rl_setting_enum("text_entry.panel");
    bool panel = host && host->show && !(set && *set) && mode != PANEL_NEVER &&
                 (mode == PANEL_ALWAYS || !rl_ports_script_in_use()) && rl_text_entry_can_draw();
    if (++g_request == 0)
        ++g_request;
    g_done = done;
    g_user = user;
    g_open_host = panel ? host : NULL;
    g_phase = panel ? ENTRY_OPENING : ENTRY_FINISHING;
    if (panel)
        fill(args);
    pthread_mutex_unlock(&rl_te_lock);
    char out[RL_TEXT_ENTRY_MAX];
    if (!panel)
        return complete(true, args, out) ? RL_TEXT_ENTRY_ANSWERED : RL_TEXT_ENTRY_CLOSED;

    bool shown = host->show();
    pthread_mutex_lock(&rl_te_lock);
    bool cancelled = !g_done;
    if (shown && !cancelled) {
        g_phase = ENTRY_SHOWN;
        pthread_mutex_unlock(&rl_te_lock);
        rl_log(RL_LOG_INFO, "text", "text entry: the panel is shown");
        return RL_TEXT_ENTRY_SHOWN;
    }
    g_phase = ENTRY_FINISHING;
    rl_te.open = false;
    pthread_mutex_unlock(&rl_te_lock);
    if (shown && host->hide)
        host->hide();
    return complete(true, args, out) ? RL_TEXT_ENTRY_ANSWERED : RL_TEXT_ENTRY_CLOSED;
}

static void end(uint64_t request, bool confirmed)
{
    char out[RL_TEXT_ENTRY_MAX];
    pthread_mutex_lock(&rl_te_lock);
    if (g_phase != ENTRY_SHOWN || g_request != request) {
        pthread_mutex_unlock(&rl_te_lock);
        return;
    }
    const rl_text_entry_host *host = g_open_host;
    memcpy(out, rl_te.text, sizeof out);
    rl_te.open = false;
    g_phase = ENTRY_FINISHING;
    pthread_mutex_unlock(&rl_te_lock);
    if (host->hide)
        host->hide();
    complete(confirmed, NULL, out);
}

static void retire(void *user, bool all)
{
    pthread_mutex_lock(&rl_te_lock);
    if (all)
        g_host = NULL;
    uint64_t request = g_request;
    while (request == g_request && g_phase == ENTRY_COMPLETING && (all || g_user == user) &&
           !pthread_equal(g_completer, pthread_self()))
        pthread_cond_wait(&g_completed, &rl_te_lock);
    bool current = request == g_request;
    bool mine = current && g_phase != ENTRY_COMPLETING && g_done && (all || g_user == user);
    bool hide = mine && g_phase == ENTRY_SHOWN;
    const rl_text_entry_host *host = g_open_host;
    if (mine) {
        g_done = NULL;
        g_user = NULL;
        rl_te.open = false;
        if (hide)
            g_phase = ENTRY_FINISHING;
    }
    if (all && current)
        memset(&rl_te, 0, sizeof rl_te);
    pthread_mutex_unlock(&rl_te_lock);
    if (hide) {
        if (host->hide)
            host->hide();
        pthread_mutex_lock(&rl_te_lock);
        clear_request();
        pthread_mutex_unlock(&rl_te_lock);
    }
}

void rl_text_entry_close(void *user) { retire(user, false); }

bool rl_text_entry_active(void)
{
    pthread_mutex_lock(&rl_te_lock);
    bool on = rl_te.open;
    pthread_mutex_unlock(&rl_te_lock);
    return on;
}

static void changed(uint64_t request)
{
    pthread_mutex_lock(&rl_te_lock);
    const rl_text_entry_host *host = NULL;
    if (g_phase == ENTRY_SHOWN && g_request == request) {
        host = g_open_host;
        rl_te.typed_ns = rl_clock_ns();
    }
    pthread_mutex_unlock(&rl_te_lock);
    if (host && host->changed)
        host->changed();
}

void rl_text_entry_input(const char *text)
{
    pthread_mutex_lock(&rl_te_lock);
    if (g_phase != ENTRY_SHOWN) {
        pthread_mutex_unlock(&rl_te_lock);
        return;
    }
    uint32_t have = rl_te_chars(rl_te.text);
    size_t bytes = strlen(text), len;
    for (size_t i = 0; (len = rl_te_utf8(text + i, bytes - i, NULL)) != 0; i += len) {
        bool control = (unsigned char)text[i] < 0x20 || text[i] == 0x7f;
        size_t used = strlen(rl_te.text);
        bool allowed = rl_te.numeric ? ascii_digit(text[i]) : !control;
        if (allowed && (!rl_te.max_chars || have < rl_te.max_chars) && used + len < RL_TEXT_ENTRY_MAX) {
            memmove(rl_te.text + rl_te.caret + len, rl_te.text + rl_te.caret, used - rl_te.caret + 1);
            memcpy(rl_te.text + rl_te.caret, text + i, len);
            rl_te.caret += len;
            have++;
        }
    }
    uint64_t request = g_request;
    pthread_mutex_unlock(&rl_te_lock);
    changed(request);
}

/** @brief The start of the code point before byte at. */
static size_t back(size_t at)
{
    while (at > 0 && ((unsigned char)rl_te.text[--at] & 0xc0) == 0x80)
        ;
    return at;
}

static void entry_key(int key, uint64_t expected)
{
    pthread_mutex_lock(&rl_te_lock);
    if (g_phase != ENTRY_SHOWN || (expected && expected != g_request)) {
        pthread_mutex_unlock(&rl_te_lock);
        return;
    }
    size_t used = strlen(rl_te.text), c = rl_te.caret;
    bool done = false, confirmed = false;
    switch (key) {
    case RL_TEXT_ENTRY_KEY_CONFIRM:
        done = confirmed = rl_te_chars(rl_te.text) >= rl_te.min_chars;
        break;
    case RL_TEXT_ENTRY_KEY_CANCEL:
        done = rl_te.can_cancel;
        break;
    case RL_TEXT_ENTRY_KEY_BACKSPACE:
        if (c) {
            size_t b = back(c);
            memmove(rl_te.text + b, rl_te.text + c, used - c + 1);
            rl_te.caret = b;
        }
        break;
    case RL_TEXT_ENTRY_KEY_DELETE:
        if (c < used) {
            size_t n = rl_te_utf8(rl_te.text + c, used - c, NULL);
            memmove(rl_te.text + c, rl_te.text + c + n, used - c - n + 1);
        }
        break;
    case RL_TEXT_ENTRY_KEY_LEFT:
        rl_te.caret = back(c);
        break;
    case RL_TEXT_ENTRY_KEY_RIGHT:
        if (c < used)
            rl_te.caret = c + rl_te_utf8(rl_te.text + c, used - c, NULL);
        break;
    case RL_TEXT_ENTRY_KEY_HOME:
        rl_te.caret = 0;
        break;
    case RL_TEXT_ENTRY_KEY_END:
        rl_te.caret = used;
        break;
    default:
        break;
    }
    uint64_t request = g_request;
    pthread_mutex_unlock(&rl_te_lock);
    if (done)
        end(request, confirmed);
    else
        changed(request);
}

void rl_text_entry_key(int key) { entry_key(key, 0); }

bool rl_text_entry_tap(float x, float y, uint32_t width, uint32_t height, bool touch)
{
    pthread_mutex_lock(&rl_te_lock);
    if (g_phase != ENTRY_SHOWN) {
        pthread_mutex_unlock(&rl_te_lock);
        return false;
    }
    uint64_t request = g_request;
    rl_te_place pl;
    rl_te_layout(width, height, touch, &pl);
    pthread_mutex_unlock(&rl_te_lock);
    static const int keys[RL_TE_BUTTONS] = { RL_TEXT_ENTRY_KEY_CONFIRM, RL_TEXT_ENTRY_KEY_CANCEL,
                                             RL_TEXT_ENTRY_KEY_BACKSPACE };
    for (int b = 0; b < RL_TE_BUTTONS; b++) {
        const float *r = pl.button[b];
        if (pl.has_button[b] && x >= r[0] && y >= r[1] && x < r[0] + r[2] && y < r[1] + r[3]) {
            entry_key(keys[b], request);
            return true;
        }
    }
    return false;
}

void rl_text_entry_field(uint32_t width, uint32_t height, bool touch, int32_t out[4])
{
    pthread_mutex_lock(&rl_te_lock);
    rl_te_place pl;
    rl_te_layout(width, height, touch, &pl);
    pthread_mutex_unlock(&rl_te_lock);
    for (int i = 0; i < 4; i++)
        out[i] = (int32_t)pl.field[i];
}

void rl_text_entry_reset(void) { retire(NULL, true); }
