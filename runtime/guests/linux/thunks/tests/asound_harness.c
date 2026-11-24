/**
 * @file asound_harness.c
 * @brief The libasound scenario on the host through the generated thunks.
 */
#include "harness.h"

extern const tg_lib tg_lib_asound;

static uint32_t snd(const char *name, const uint32_t *a, unsigned n)
{
    return harness_call(&tg_lib_asound, name, a, n);
}

static void guest_err(const char *function, int err, const char *msg);

/** @brief The guest's variadic error handler: formats its i386 varargs as a guest printf would. */
static uint32_t stand_in_err(rl_ctx *c, uint8_t *m)
{
    tg_call kk, *k = &kk;
    memset(k, 0, sizeof kk);
    k->mem = m;
    size_t n;
    char *msg = tg_vformat(k, (const char *)m + harness_arg(c, m, 4), c->esp + 4 + 20, (tg_fmt1 *)snprintf, &n);
    guest_err((const char *)m + harness_arg(c, m, 2), (int)harness_arg(c, m, 3), msg);
    free(msg);
    return 0;
}

static uint32_t guest_err_fn(void)
{
    static uint32_t a;
    return a ? a : (a = harness_guest(stand_in_err));
}

static uint32_t data_addr(const char *name)
{
    for (uint32_t i = 0; i < tg_lib_asound.data_count; i++)
        if (strcmp(tg_lib_asound.data[i].name, name) == 0)
            return tg_lib_asound.data[i].at;
    fprintf(stderr, "harness: no variable %s\n", name);
    exit(2);
}

#include "asound_scenario.h"

int main(void)
{
    harness_init();
    for (uint32_t i = 0; i < tg_lib_asound.data_count; i++)
        tg_lib_asound.data[i].at = galloc(tg_lib_asound.data[i].gsize ? tg_lib_asound.data[i].gsize : 4096);
    tg_lib_asound.bind();
    scenario();
    return 0;
}
