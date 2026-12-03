/**
 * @file progconst.c
 * @brief Patches of GPU program constants (progconst.h).
 */
#include <relift/mods.h>
#include <relift/progconst.h>

#include "core.h"

#include <pthread.h>
#include <string.h>

#define KEY_HEX 64
#define LEARNED_MAX 4096u
#define RESOLVED_MAX 4u
#define CONTROL_BYTES 0xd8u

typedef struct patch {
    const char *program;
    uint32_t bank, word;
    rl_prog_const_fn *fn;
    int32_t mod;
    int stage;
    uint64_t stage_hash;
    uint32_t prefix;
    char resolved[RESOLVED_MAX][KEY_HEX + 1];
    uint32_t nresolved;
    int told;
} patch;

typedef struct learned {
    char key[KEY_HEX + 1];
    uint64_t hash;
} learned;

static patch g_p[RL_PROG_CONSTS_MAX];
static size_t g_n;
static learned g_learned[LEARNED_MAX];
static uint32_t g_nlearned;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

uint64_t rl_stage_hash(const uint8_t *control, const uint8_t *code, uint32_t end)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < CONTROL_BYTES; i++)
        h = (h ^ control[i]) * 0x100000001b3ull;
    for (uint32_t i = 0; i < end; i++)
        h = (h ^ code[i]) * 0x100000001b3ull;
    return h;
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static void resolve_locked(patch *p, const learned *l)
{
    if (!p->stage || p->stage_hash != l->hash || p->nresolved >= RESOLVED_MAX)
        return;
    for (uint32_t i = 0; i < p->nresolved; i++)
        if (!memcmp(p->resolved[i], l->key, KEY_HEX))
            return;
    memcpy(p->resolved[p->nresolved++], l->key, KEY_HEX + 1);
}

int rl_prog_const_add(const char *program, uint32_t bank, uint32_t word, rl_prog_const_fn *fn, int32_t mod)
{
    patch *p;
    size_t len;
    if (!program || !fn || bank > 16 || g_n >= RL_PROG_CONSTS_MAX)
        return -1;
    pthread_mutex_lock(&g_mu);
    p = &g_p[g_n];
    memset(p, 0, sizeof *p);
    p->program = program;
    p->bank = bank;
    p->word = word;
    p->fn = fn;
    p->mod = mod;
    if (!strncmp(program, "stage:", 6)) {
        p->stage = 1;
        len = strlen(program + 6);
        if (len != 16)
            goto bad;
        for (size_t i = 0; i < 16; i++) {
            int v = hexval(program[6 + i]);
            if (v < 0)
                goto bad;
            p->stage_hash = p->stage_hash << 4 | (uint64_t)v;
        }
        for (uint32_t i = 0; i < g_nlearned; i++)
            resolve_locked(p, &g_learned[i]);
    } else {
        len = strlen(program);
        if (len < 8 || len > KEY_HEX)
            goto bad;
        for (size_t i = 0; i < len; i++)
            if (hexval(program[i]) < 0)
                goto bad;
        p->prefix = (uint32_t)len;
    }
    g_n++;
    pthread_mutex_unlock(&g_mu);
    return 0;
bad:
    pthread_mutex_unlock(&g_mu);
    return -1;
}

size_t rl_prog_const_count(void) { return g_n; }

void rl_prog_const_learn(const char *key, uint64_t stage_hash)
{
    pthread_mutex_lock(&g_mu);
    for (uint32_t i = 0; i < g_nlearned; i++)
        if (!memcmp(g_learned[i].key, key, KEY_HEX)) {
            pthread_mutex_unlock(&g_mu);
            return;
        }
    if (g_nlearned < LEARNED_MAX) {
        learned *l = &g_learned[g_nlearned++];
        memcpy(l->key, key, KEY_HEX);
        l->key[KEY_HEX] = 0;
        l->hash = stage_hash;
        for (size_t i = 0; i < g_n; i++)
            resolve_locked(&g_p[i], l);
    }
    pthread_mutex_unlock(&g_mu);
}

static int names(const patch *p, const char *key)
{
    if (!p->stage)
        return !memcmp(p->program, key, p->prefix);
    for (uint32_t i = 0; i < p->nresolved; i++)
        if (!memcmp(p->resolved[i], key, KEY_HEX))
            return 1;
    return 0;
}

int rl_prog_const_wants(const char *key, uint32_t bank)
{
    int yes = 0;
    if (!g_n)
        return 0;
    pthread_mutex_lock(&g_mu);
    for (size_t i = 0; i < g_n && !yes; i++)
        yes = g_p[i].bank == bank && (g_p[i].mod < 0 || rl_mod_on((uint32_t)g_p[i].mod)) && names(&g_p[i], key);
    pthread_mutex_unlock(&g_mu);
    return yes;
}

uint32_t rl_prog_const_apply(const char *key, uint32_t bank, void *bytes, size_t n)
{
    uint32_t changed = 0;
    pthread_mutex_lock(&g_mu);
    for (size_t i = 0; i < g_n; i++) {
        patch *p = &g_p[i];
        float was, now;
        if (p->bank != bank || (p->mod >= 0 && !rl_mod_on((uint32_t)p->mod)) || !names(p, key) ||
            (size_t)p->word * 4 + 4 > n)
            continue;
        memcpy(&was, (uint8_t *)bytes + (size_t)p->word * 4, 4);
        now = p->fn(was);
        if (memcmp(&was, &now, 4) == 0)
            continue;
        memcpy((uint8_t *)bytes + (size_t)p->word * 4, &now, 4);
        changed++;
        if (!p->told) {
            p->told = 1;
            rl_log(RL_LOG_INFO, "gpu", "program constant: program %.16s c[%u] word %u: %g -> %g", key, bank, p->word,
                   (double)was, (double)now);
        }
    }
    pthread_mutex_unlock(&g_mu);
    return changed;
}

void rl_prog_consts_reset(void)
{
    pthread_mutex_lock(&g_mu);
    g_n = 0;
    g_nlearned = 0;
    pthread_mutex_unlock(&g_mu);
}
