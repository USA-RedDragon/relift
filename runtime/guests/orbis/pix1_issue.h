/** @file pix1_issue.h
 * @brief Checked handoff from authored final-graph demands to private reads. */
#ifndef RL_ORBIS_PIX1_ISSUE_H
#define RL_ORBIS_PIX1_ISSUE_H
#ifdef RL_ORBIS_TEST_PIX1_INPUTSET

#include "pix1.h"
#include "pix1_inputset.h"
#include <string.h>

enum { RL_PIX1_NO_READS = 1, RL_PIX1_EXACT };
enum { RL_PIX1_USER = 1, RL_PIX1_READ };

/** @brief Only a successful compiler Hint with its Demand node. No wire ABI.
 * Keep the root tag even for a zero displacement or a first-word slice. */
typedef struct {
    uint32_t site, node, kind, origin, parent, word, offset, bytes;
} rl_pix1_demand;

/** @brief Immutable compiler companion, bound by its owner to the same pin
 * and ticket as the link. Authorization bit i is independent fixture evidence
 * for site i+1, never a projection of static demand or catalog selection. */
typedef struct {
    const rl_pix1_row *pin;
    uint64_t ticket, authorized;
    uint32_t form;
    size_t count;
    const rl_pix1_demand *rows;
} rl_pix1_issue;

/** @brief Require a matched link and an initialized, fresh fixture with
 * owner-supplied isolation, targets and storage limit. No VM access. Leave
 * the fixture untouched on refusal. Never infer missing data from legacy hints. */
static inline const char *rl_pix1_convert(const rl_pix1_link *link, const rl_pix1_issue *plan, rl_pix1_program *p)
{
    if (!plan || (plan->form != RL_PIX1_NO_READS && plan->form != RL_PIX1_EXACT))
        return "PIX1 missing plan";
    if (!link || !plan->pin || plan->pin != link->row || !plan->ticket || plan->ticket != link->ticket)
        return "PIX1 issue identity";
    if (!p || !p->authored || !p->isolated || p->repeat || p->count || p->no_reads ||
        !p->known || !p->known_count || !p->max_storage_bytes)
        return "PIX1 issue owner";
    const rl_pix1_key *key = &plan->pin->key;
    const rl_pix1_requirements *r = &plan->pin->requirements;
    if (key->layout_version != 1 || key->stage != 1 || r->hint_count)
        return "PIX1 issue profile";
    if (r->use_count || key->limits.slots)
        return "PIX1 issue images";
    uint32_t users = key->controls.users;
    if (users < 2 || users > 32 || key->user_mask != UINT32_MAX >> (32 - users) || link->written != key->user_mask)
        return "PIX1 issue users";
    size_t count = plan->count;
    if (count > RL_PIX1_ROWS || r->site_count > RL_PIX1_ROWS)
        return "PIX1 issue limit";
    if ((plan->form == RL_PIX1_NO_READS) != (count == 0) || count != r->site_count ||
        count != key->limits.ranges || (count && (!plan->rows || !r->sites)) || (!count && plan->rows))
        return "PIX1 incomplete plan";
    if (plan->authorized != (count ? UINT64_MAX >> (64 - count) : 0))
        return "PIX1 issue authority";
    rl_pix1_read reads[RL_PIX1_ROWS];
    for (size_t i = 0; i < count; ++i) {
        const rl_pix1_site *s = &r->sites[i];
        const rl_pix1_demand *d = &plan->rows[i];
        if ((d->site && d->site <= i) || (s->id && s->id <= i))
            return "PIX1 duplicate site";
        if (d->site != i + 1 || d->site != s->id || d->node != s->node || d->node >= 4096 ||
            (i && d->node <= plan->rows[i - 1].node))
            return "PIX1 issue site";
        if (s->kind != 1)
            return "PIX1 unproved extent";
        if (d->kind != RL_PIX1_PAIR)
            return "PIX1 issue kind";
        if (d->bytes < 4 || d->bytes > 64 || (d->bytes & (d->bytes - 1)) || d->bytes / 4 != s->dwords)
            return "PIX1 issue size";
        if (d->offset & ~0xffffcu)
            return "PIX1 issue offset";
        uint32_t available;
        if (d->origin == RL_PIX1_USER && !d->parent) {
            available = users;
        } else if (d->origin == RL_PIX1_READ) {
            if (!d->parent || d->parent > count)
                return "PIX1 missing dependency";
            if (d->parent > i)
                return "PIX1 cyclic or forward dependency";
            const rl_pix1_read *parent = &reads[d->parent - 1];
            if (parent->parent)
                return "PIX1 dependency depth";
            available = parent->bytes / 4;
        } else {
            return "PIX1 issue root";
        }
        if (d->word > available || available - d->word < 2)
            return "PIX1 dependency slice";
        reads[i] = (rl_pix1_read){ d->site, d->kind, d->parent, d->word, d->offset, d->bytes };
    }
    p->ticket = link->ticket;
    p->users = users;
    p->written = link->written;
    p->required = key->user_mask;
    memcpy(p->user, link->users, sizeof p->user);
    p->no_reads = plan->form == RL_PIX1_NO_READS;
    p->count = (unsigned)count;
    memcpy(p->hints, reads, count * sizeof *reads);
    return NULL;
}

#endif
#endif
