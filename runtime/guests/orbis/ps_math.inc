#include "ps_math_ops.inc"

enum { MATH_ROWS = 512, MATH_DEPTH = 32, MATH_SITE_WORDS = 6 };

typedef struct math_entry {
    uint32_t value;
    uint16_t producer;
    uint8_t depth, ready;
} math_entry;

typedef struct math_state {
    const uint32_t *site, *row, *launch;
    math_entry entry[MATH_ROWS + 1];
} math_state;

static uint64_t math_hash(uint64_t sum, const uint32_t *words, size_t count)
{
    for (size_t i = 0; i < count; i++)
        for (unsigned shift = 0; shift < 32; shift += 8)
            sum = (sum ^ ((words[i] >> shift) & 255)) * UINT64_C(1099511628211);
    return sum;
}

static void math_ids(const uint32_t *site, unsigned ids[5])
{
    ids[0] = site[3] & 65535;
    ids[1] = site[3] >> 16;
    ids[2] = site[4] & 65535;
    ids[3] = site[4] >> 16;
    ids[4] = site[5];
}

static rl_ps_batch_error math_prepare(math_state *m, const rl_ps_math *recipe,
                                      const rl_ps_site *sites, size_t count)
{
    if (!recipe || !recipe->table || recipe->table_words < 8 || !recipe->launch || recipe->users > 32 ||
        !recipe->code || !recipe->code_words || !recipe->module || !recipe->module_words)
        return RL_PS_BATCH_MATH_IDENTITY;
    const uint32_t *table = recipe->table;
    unsigned rows = table[3];
    if (table[0] != 1 || table[1] != recipe->users || table[2] != count || !rows || rows > MATH_ROWS ||
        table[4] != recipe->code_words || table[5] != recipe->module_words ||
        recipe->table_words != 8 + MATH_SITE_WORDS * count + 2 * rows)
        return RL_PS_BATCH_MATH_IDENTITY;
    size_t end = recipe->table_words - 2;
    uint64_t sum = math_hash(UINT64_C(14695981039346656037), table, end);
    sum = math_hash(sum, recipe->code, recipe->code_words);
    sum = math_hash(sum, recipe->module, recipe->module_words);
    if (sum != (table[end] | ((uint64_t)table[end + 1] << 32)))
        return RL_PS_BATCH_MATH_IDENTITY;
    m->launch = recipe->launch;
    m->site = table + 6;
    m->row = m->site + MATH_SITE_WORDS * count;
    for (unsigned id = 1; id <= rows; ++id) {
        const uint32_t *r = m->row + 2 * (id - 1);
        unsigned op = r[0] & 65535;
        math_entry *out = &m->entry[id];
        if (op < 3) {
            if (r[0] != op || (!op && r[1] >= recipe->users))
                return RL_PS_BATCH_MATH_ROW;
            if (op == 1) {
                unsigned src = r[1] & 65535;
                if (src >= count || (r[1] >> 16) >= sites[src].words)
                    return RL_PS_BATCH_MATH_ROW;
                out->producer = (uint16_t)(src + 1);
            }
            continue;
        }
        unsigned arity = math_arity(op);
        if (!arity)
            return RL_PS_BATCH_MATH_OPCODE;
        unsigned args[] = { r[0] >> 16, r[1] & 65535, r[1] >> 16 };
        if ((arity < 3 && args[2]) || (arity < 2 && args[1]))
            return RL_PS_BATCH_MATH_ROW;
        for (unsigned j = 0; j < arity; ++j) {
            if (!args[j] || args[j] >= id)
                return RL_PS_BATCH_MATH_ROW;
            if (j == 2 && math_needs_carry(op) && !math_carry(m->row[2 * (args[j] - 1)] & 65535))
                return RL_PS_BATCH_MATH_ROW;
            const math_entry *in = &m->entry[args[j]];
            if (in->depth >= MATH_DEPTH)
                return RL_PS_BATCH_MATH_DEPTH;
            if (in->depth >= out->depth)
                out->depth = (uint8_t)(in->depth + 1);
            if (in->producer > out->producer)
                out->producer = in->producer;
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t *record = m->site + MATH_SITE_WORDS * i;
        const rl_ps_site *s = sites + i;
        if (s->base || s->launch_delta || s->source.producer || s->delta.producer || s->source.word ||
            s->delta.word || s->root > (s->buffer ? 104u : 106u) || (s->root & (s->buffer ? 3u : 1u)) ||
            (s->offset & ~0xffffcu) || !s->words || s->words > RL_PS_WORD_LIMIT || (s->words & (s->words - 1)) ||
            record[0] != (s->root | ((uint32_t)s->buffer << 16)) || record[1] != s->offset || record[2] != s->words)
            return RL_PS_BATCH_MATH_ROW;
        unsigned ids[5];
        math_ids(record, ids);
        for (unsigned j = 0; j < 5; ++j) {
            if ((j < 4 && (ids[j] != 0) != (j < 2 || s->buffer)) || ids[j] > rows ||
                m->entry[ids[j]].producer > i)
                return RL_PS_BATCH_MATH_ROW;
        }
    }
    return RL_PS_BATCH_OK;
}

/** @brief Only visited sites evaluate. Ready is one plus the earliest usable
 * attempt, propagated even through a shared subexpression reused while checking
 * an older answer. The topological and depth checks bound the work stack.
 */
static bool math_word(math_state *m, const rl_ps_request *q, const rl_ps_answer *answers,
                      rl_ps_site_set live, unsigned root, uint32_t *result)
{
    unsigned stack[MATH_DEPTH + 1] = { root };
    unsigned top = 1;
    while (top) {
        unsigned id = stack[top - 1];
        math_entry *v = &m->entry[id];
        if (v->ready) {
            if (v->ready > q->attempt + 1)
                return false;
            --top;
            continue;
        }
        const uint32_t *r = m->row + 2 * (id - 1);
        unsigned op = r[0] & 65535;
        if (op == 0 || op == 2) {
            v->value = op ? r[1] : m->launch[r[1]];
            v->ready = 1;
        } else if (op == 1) {
            rl_ps_source src = { v->producer, (uint16_t)(r[1] >> 16) };
            const uint32_t *p = payload(answers, live, q, src, 1);
            if (!p)
                return false;
            v->value = *p;
            v->ready = (uint8_t)(answers[src.producer - 1].request.attempt + 2);
        } else {
            unsigned a = r[0] >> 16, b = r[1] & 65535, c = r[1] >> 16;
            const math_entry *x = &m->entry[a], *y = &m->entry[b], *z = &m->entry[c];
            unsigned missing = !x->ready ? a : !y->ready ? b : !z->ready ? c : 0;
            if (missing) {
                if (top == MATH_DEPTH + 1)
                    return false;
                stack[top++] = missing;
                continue;
            }
            if (!math_eval(op, x->value, y->value, z->value, &v->value))
                return false;
            v->ready = x->ready > y->ready ? x->ready : y->ready;
            if (z->ready > v->ready)
                v->ready = z->ready;
        }
    }
    *result = m->entry[root].value;
    return true;
}

static bool math_address(math_state *m, const rl_ps_request *q, const rl_ps_answer *answers,
                         rl_ps_site_set live, uint32_t result[5])
{
    unsigned ids[5];
    math_ids(m->site + MATH_SITE_WORDS * q->site, ids);
    for (unsigned j = 0; j < 5; ++j)
        if (ids[j] && !math_word(m, q, answers, live, ids[j], &result[j]))
            return false;
    return true;
}
