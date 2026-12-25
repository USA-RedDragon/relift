/**
 * @file rtl.c
 * @brief The Rtl exports: counted strings (STRING, UNICODE_STRING), memory
 * fills and compares, byte swaps, integer conversions, the printf family,
 * and critical sections on the one-core machine.
 */
#include "xbox_int.h"

#include <ctype.h>
#include <string.h>

#define A(i) xb_arg(k, (i))
#define MEM (k->mem)

static uint16_t s_len(const xb_call *k, uint32_t s) { return rl_ld16(MEM, s); }
static uint16_t s_max(const xb_call *k, uint32_t s) { return rl_ld16(MEM, s + 2u); }
static uint32_t s_buf(const xb_call *k, uint32_t s) { return rl_ld32(MEM, s + 4u); }

static void s_set(xb_call *k, uint32_t s, uint16_t len, uint16_t max, uint32_t buf)
{
    rl_st16(MEM, s, len);
    rl_st16(MEM, s + 2u, max);
    rl_st32(MEM, s + 4u, buf);
}

static int init_ansi(xb_call *k)
{
    uint32_t dst = A(0), src = A(1);
    size_t n = 0;
    if (src)
        while (n < 0xFFFEu && MEM[src + n])
            n++;
    s_set(k, dst, (uint16_t)n, (uint16_t)(src ? n + 1u : 0u), src);
    return RL_OK;
}

static int init_unicode(xb_call *k)
{
    uint32_t dst = A(0), src = A(1);
    uint32_t n = 0;
    if (src)
        while (n < 0x7FFEu && rl_ld16(MEM, src + 2u * n))
            n++;
    s_set(k, dst, (uint16_t)(2u * n), (uint16_t)(src ? 2u * n + 2u : 0u), src);
    return RL_OK;
}

static int copy_string(xb_call *k)
{
    uint32_t dst = A(0), src = A(1);
    if (!src) {
        rl_st16(MEM, dst, 0);
        return RL_OK;
    }
    uint16_t n = s_len(k, src) < s_max(k, dst) ? s_len(k, src) : s_max(k, dst);
    memmove(MEM + s_buf(k, dst), MEM + s_buf(k, src), n);
    rl_st16(MEM, dst, n);
    return RL_OK;
}

static int copy_unicode(xb_call *k)
{
    uint32_t dst = A(0), src = A(1);
    if (!src) {
        rl_st16(MEM, dst, 0);
        return RL_OK;
    }
    uint16_t n = s_len(k, src) < s_max(k, dst) ? s_len(k, src) : s_max(k, dst);
    n &= (uint16_t)~1u;
    memmove(MEM + s_buf(k, dst), MEM + s_buf(k, src), n);
    rl_st16(MEM, dst, n);
    if (n + 2u <= s_max(k, dst))
        rl_st16(MEM, s_buf(k, dst) + n, 0);
    return RL_OK;
}

static int32_t compare(const xb_call *k, uint32_t a, uint32_t b, bool ci, unsigned unit)
{
    uint32_t la = s_len(k, a) / unit, lb = s_len(k, b) / unit, n = la < lb ? la : lb;
    uint32_t ba = s_buf(k, a), bb = s_buf(k, b);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t ca = unit == 1 ? MEM[ba + i] : rl_ld16(MEM, ba + 2u * i);
        uint32_t cb = unit == 1 ? MEM[bb + i] : rl_ld16(MEM, bb + 2u * i);
        if (ci) {
            ca = ca < 0x80 ? (uint32_t)toupper((int)ca) : ca;
            cb = cb < 0x80 ? (uint32_t)toupper((int)cb) : cb;
        }
        if (ca != cb)
            return (int32_t)ca - (int32_t)cb;
    }
    return (int32_t)la - (int32_t)lb;
}

static int compare_string(xb_call *k)
{
    xb_ret(k, (uint32_t)compare(k, A(0), A(1), (uint8_t)A(2) != 0, 1));
    return RL_OK;
}

static int equal_string(xb_call *k)
{
    xb_ret(k, s_len(k, A(0)) == s_len(k, A(1)) && compare(k, A(0), A(1), (uint8_t)A(2) != 0, 1) == 0);
    return RL_OK;
}

static int compare_unicode(xb_call *k)
{
    xb_ret(k, (uint32_t)compare(k, A(0), A(1), (uint8_t)A(2) != 0, 2));
    return RL_OK;
}

static int equal_unicode(xb_call *k)
{
    xb_ret(k, s_len(k, A(0)) == s_len(k, A(1)) && compare(k, A(0), A(1), (uint8_t)A(2) != 0, 2) == 0);
    return RL_OK;
}

