/**
 * @file nvn_sched_loop.h
 * @brief The replay loop of nvn_sched (advance and pump) as always-inline functions over an ops table, so a caller
 * with a constant ops table (nvn_vk.c's, RELIFT_NVN_SCHED_DIRECT) gets its exec and note calls direct and inlined
 * instead of two indirect calls per command. nvn_sched.c's nvn_sched_pump is the same loop over any ops table.
 */
#ifndef RELIFT_NVN_SCHED_LOOP_H
#define RELIFT_NVN_SCHED_LOOP_H

#include "nvn_sched.h"
#include "nvn_watch.h"

#define NVN_SCHED_MAX_BLOCKED 16u

/** @brief Event commands the runs reached: waits, signals that set the word, signals that add to it (nvn_sched.c). */
extern uint64_t nvn_sched_ev_count[3];

#define NVN_SCHED_INLINE static inline __attribute__((always_inline))

NVN_SCHED_INLINE void nvn_sched_unlink(nvn_sched *s, nvn_sched_run *prev, nvn_sched_run *r)
{
    if (prev)
        prev->next = r->next;
    else
        s->head = r->next;
    if (s->tail == r)
        s->tail = prev;
    r->next = NULL;
    s->pending--;
}

/** @brief Replays r from where it stands; sets *blocked at a wait that is not met. Returns RL_OK or a stop. */
NVN_SCHED_INLINE int nvn_sched_advance(nvn_sched_run *r, const nvn_sched_ops *ops, bool *blocked, bool *moved)
{
    while (r->pos < r->n) {
        const nvn_cmd *e = r->items[r->pos].e;
        if (e->op == NVN_CMD_WAIT_EVENT || e->op == NVN_CMD_SIGNAL_EVENT) {
            const uint32_t *w = e->x[1] ? ops->word(r->user, e->x[1]) : NULL;
            if (!w)
                return ops->exec(r->user, e, r->items[r->pos].s);
            nvn_sched_ev_count[e->op == NVN_CMD_WAIT_EVENT ? 0 : (uint32_t)e->x[2] == NVN_EVENT_SIGNAL_ADD ? 2 : 1]++;
            bool signal = e->op == NVN_CMD_SIGNAL_EVENT;
            if (!(ops->settled && ops->settled(r->user, e->x[1], signal)) && !ops->flush(r->user))
                return ops->exec(r->user, e, r->items[r->pos].s);
            if (e->op == NVN_CMD_WAIT_EVENT) {
                uint32_t cur = __atomic_load_n(w, __ATOMIC_ACQUIRE);
                bool met = nvn_event_wait_met(cur, (uint32_t)e->x[2], (uint32_t)e->x[3]);
                if (ops->note)
                    ops->note(r->user, e, r->pos, cur, met);
                if (!met) {
                    *blocked = true;
                    return RL_OK;
                }
                /* The guest can publish this word while a replay is already running. Observe prior CPU stores
                 * after the acquire, without relying on the signaler to have posted another pump yet. */
                nvn_watch_guest_sync();
            } else {
                nvn_guest_view word = nvn_guest((const uint8_t *)w);
                bool add = (uint32_t)e->x[2] == NVN_EVENT_SIGNAL_ADD;
                uint32_t now = (uint32_t)e->x[5];
                /* Reserve before either path. Physical releases must never
                 * supersede a newer reservation made while a signal waited. */
                if (word.offset != UINT64_MAX && !nvn_vk_event_reserve(word.offset, &now, &add))
                    return ops->exec(r->user, e, r->items[r->pos].s);
                if (!ops->defer || !ops->defer(r->user, w, now, add)) {
                    now = nvn_signal_word(word, 0, now, add, NVN_WRITE_LANDING);
                }
                if (ops->note)
                    ops->note(r->user, e, r->pos, now, true);
            }
        } else if (e->op == NVN_CMD_WAIT_SYNC && ops->signaled) {
            bool met = ops->signaled(r->user, e->x[1]);
            if (ops->note)
                ops->note(r->user, e, r->pos, 0, met);
            if (!met) {
                *blocked = true;
                return RL_OK;
            }
        } else {
            if (ops->note)
                ops->note(r->user, e, r->pos, 0, true);
            int rc = ops->exec(r->user, e, r->items[r->pos].s);
            if (rc == RL_OK && ops->packet && r->pos + 1 < r->n)
                rc = ops->packet(r);
            if (rc != RL_OK)
                return rc;
        }
        r->pos++;
        *moved = true;
    }
    return RL_OK;
}

/** @brief nvn_sched_pump's loop (see nvn_sched.h). */
NVN_SCHED_INLINE int nvn_sched_pump_inline(nvn_sched *s, const nvn_sched_ops *ops, nvn_sched_run **done)
{
    nvn_sched_run *done_tail = NULL;
    for (bool moved = true; moved;) {
        moved = false;
        uint64_t blocked[NVN_SCHED_MAX_BLOCKED];
        uint32_t nblocked = 0;
        nvn_sched_run *prev = NULL, *r = s->head;
        while (r) {
            nvn_sched_run *next = r->next;
            bool held = false;
            for (uint32_t i = 0; i < nblocked; i++)
                held = held || blocked[i] == r->queue;
            if (held || r->failed) {
                if (!held && nblocked < NVN_SCHED_MAX_BLOCKED)
                    blocked[nblocked++] = r->queue;
                prev = r;
                r = next;
                continue;
            }
            if (r->present_barrier) {
                if (nblocked < NVN_SCHED_MAX_BLOCKED)
                    blocked[nblocked++] = r->queue;
                prev = r;
                r = next;
                continue;
            }
            bool stuck = false;
            uint32_t start = r->pos;
            int rc = nvn_sched_advance(r, ops, &stuck, &moved);
            if (r->pos != start || !stuck)
                s->progress++;
            r->waiting = stuck;
            if (rc != RL_OK) {
                r->failed = true;
                return rc;
            }
            if (stuck) {
                if (nblocked < NVN_SCHED_MAX_BLOCKED)
                    blocked[nblocked++] = r->queue;
                prev = r;
            } else {
                if (ops->finished)
                    ops->finished(r->user);
                nvn_sched_unlink(s, prev, r);
                if (done_tail)
                    done_tail->next = r;
                else
                    *done = r;
                done_tail = r;
                moved = true;
            }
            r = next;
        }
    }
    return RL_OK;
}
#endif