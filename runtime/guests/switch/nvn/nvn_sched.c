#include "nvn_memory.h"
/**
 * @file nvn_sched.c
 * @brief The replay order of submitted command sets, see nvn_sched.h.
 */
#include "nvn_sched.h"
#include "nvn_sched_loop.h"

#include <stdlib.h>
#include <string.h>

bool nvn_event_wait_met(uint32_t cur, uint32_t mode, uint32_t value)
{
    if (mode == NVN_EVENT_WAIT_GEQUAL_WRAP)
        return (int32_t)(cur - value) >= 0;
    return cur == value;
}

void nvn_sched_items_release(const nvn_sched_item *items, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (!i || items[i].s != items[i - 1].s)
            nvn_cmdset_release(items[i].s);
}

static bool push(nvn_sched_item **items, uint32_t *n, uint32_t *cap, const nvn_cmd *e, const nvn_cmdset *s)
{
    if (*n == *cap) {
        uint32_t nc = *cap ? *cap * 2 : 64;
        nvn_sched_item *p = realloc(*items, nc * sizeof **items);
        if (!p)
            return false;
        *items = p;
        *cap = nc;
    }
    if (!*n || (*items)[*n - 1].s != s)
        nvn_cmdset_hold(s);
    (*items)[(*n)++] = (nvn_sched_item){ e, s };
    return true;
}

static int flatten(const nvn_cmdset *s, nvn_sched_item **items, uint32_t *n, uint32_t *cap, uint64_t *bad,
                   unsigned depth, uint32_t *budget, bool (*keep)(const nvn_cmd *))
{
    for (uint32_t i = 0; i < s->n; i++) {
        if (budget && !*budget)
            return -2;
        if (budget)
            --*budget;
        const nvn_cmd *e = &s->cmds[i];
        if (e->op != NVN_CMD_CALL_COMMAND && e->op != NVN_CMD_CALL_COMMANDS) {
            if ((!keep || keep(e)) && !push(items, n, cap, e, s))
                return -1;
            continue;
        }
        uint32_t count = 1;
        uint64_t one = e->x[1];
        const uint64_t *handles = &one;
        if (e->op == NVN_CMD_CALL_COMMANDS) {
            count = (uint32_t)e->x[1];
            handles = nvn_cmd_bytes(s, e->x[2]);
            if (count && !handles) {
                *bad = 0;
                return 1;
            }
        }
        for (uint32_t k = 0; k < count; k++) {
            if (budget && !*budget)
                return -2;
            if (budget)
                --*budget;
            const nvn_cmdset *inner = depth > 16 ? NULL : nvn_cmdset_acquire(handles[k]);
            if (!inner) {
                *bad = handles[k];
                return 1;
            }
            int rc = flatten(inner, items, n, cap, bad, depth + 1, budget, keep);
            nvn_cmdset_release(inner);
            if (rc)
                return rc;
        }
    }
    return 0;
}

int nvn_sched_extend(const nvn_cmdset *s, nvn_sched_item **items, uint32_t *n, uint32_t *cap,
                     uint64_t *bad, uint32_t *budget)
{
    *bad = 0;
    return flatten(s, items, n, cap, bad, 0, budget, NULL);
}

int nvn_sched_select(const nvn_cmdset *s, nvn_sched_item **items, uint32_t *n, uint64_t *bad,
                     bool (*keep)(const nvn_cmd *))
{
    uint32_t cap = 0;
    *items = NULL;
    *n = 0;
    *bad = 0;
    int rc = flatten(s, items, n, &cap, bad, 0, NULL, keep);
    if (rc) {
        nvn_sched_items_release(*items, *n);
        free(*items);
        *items = NULL;
        *n = 0;
    }
    return rc;
}

int nvn_sched_flatten(const nvn_cmdset *s, nvn_sched_item **items, uint32_t *n, uint64_t *bad)
{
    return nvn_sched_select(s, items, n, bad, NULL);
}

bool nvn_sched_queue_busy(const nvn_sched *s, uint64_t queue)
{
    for (const nvn_sched_run *r = s->head; r; r = r->next)
        if (r->queue == queue)
            return true;
    return false;
}

bool nvn_sched_add(nvn_sched *s, uint64_t queue, nvn_sched_item *items, uint32_t n, void *user)
{
    nvn_sched_run *r = calloc(1, sizeof *r);
    if (!r)
        return false;
    r->queue = queue;
    r->ticket = ++s->posted;
    r->items = items;
    r->n = n;
    r->user = user;
    if (s->tail)
        s->tail->next = r;
    else
        s->head = r;
    s->tail = r;
    s->pending++;
    return true;
}

void nvn_sched_run_free(nvn_sched_run *r)
{
    if (!r)
        return;
    nvn_sched_items_release(r->items, r->n);
    free(r->items);
    free(r);
}

/** @brief Event commands the runs reached: waits, signals that set the word, signals that add to it. */
uint64_t nvn_sched_ev_count[3];

void nvn_sched_event_counts(uint64_t out[3])
{
    for (uint32_t i = 0; i < 3; i++) {
        out[i] = nvn_sched_ev_count[i];
        nvn_sched_ev_count[i] = 0;
    }
}

int nvn_sched_pump(nvn_sched *s, const nvn_sched_ops *ops, nvn_sched_run **done)
{
    return nvn_sched_pump_inline(s, ops, done);
}
