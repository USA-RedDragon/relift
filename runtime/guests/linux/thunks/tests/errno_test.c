/**
 * @file errno_test.c
 * @brief The errno a host library stores during a thunk call reaches the guest's errno, on success as on failure,
 * and a call that stores none leaves the guest's errno as it was; the host's own errno is given back. Stand-in
 * thunks do what a library does (store an errno and succeed, store one and fail, store none).
 */
#include "harness.h"

#include <errno.h>

/** @brief The guest's errno: a word the stand-in __errno_location gives. */
static gaddr errno_cell;

static uint32_t stand_in_errno_location(rl_ctx *c, uint8_t *m)
{
    (void)c;
    (void)m;
    return errno_cell;
}

/** @brief A thunk around a library call that stores errno e (0 for none) and returns r. */
#define STAND_IN(fn, e, r)                                                                         \
    static uint64_t fn(rl_ctx *c, uint8_t *mem)                                                    \
    {                                                                                              \
        tg_call kk, *k = &kk;                                                                      \
        tg_begin(k, c, mem);                                                                       \
        if (e)                                                                                     \
            errno = e;                                                                             \
        tg_i386_set_eax(c, r);                                                                     \
        return tg_end(k, 0);                                                                       \
    }

STAND_IN(sets_and_succeeds, EAGAIN, 1)
STAND_IN(sets_and_fails, ENOENT, 0)
STAND_IN(stores_none, 0, 1)

static const tg_fn fns[] = {
    {"sets_and_fails", sets_and_fails},
    {"sets_and_succeeds", sets_and_succeeds},
    {"stores_none", stores_none},
};
static const tg_lib lib = {"liberrno.so.1", 3, fns, 0, NULL, 0, NULL, NULL};

static int32_t guest_errno(void)
{
    int32_t v;
    memcpy(&v, gp(errno_cell), 4);
    return v;
}

static void set_guest_errno(int32_t v) { memcpy(gp(errno_cell), &v, 4); }

int main(void)
{
    harness_init();
    errno_cell = galloc(4);
    harness_libc[harness_nlibc].name = "__errno_location";
    harness_libc[harness_nlibc++].at = harness_guest(stand_in_errno_location);
    int failures = 0;
    set_guest_errno(77);
    errno = 5;
    harness_call(&lib, "stores_none", NULL, 0);
    printf("stores none: guest errno %d (want 77), host errno %d (want 5)\n", guest_errno(), errno);
    failures += guest_errno() != 77 || errno != 5;
    harness_call(&lib, "sets_and_succeeds", NULL, 0);
    printf("sets EAGAIN and succeeds: guest errno %d (want %d), host errno %d (want 5)\n", guest_errno(), EAGAIN, errno);
    failures += guest_errno() != EAGAIN || errno != 5;
    harness_call(&lib, "sets_and_fails", NULL, 0);
    printf("sets ENOENT and fails: guest errno %d (want %d)\n", guest_errno(), ENOENT);
    failures += guest_errno() != ENOENT;
    printf("errno: %s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
