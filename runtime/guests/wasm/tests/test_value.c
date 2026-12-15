/* The host value model of the wasm-bindgen interface: handles, strings, objects, arrays, functions, promises. */
#include <stdio.h>
#include <string.h>

#include "value.h"

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                                                         \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)

static rlw_val add(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    (void)self;
    double s = 0;
    for (unsigned i = 0; i < n; i++)
        s += rlw_num(r, a[i]);
    return rlw_number(r, s);
}

static int seen;
static rlw_val record(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)self;
    (void)n;
    seen = seen * 10 + (int)rlw_num(r, a[0]) + (data ? 100 : 0);
    return rlw_retain(r, a[0]);
}

static rlw_val doubled(rlw_realm *r, void *data, rlw_val self, const rlw_val *a, unsigned n)
{
    (void)data;
    (void)self;
    (void)n;
    return rlw_number(r, rlw_num(r, a[0]) * 2);
}

int main(void)
{
    rlw_realm *r = rlw_realm_new();
    CHECK(rlw_kind(r, RLW_UNDEFINED) == RLW_K_UNDEFINED);
    CHECK(rlw_kind(r, RLW_NULL) == RLW_K_NULL);
    CHECK(rlw_truthy(r, RLW_TRUE) && !rlw_truthy(r, RLW_FALSE));

    rlw_val s = rlw_string(r, "h\xc3\xa9llo", 6);
    size_t len;
    const char *p = rlw_str(r, s, &len);
    CHECK(len == 6 && memcmp(p, "h\xc3\xa9llo", 6) == 0);
    CHECK(rlw_kind(r, s) == RLW_K_STRING);

    rlw_val o = rlw_object(r);
    rlw_set(r, o, "width", rlw_number(r, 640));
    rlw_set(r, o, "label", rlw_retain(r, s));
    rlw_val w = rlw_get(r, o, "width");
    CHECK(rlw_num(r, w) == 640);
    rlw_release(r, w);
    CHECK(rlw_get(r, o, "missing") == RLW_UNDEFINED);
    rlw_set(r, o, "width", rlw_number(r, 800));
    w = rlw_get(r, o, "width");
    CHECK(rlw_num(r, w) == 800);
    rlw_release(r, w);

    rlw_val arr = rlw_array(r);
    for (int i = 0; i < 5; i++)
        rlw_push(r, arr, rlw_number(r, i));
    CHECK(rlw_length(r, arr) == 5);
    rlw_val property = rlw_get(r, arr, "length");
    CHECK(rlw_num(r, property) == 5);
    rlw_release(r, property);
    rlw_val e3 = rlw_index(r, arr, 3);
    CHECK(rlw_num(r, e3) == 3);
    rlw_release(r, e3);

    rlw_val f = rlw_function(r, add, NULL);
    rlw_val args[3] = {rlw_number(r, 1), rlw_number(r, 2), rlw_number(r, 4)};
    rlw_val sum = rlw_call(r, f, RLW_UNDEFINED, args, 3);
    CHECK(rlw_num(r, sum) == 7);

    unsigned live = rlw_live(r);
    rlw_val tmp = rlw_string(r, "x", 1);
    rlw_val tmp2 = rlw_retain(r, tmp);
    rlw_release(r, tmp);
    CHECK(rlw_kind(r, tmp2) == RLW_K_STRING);
    rlw_release(r, tmp2);
    CHECK(rlw_live(r) == live);

    rlw_val pr, res, rej;
    pr = rlw_promise(r, &res, &rej);
    rlw_val then_fn = rlw_function(r, doubled, NULL);
    rlw_val p2 = rlw_then(r, pr, then_fn, RLW_UNDEFINED);
    rlw_val rec = rlw_function(r, record, NULL);
    rlw_val p3 = rlw_then(r, p2, rec, RLW_UNDEFINED);
    rlw_val v21 = rlw_number(r, 21);
    rlw_call(r, res, RLW_UNDEFINED, &v21, 1);
    CHECK(seen == 0);
    rlw_run_microtasks(r);
    CHECK(seen == 42 / 10 * 10 + 2 || seen == 42);
    CHECK(rlw_promise_state(r, p3) == RLW_FULFILLED);

    seen = 0;
    rlw_val q, qres, qrej;
    q = rlw_promise(r, &qres, &qrej);
    rlw_val rec2 = rlw_function(r, record, (void *)1);
    rlw_val q2 = rlw_then(r, q, RLW_UNDEFINED, rec2);
    rlw_val v5 = rlw_number(r, 5);
    rlw_call(r, qrej, RLW_UNDEFINED, &v5, 1);
    rlw_run_microtasks(r);
    CHECK(seen == 105);
    CHECK(rlw_promise_state(r, q2) == RLW_FULFILLED);

    rlw_val chained, cres, crej;
    chained = rlw_promise(r, &cres, &crej);
    rlw_val inner, ires, irej;
    inner = rlw_promise(r, &ires, &irej);
    rlw_call(r, cres, RLW_UNDEFINED, &inner, 1);
    rlw_run_microtasks(r);
    CHECK(rlw_promise_state(r, chained) == RLW_PENDING);
    rlw_val v9 = rlw_number(r, 9);
    rlw_call(r, ires, RLW_UNDEFINED, &v9, 1);
    rlw_run_microtasks(r);
    CHECK(rlw_promise_state(r, chained) == RLW_FULFILLED);
    rlw_val cv = rlw_promise_value(r, chained);
    CHECK(rlw_num(r, cv) == 9);

    rlw_realm_free(r);
    printf("%s\n", fails ? "value: FAILED" : "value: ok");
    return fails != 0;
}
