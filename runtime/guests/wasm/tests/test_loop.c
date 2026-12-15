/* The event loop: timers in deadline order, cancel, microtasks after every task, animation frames, cross-thread posts. */
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "loop.h"

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                                                         \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)

static char order[64];
static uint64_t fake_now;
static uint64_t clock_fn(void *u)
{
    (void)u;
    return fake_now;
}

static rlw_val note(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)r;
    (void)self;
    (void)a;
    (void)n;
    size_t l = strlen(order);
    order[l] = (char)(uintptr_t)data;
    order[l + 1] = 0;
    return RLW_UNDEFINED;
}

static rlw_val note_then_micro(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    note(r, data, self, a, n);
    rlw_val res;
    rlw_val p = rlw_promise(r, &res, NULL);
    rlw_val m = rlw_function(r, note, (void *)'m');
    rlw_release(r, rlw_then(r, p, m, RLW_UNDEFINED));
    rlw_release(r, rlw_call(r, res, RLW_UNDEFINED, NULL, 0));
    rlw_release(r, m);
    rlw_release(r, res);
    rlw_release(r, p);
    return RLW_UNDEFINED;
}

static rlw_loop *g_loop;
static void *poster(void *arg)
{
    (void)arg;
    rlw_loop_post(g_loop, 'x', 0);
    return NULL;
}

static rlw_val on_message(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    (void)self;
    (void)n;
    size_t l = strlen(order);
    order[l] = (char)rlw_num(r, a[0]);
    order[l + 1] = 0;
    return RLW_UNDEFINED;
}

int main(void)
{
    rlw_realm *r = rlw_realm_new();
    rlw_loop *l = rlw_loop_new(r, clock_fn, NULL);
    g_loop = l;
    rlw_val a = rlw_function(r, note, (void *)'a');
    rlw_val b = rlw_function(r, note_then_micro, (void *)'b');
    rlw_val c = rlw_function(r, note, (void *)'c');
    rlw_val d = rlw_function(r, note, (void *)'d');
    rlw_loop_timeout(l, c, 30);
    rlw_loop_timeout(l, a, 10);
    uint32_t cancel = rlw_loop_timeout(l, d, 20);
    rlw_loop_timeout(l, b, 10);
    rlw_loop_clear_timeout(l, cancel);
    fake_now = 5;
    rlw_loop_run_once(l);
    CHECK(order[0] == 0);
    CHECK(rlw_loop_next_deadline(l) == 10);
    fake_now = 10;
    rlw_loop_run_once(l);
    CHECK(strcmp(order, "abm") == 0);
    fake_now = 100;
    rlw_loop_run_once(l);
    CHECK(strcmp(order, "abmc") == 0);

    order[0] = 0;
    rlw_val f1 = rlw_function(r, note, (void *)'1');
    rlw_val f2 = rlw_function(r, note, (void *)'2');
    rlw_loop_animation_frame(l, f1);
    rlw_loop_animation_frame(l, f2);
    rlw_loop_run_once(l);
    CHECK(order[0] == 0);
    rlw_loop_frame(l, 16.6);
    CHECK(strcmp(order, "12") == 0);
    rlw_loop_frame(l, 33.3);
    CHECK(strcmp(order, "12") == 0);

    order[0] = 0;
    rlw_val h = rlw_function(r, on_message, NULL);
    rlw_loop_on_message(l, h);
    pthread_t t;
    pthread_create(&t, NULL, poster, NULL);
    pthread_join(t, NULL);
    rlw_loop_post(l, 'y', 0);
    CHECK(rlw_loop_wait(l, 1000) == 1);
    rlw_loop_run_once(l);
    CHECK(strcmp(order, "xy") == 0);

    rlw_release(r, a);
    rlw_release(r, b);
    rlw_release(r, c);
    rlw_release(r, d);
    rlw_release(r, f1);
    rlw_release(r, f2);
    rlw_release(r, h);
    rlw_loop_free(l);
    CHECK(rlw_live(r) == 0);
    rlw_realm_free(r);
    printf("%s\n", fails ? "loop: FAILED" : "loop: ok");
    return fails != 0;
}