static uint32_t pool_alloc(xb_call *k, uint32_t bytes)
{
    int64_t p = xb_pages_alloc(k->m, (bytes + XB_PAGE - 1u) / XB_PAGE, 0, XB_PAGES - 1u, 1, true, XB_PG_POOL);
    return p < 0 ? 0 : RL_XBOX_RAM_MIRROR + (uint32_t)p * XB_PAGE;
}

static int ansi_to_unicode(xb_call *k)
{
    uint32_t dst = A(0), src = A(1);
    bool alloc = (uint8_t)A(2) != 0;
    uint32_t n = s_len(k, src), need = 2u * n + 2u;
    if (need > 0xFFFEu) {
        xb_ret(k, XB_STATUS_INVALID_PARAMETER);
        return RL_OK;
    }
    if (alloc) {
        uint32_t buf = pool_alloc(k, need);
        if (!buf) {
            xb_ret(k, XB_STATUS_NO_MEMORY);
            return RL_OK;
        }
        s_set(k, dst, 0, (uint16_t)need, buf);
    } else if (s_max(k, dst) < 2u * n) {
        xb_ret(k, XB_STATUS_BUFFER_TOO_SMALL);
        return RL_OK;
    }
    uint32_t out = s_buf(k, dst), in = s_buf(k, src);
    for (uint32_t i = 0; i < n; i++)
        rl_st16(MEM, out + 2u * i, MEM[in + i]);
    if (2u * n + 2u <= s_max(k, dst))
        rl_st16(MEM, out + 2u * n, 0);
    rl_st16(MEM, dst, (uint16_t)(2u * n));
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int unicode_to_ansi(xb_call *k)
{
    uint32_t dst = A(0), src = A(1);
    bool alloc = (uint8_t)A(2) != 0;
    uint32_t n = s_len(k, src) / 2u, need = n + 1u;
    if (alloc) {
        uint32_t buf = pool_alloc(k, need);
        if (!buf) {
            xb_ret(k, XB_STATUS_NO_MEMORY);
            return RL_OK;
        }
        s_set(k, dst, 0, (uint16_t)need, buf);
    } else if (s_max(k, dst) < n) {
        xb_ret(k, XB_STATUS_BUFFER_TOO_SMALL);
        return RL_OK;
    }
    uint32_t out = s_buf(k, dst), in = s_buf(k, src);
    for (uint32_t i = 0; i < n; i++) {
        uint16_t ch = rl_ld16(MEM, in + 2u * i);
        MEM[out + i] = ch < 0x100 ? (uint8_t)ch : (uint8_t)'?';
    }
    if (n + 1u <= s_max(k, dst))
        MEM[out + n] = 0;
    rl_st16(MEM, dst, (uint16_t)n);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int free_string(xb_call *k)
{
    uint32_t s = A(0), buf = s_buf(k, s);
    if (buf)
        xb_pages_free(k->m, xb_page_of(buf), XB_PG_POOL);
    s_set(k, s, 0, 0, 0);
    return RL_OK;
}

static int compare_memory(xb_call *k)
{
    uint32_t a = A(0), b = A(1), n = A(2), i = 0;
    while (i < n && MEM[a + i] == MEM[b + i])
        i++;
    xb_ret(k, i);
    return RL_OK;
}

static int compare_memory_ulong(xb_call *k)
{
    uint32_t a = A(0), n = A(1) & ~3u, v = A(2), i = 0;
    while (i < n && rl_ld32(MEM, a + i) == v)
        i += 4u;
    xb_ret(k, i);
    return RL_OK;
}

static int fill_memory(xb_call *k)
{
    memset(MEM + A(0), (int)(uint8_t)A(2), A(1));
    return RL_OK;
}

static int fill_memory_ulong(xb_call *k)
{
    uint32_t a = A(0), n = A(1) & ~3u, v = A(2);
    for (uint32_t i = 0; i < n; i += 4u)
        rl_st32(MEM, a + i, v);
    return RL_OK;
}

static int move_memory(xb_call *k)
{
    memmove(MEM + A(0), MEM + A(1), A(2));
    return RL_OK;
}

static int zero_memory(xb_call *k)
{
    memset(MEM + A(0), 0, A(1));
    return RL_OK;
}

static int ulong_swap(xb_call *k)
{
    uint32_t v = A(0);
    xb_ret(k, (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24));
    return RL_OK;
}

static int ushort_swap(xb_call *k)
{
    uint32_t v = A(0) & 0xFFFFu;
    xb_ret(k, ((v >> 8) | (v << 8)) & 0xFFFFu);
    return RL_OK;
}

static int upper_char(xb_call *k)
{
    xb_ret(k, (uint32_t)toupper((int)(uint8_t)A(0)));
    return RL_OK;
}

static int lower_char(xb_call *k)
{
    xb_ret(k, (uint32_t)tolower((int)(uint8_t)A(0)));
    return RL_OK;
}

static int upcase_unicode_char(xb_call *k)
{
    uint32_t ch = A(0) & 0xFFFFu;
    xb_ret(k, ch < 0x80 ? (uint32_t)toupper((int)ch) : ch);
    return RL_OK;
}

static int downcase_unicode_char(xb_call *k)
{
    uint32_t ch = A(0) & 0xFFFFu;
    xb_ret(k, ch < 0x80 ? (uint32_t)tolower((int)ch) : ch);
    return RL_OK;
}

static int char_to_integer(xb_call *k)
{
    uint32_t s = A(0), base = A(1), out = A(2), v = 0;
    while (MEM[s] == ' ' || MEM[s] == '\t')
        s++;
    bool neg = MEM[s] == '-';
    if (MEM[s] == '-' || MEM[s] == '+')
        s++;
    if (base == 0) {
        base = 10;
        if (MEM[s] == '0' && (MEM[s + 1] == 'x' || MEM[s + 1] == 'o' || MEM[s + 1] == 'b')) {
            base = MEM[s + 1] == 'x' ? 16 : MEM[s + 1] == 'o' ? 8 : 2;
            s += 2;
        }
    } else if (base != 2 && base != 8 && base != 10 && base != 16) {
        xb_ret(k, XB_STATUS_INVALID_PARAMETER);
        return RL_OK;
    }
    for (;; s++) {
        int ch = tolower(MEM[s]);
        uint32_t d = ch >= '0' && ch <= '9' ? (uint32_t)(ch - '0') : ch >= 'a' && ch <= 'f' ? (uint32_t)(ch - 'a' + 10) : 99;
        if (d >= base)
            break;
        v = v * base + d;
    }
    rl_st32(MEM, out, neg ? (uint32_t)-v : v);
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int integer_to_char(xb_call *k)
{
    uint32_t v = A(0), base = A(1), len = A(2), out = A(3);
    if (base == 0)
        base = 10;
    if (base != 2 && base != 8 && base != 10 && base != 16) {
        xb_ret(k, XB_STATUS_INVALID_PARAMETER);
        return RL_OK;
    }
    char digits[40];
    int n = 0;
    do {
        uint32_t d = v % base;
        digits[n++] = (char)(d < 10 ? '0' + d : 'A' + d - 10);
        v /= base;
    } while (v);
    if ((uint32_t)n > len) {
        xb_ret(k, XB_STATUS_BUFFER_TOO_SMALL);
        return RL_OK;
    }
    for (int i = 0; i < n; i++)
        MEM[out + (uint32_t)i] = (uint8_t)digits[n - 1 - i];
    if ((uint32_t)n < len)
        MEM[out + (uint32_t)n] = 0;
    xb_ret(k, XB_STATUS_SUCCESS);
    return RL_OK;
}

static int status_to_dos(xb_call *k)
{
    static const uint32_t map[][2] = {
        {XB_STATUS_SUCCESS, 0},     {XB_STATUS_UNSUCCESSFUL, 31},   {XB_STATUS_INVALID_PARAMETER, 87},
        {XB_STATUS_NO_MEMORY, 8},   {XB_STATUS_BUFFER_TOO_SMALL, 122}, {XB_STATUS_CONFLICTING_ADDRESSES, 487},
        {0xC0000034u, 2},           {0xC000003Au, 3},               {0xC0000022u, 5},
        {0xC0000008u, 6},           {0xC0000035u, 183},             {0x80000005u, 234},
        {0xC0000011u, 38},          {0x00000103u, 997},
    };
    uint32_t s = A(0);
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (map[i][0] == s) {
            xb_ret(k, map[i][1]);
            return RL_OK;
        }
    xb_ret(k, 317);
    return RL_OK;
}

static int extended_multiply(xb_call *k)
{
    int64_t a = (int64_t)((uint64_t)A(0) | (uint64_t)A(1) << 32);
    xb_ret64(k, (uint64_t)(a * (int32_t)A(2)));
    return RL_OK;
}

static int extended_divide(xb_call *k)
{
    uint64_t a = (uint64_t)A(0) | (uint64_t)A(1) << 32;
    uint32_t d = A(2), rem = A(3);
    if (d == 0)
        return xb_stop(k, "RtlExtendedLargeIntegerDivide by zero");
    if (rem)
        rl_st32(MEM, rem, (uint32_t)(a % d));
    xb_ret64(k, a / d);
    return RL_OK;
}

static int format_to(xb_call *k, uint32_t out, uint32_t cap, uint32_t fmt, uint32_t args)
{
    char text[4096];
    size_t n = xb_format(MEM, fmt, args, text, sizeof text);
    if (n >= sizeof text)
        n = sizeof text - 1;
    if (cap != 0xFFFFFFFFu && n >= cap) {
        if (cap) {
            memcpy(MEM + out, text, cap);
        }
        xb_ret(k, (uint32_t)-1);
        return RL_OK;
    }
    memcpy(MEM + out, text, n + 1);
    xb_ret(k, (uint32_t)n);
    return RL_OK;
}

static int r_sprintf(xb_call *k) { return format_to(k, A(0), 0xFFFFFFFFu, A(1), k->esp + 12u); }
static int r_snprintf(xb_call *k) { return format_to(k, A(0), A(1), A(2), k->esp + 16u); }
static int r_vsprintf(xb_call *k) { return format_to(k, A(0), 0xFFFFFFFFu, A(1), A(2)); }
static int r_vsnprintf(xb_call *k) { return format_to(k, A(0), A(1), A(2), A(3)); }

static uint32_t current_thread(void) { return xb_current_kthread(xb_m); }

static void cs_init(xb_call *k, uint32_t cs)
{
    rl_st8(MEM, cs, 1);
    rl_st8(MEM, cs + 1u, 0);
    rl_st8(MEM, cs + 2u, 4);
    rl_st8(MEM, cs + 3u, 0);
    rl_st32(MEM, cs + 4u, 0);
    rl_st32(MEM, cs + 8u, cs + 8u);
    rl_st32(MEM, cs + 12u, cs + 8u);
    rl_st32(MEM, cs + 16u, (uint32_t)-1);
    rl_st32(MEM, cs + 20u, 0);
    rl_st32(MEM, cs + 24u, 0);
}

static int cs_initialize(xb_call *k)
{
    cs_init(k, A(0));
    return RL_OK;
}

static int cs_take(xb_call *k, uint32_t cs, bool try_only)
{
    uint32_t self = current_thread(), owner = rl_ld32(MEM, cs + 24u);
    int32_t lock = (int32_t)rl_ld32(MEM, cs + 16u);
    if (lock >= 0 && owner != self && try_only) {
        xb_ret(k, 0);
        return RL_OK;
    }
    rl_st32(MEM, cs + 16u, (uint32_t)(lock + 1));
    if (lock >= 0 && owner != self) {
        uint32_t st;
        if (xb_wait_one(k, cs, &st) != RL_OK)
            return RL_PENDING;
        owner = 0;
    }
    if (owner == self)
        rl_st32(MEM, cs + 20u, rl_ld32(MEM, cs + 20u) + 1u);
    else {
        rl_st32(MEM, cs + 24u, self);
        rl_st32(MEM, cs + 20u, 1);
    }
    xb_ret(k, 1);
    return RL_OK;
}

static int cs_enter(xb_call *k) { return cs_take(k, A(0), false); }
static int cs_try(xb_call *k) { return cs_take(k, A(0), true); }

static int cs_leave(xb_call *k)
{
    uint32_t cs = A(0), rec = rl_ld32(MEM, cs + 20u);
    if (rl_ld32(MEM, cs + 24u) != current_thread() || rec == 0)
        return xb_stop(k, "RtlLeaveCriticalSection of 0x%08x by a thread that does not own it", cs);
    rl_st32(MEM, cs + 20u, rec - 1u);
    int32_t lock = (int32_t)rl_ld32(MEM, cs + 16u) - 1;
    rl_st32(MEM, cs + 16u, (uint32_t)lock);
    if (rec == 1u) {
        rl_st32(MEM, cs + 24u, 0);
        if (lock >= 0)
            xb_set_event(k->m, cs);
    }
    return RL_OK;
}

const xb_impl_row xb_rtl_impls[] = {
    {260, ansi_to_unicode},
    {268, compare_memory},
    {269, compare_memory_ulong},
    {270, compare_string},
    {271, compare_unicode},
    {272, copy_string},
    {273, copy_unicode},
    {275, downcase_unicode_char},
    {277, cs_enter},
    {278, cs_enter},
    {279, equal_string},
    {280, equal_unicode},
    {281, extended_multiply},
    {282, extended_divide},
    {284, fill_memory},
    {285, fill_memory_ulong},
    {286, free_string},
    {287, free_string},
    {289, init_ansi},
    {290, init_unicode},
    {291, cs_initialize},
    {292, integer_to_char},
    {294, cs_leave},
    {295, cs_leave},
    {296, lower_char},
    {298, move_memory},
    {301, status_to_dos},
    {306, cs_try},
    {307, ulong_swap},
    {308, unicode_to_ansi},
    {313, upcase_unicode_char},
    {316, upper_char},
    {318, ushort_swap},
    {320, zero_memory},
    {361, r_snprintf},
    {362, r_sprintf},
    {363, r_vsnprintf},
    {364, r_vsprintf},
    {267, char_to_integer},
    {0, NULL},
};