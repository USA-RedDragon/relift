/**
 * @file ke.c
 * @brief The Ke time and IRQL exports and the Dbg output: the performance
 * counter at 3375000 Hz, the system time, the stall, IRQL raise and lower on
 * the one-core machine, DbgPrint to the machine's sink, and the bug check
 * and break point stops.
 */
#include "xbox_int.h"

#include <string.h>

#define A(i) xb_arg(k, (i))
#define MEM (k->mem)

static uint64_t perf_counter(const rl_xbox *m)
{
    uint64_t t = m->now;
    return t / 10000000u * RL_XBOX_PERF_HZ + t % 10000000u * RL_XBOX_PERF_HZ / 10000000u;
}

static int query_perf_counter(xb_call *k)
{
    xb_ret64(k, perf_counter(k->m));
    return RL_OK;
}

static int query_perf_frequency(xb_call *k)
{
    xb_ret64(k, RL_XBOX_PERF_HZ);
    return RL_OK;
}

static int query_system_time(xb_call *k)
{
    uint64_t t = k->m->sys_base + k->m->now;
    rl_st32(MEM, A(0), (uint32_t)t);
    rl_st32(MEM, A(0) + 4u, (uint32_t)(t >> 32));
    return RL_OK;
}

static int query_interrupt_time(xb_call *k)
{
    xb_ret64(k, xb_interrupt_time(k->m));
    return RL_OK;
}

static int stall(xb_call *k)
{
    k->m->now += (uint64_t)A(0) * 10u;
    return RL_OK;
}

static int get_irql(xb_call *k)
{
    xb_ret(k, k->m->irql);
    return RL_OK;
}

static int raise_to(xb_call *k, uint8_t to)
{
    uint8_t old = k->m->irql;
    if (to < old)
        return xb_stop(k, "%s to IRQL %u below the current IRQL %u", xb_exports[k->ordinal].name, to, old);
    k->m->irql = to;
    xb_ret(k, old);
    return RL_OK;
}

static int raise_irql(xb_call *k) { return raise_to(k, (uint8_t)A(0)); }
static int raise_dpc(xb_call *k) { return raise_to(k, 2); }
static int raise_synch(xb_call *k) { return raise_to(k, 28); }

static int lower_irql(xb_call *k)
{
    uint8_t to = (uint8_t)A(0);
    if (to > k->m->irql)
        return xb_stop(k, "KfLowerIrql to IRQL %u above the current IRQL %u", to, k->m->irql);
    k->m->irql = to;
    return RL_OK;
}

static int region(xb_call *k)
{
    (void)k;
    return RL_OK;
}

static int dbg_print(xb_call *k)
{
    char text[4096];
    size_t n = xb_format(MEM, A(0), k->esp + 8u, text, sizeof text);
    if (n >= sizeof text)
        n = sizeof text - 1;
    k->m->sink(k->m->sink_user, text, n);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int break_point(xb_call *k) { return xb_stop(k, "%s: the title hit a debugger break point", xb_exports[k->ordinal].name); }

static int bug_check(xb_call *k)
{
    if (k->ordinal == 96)
        return xb_stop(k, "KeBugCheckEx 0x%08x (0x%08x, 0x%08x, 0x%08x, 0x%08x)", A(0), A(1), A(2), A(3), A(4));
    return xb_stop(k, "KeBugCheck 0x%08x", A(0));
}

static int rtl_assert(xb_call *k)
{
    char what[256], file[256], msg[256];
    xb_cstr(MEM, A(0), what, sizeof what);
    xb_cstr(MEM, A(1), file, sizeof file);
    if (A(3))
        xb_cstr(MEM, A(3), msg, sizeof msg);
    else
        msg[0] = 0;
    return xb_stop(k, "RtlAssert: %s at %s:%u%s%s", what, file, A(2), msg[0] ? ": " : "", msg);
}

static int rtl_rip(xb_call *k)
{
    char a[256], b[256], c[256];
    xb_cstr(MEM, A(0), a, sizeof a);
    xb_cstr(MEM, A(1), b, sizeof b);
    xb_cstr(MEM, A(2), c, sizeof c);
    return xb_stop(k, "RtlRip: %s %s %s", a, b, c);
}

static int raise_status(xb_call *k) { return xb_stop(k, "%s 0x%08x: exceptions are not implemented yet", xb_exports[k->ordinal].name, A(0)); }

static int ex_compare_exchange64(xb_call *k)
{
    uint32_t dst = A(0), xp = A(1), cp = A(2);
    uint64_t cur = rl_ld32(MEM, dst) | (uint64_t)rl_ld32(MEM, dst + 4u) << 32;
    uint64_t cmp = rl_ld32(MEM, cp) | (uint64_t)rl_ld32(MEM, cp + 4u) << 32;
    if (cur == cmp) {
        rl_st32(MEM, dst, rl_ld32(MEM, xp));
        rl_st32(MEM, dst + 4u, rl_ld32(MEM, xp + 4u));
    }
    xb_ret64(k, cur);
    return RL_OK;
}

static int i_compare_exchange(xb_call *k)
{
    uint32_t dst = A(0), x = A(1), cmp = A(2), cur = rl_ld32(MEM, dst);
    if (cur == cmp)
        rl_st32(MEM, dst, x);
    xb_ret(k, cur);
    return RL_OK;
}

static int i_add(xb_call *k, uint32_t a, uint32_t d, bool give_new)
{
    uint32_t cur = rl_ld32(MEM, a);
    rl_st32(MEM, a, cur + d);
    xb_ret(k, give_new ? cur + d : cur);
    return RL_OK;
}

static int i_decrement(xb_call *k) { return i_add(k, A(0), (uint32_t)-1, true); }
static int i_increment(xb_call *k) { return i_add(k, A(0), 1, true); }
static int i_exchange_add(xb_call *k) { return i_add(k, A(0), A(1), false); }

static int i_exchange(xb_call *k)
{
    uint32_t a = A(0), cur = rl_ld32(MEM, a);
    rl_st32(MEM, a, A(1));
    xb_ret(k, cur);
    return RL_OK;
}

static int i_add_large_statistic(xb_call *k)
{
    uint32_t a = A(0);
    uint64_t v = (rl_ld32(MEM, a) | (uint64_t)rl_ld32(MEM, a + 4u) << 32) + A(1);
    rl_st32(MEM, a, (uint32_t)v);
    rl_st32(MEM, a + 4u, (uint32_t)(v >> 32));
    return RL_OK;
}

const xb_impl_row xb_ke_impls[] = {
    {5, break_point},
    {6, break_point},
    {8, dbg_print},
    {21, ex_compare_exchange64},
    {20, i_add_large_statistic},
    {26, raise_status},
    {27, raise_status},
    {51, i_compare_exchange},
    {52, i_decrement},
    {53, i_increment},
    {54, i_exchange},
    {55, i_exchange_add},
    {95, bug_check},
    {96, bug_check},
    {101, region},
    {103, get_irql},
    {122, region},
    {125, query_interrupt_time},
    {126, query_perf_counter},
    {127, query_perf_frequency},
    {128, query_system_time},
    {129, raise_dpc},
    {130, raise_synch},
    {151, stall},
    {160, raise_irql},
    {161, lower_irql},
    {264, rtl_assert},
    {302, raise_status},
    {303, raise_status},
    {352, rtl_rip},
    {0, NULL},
};