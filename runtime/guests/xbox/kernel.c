/**
 * @file kernel.c
 * @brief The xboxkrnl exports by ordinal: the kernel stubs lifted code calls
 * through a title's thunk table, the argument fetch of the stdcall, fastcall
 * and cdecl exports, the kernel data page of the exported variables, the
 * binding of a thunk table, and the stop at an export with no implementation.
 */
#include "xbox_int.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static xb_impl *impls[RL_XBOX_ORDINALS + 1];

static const struct {
    uint16_t ordinal;
    uint16_t off;
} data_offsets[] = {
    {16, XB_KD_OBJTYPES + 0x000},  {22, XB_KD_OBJTYPES + 0x040},  {30, XB_KD_OBJTYPES + 0x080},
    {31, XB_KD_OBJTYPES + 0x0C0},  {64, XB_KD_OBJTYPES + 0x100},  {70, XB_KD_OBJTYPES + 0x140},
    {71, XB_KD_OBJTYPES + 0x180},  {240, XB_KD_OBJTYPES + 0x1C0}, {249, XB_KD_OBJTYPES + 0x200},
    {259, XB_KD_OBJTYPES + 0x240}, {102, XB_KD_MISC + 0x000},     {162, XB_KD_MISC + 0x080},
    {357, XB_KD_MISC + 0x100},     {245, XB_KD_MISC + 0x200},     {40, XB_KD_CACHEPARTS},
    {41, XB_KD_DISKMODEL},         {42, XB_KD_DISKSERIAL},        {88, XB_KD_KDENABLED},
    {89, XB_KD_KDNOTPRESENT},      {120, XB_KD_INTTIME},          {154, XB_KD_SYSTIME},
    {156, XB_KD_TICK},             {157, XB_KD_TIMEINC},          {164, XB_KD_LAUNCH},
    {321, XB_KD_EEPROMKEY},        {322, XB_KD_HWINFO},           {323, XB_KD_HDKEY},
    {324, XB_KD_KRNLVER},          {325, XB_KD_SIGKEY},           {326, XB_KD_IMAGENAME},
    {353, XB_KD_LANKEY},           {354, XB_KD_ALTKEYS},          {355, XB_KD_PUBKEY},
    {356, XB_KD_SMCVIDEO},
};

static const char disk_serial[] = "RELIFT0000000000";
static const char disk_model[] = "RELIFT VIRTUAL DISK";
static const char image_name[] = "\\Device\\CdRom0\\default.xbe";

static void put_string(uint8_t *mem, uint32_t at, uint32_t text, const char *s, size_t n)
{
    memcpy(mem + text, s, n);
    rl_st16(mem, at, (uint16_t)(n - 1u));
    rl_st16(mem, at + 2u, (uint16_t)n);
    rl_st32(mem, at + 4u, text);
}

void xb_kernel_init(rl_xbox *m)
{
    const xb_impl_row *groups[] = {xb_rtl_impls, xb_mm_impls, xb_ke_impls, xb_hal_impls, xb_ps_impls,
                                    xb_interrupt_impls, xb_xc_impls};
    for (size_t g = 0; g < sizeof groups / sizeof groups[0]; g++)
        for (const xb_impl_row *r = groups[g]; r->fn; r++)
            if (r->ordinal <= RL_XBOX_ORDINALS)
                impls[r->ordinal] = r->fn;
    uint8_t *mem = m->vm.base;
    const uint32_t kd = RL_XBOX_KDATA;
    memset(mem + kd, 0, 0x2000);
    rl_st32(mem, kd + XB_KD_TIMEINC, 10000u);
    rl_st16(mem, kd + XB_KD_KRNLVER, 1);
    rl_st16(mem, kd + XB_KD_KRNLVER + 2u, 0);
    rl_st16(mem, kd + XB_KD_KRNLVER + 4u, 5838);
    rl_st16(mem, kd + XB_KD_KRNLVER + 6u, 1);
    rl_st32(mem, kd + XB_KD_LAUNCH, 0);
    put_string(mem, kd + XB_KD_DISKSERIAL, kd + XB_KD_SERIALTEXT, disk_serial, sizeof disk_serial);
    put_string(mem, kd + XB_KD_DISKMODEL, kd + XB_KD_MODELTEXT, disk_model, sizeof disk_model);
    put_string(mem, kd + XB_KD_IMAGENAME, kd + XB_KD_IMAGETEXT, image_name, sizeof image_name);
    rl_st32(mem, kd + XB_KD_CACHEPARTS, 3);
    rl_st8(mem, kd + XB_KD_KDNOTPRESENT, 1);
    xb_time_refresh(m);
}

const char *rl_xbox_export_name(uint32_t ordinal)
{
    return ordinal <= RL_XBOX_ORDINALS ? xb_exports[ordinal].name : NULL;
}

static int data_offset(uint32_t ordinal)
{
    for (size_t i = 0; i < sizeof data_offsets / sizeof data_offsets[0]; i++)
        if (data_offsets[i].ordinal == ordinal)
            return data_offsets[i].off;
    return -1;
}

uint32_t rl_xbox_export_addr(uint32_t ordinal)
{
    if (ordinal == 0 || ordinal > RL_XBOX_ORDINALS || xb_exports[ordinal].conv == XB_NONE)
        return 0;
    if (xb_exports[ordinal].conv == XB_DATA) {
        int off = data_offset(ordinal);
        return off < 0 ? 0 : RL_XBOX_KDATA + (uint32_t)off;
    }
    return RL_XBOX_KSTUBS + ordinal * RL_XBOX_KSTUB_SIZE;
}

bool rl_xbox_export_served(uint32_t ordinal)
{
    if (ordinal == 0 || ordinal > RL_XBOX_ORDINALS)
        return false;
    if (xb_exports[ordinal].conv == XB_DATA)
        return data_offset(ordinal) >= 0;
    return impls[ordinal] != NULL;
}

int rl_xbox_bind_thunks(rl_xbox *m, uint32_t table)
{
    uint8_t *mem = m->vm.base;
    int n = 0;
    for (uint32_t at = table; rl_xbox_is_ram(at, 4); at += 4u, n++) {
        uint32_t v = rl_ld32(mem, at & RL_XBOX_PHYS_MASK);
        if (v == 0)
            return n;
        if (!(v & 0x80000000u))
            continue;
        uint32_t ordinal = v & 0x7FFFFFFFu, addr = rl_xbox_export_addr(ordinal);
        if (!addr) {
            snprintf(m->last_stop, sizeof m->last_stop, "thunk slot %d at 0x%08x names kernel ordinal %u, which no kernel exports",
                     n, at, ordinal);
            rl_log(RL_LOG_ERROR, "xbox", "%s", m->last_stop);
            return -1;
        }
        rl_st32(mem, at & RL_XBOX_PHYS_MASK, addr);
    }
    return n;
}

uint32_t xb_arg(const xb_call *k, unsigned i)
{
    if (k->conv == XB_FAST) {
        if (i == 0)
            return k->c->r[1];
        if (i == 1)
            return k->c->r[2];
        i -= 2;
    }
    return rl_ld32(k->mem, k->esp + 4u + 4u * i);
}

int xb_stop(xb_call *k, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(k->m->last_stop, sizeof k->m->last_stop, fmt, ap);
    va_end(ap);
    uint32_t code = rl_stop_code(k->c, "xbox", "%s", k->m->last_stop);
    return rl_pend_exit_process(k->c, code);
}

static unsigned pops(const xb_export *e)
{
    if (e->conv == XB_STD)
        return e->arg_bytes;
    if (e->conv == XB_FAST)
        return e->arg_bytes > 8 ? e->arg_bytes - 8u : 0u;
    return 0;
}

uint64_t rl_xbox_kcall(rl_ctx *c, uint8_t *mem, uint32_t ordinal)
{
    if (!xb_m)
        return (uint64_t)rl_guest_fatal(c, "xbox", "kernel export %u called with no Xbox machine", ordinal);
    xb_call k = {.c = c, .mem = mem, .m = xb_m, .ordinal = ordinal, .esp = c->r[4]};
    if (ordinal == 0 || ordinal > RL_XBOX_ORDINALS)
        return (uint64_t)xb_stop(&k, "kernel ordinal %u is outside the export table (1 to %u)", ordinal, RL_XBOX_ORDINALS);
    const xb_export *e = &xb_exports[ordinal];
    k.conv = e->conv;
    if (!impls[ordinal])
        return (uint64_t)xb_stop(&k, "kernel export %u (%s) is not implemented", ordinal, e->name ? e->name : "unused");
    xb_time_refresh(k.m);
    static int trace = -1;
    if (trace < 0)
        trace = getenv("RELIFT_XBOX_TRACE") != NULL;
    uint32_t ret = rl_ld32(mem, k.esp);
    if (impls[ordinal](&k) != RL_OK)
        return RL_PENDING;
    if (trace)
        fprintf(stderr, "xbox: %s (%u) from 0x%08x -> 0x%08x\n", e->name, ordinal, ret, k.eax);
    c->r[0] = k.eax;
    c->r[2] = k.edx;
    xb_dispatch_point(k.m);
    return tg_i386_return(c, mem, pops(e));
}

uint64_t xb_interrupt_time(const rl_xbox *m) { return m->now; }

uint64_t xb_system_time(void)
{
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC)
        return 0;
    return (uint64_t)ts.tv_sec * 10000000u + (uint64_t)ts.tv_nsec / 100u + 116444736000000000ull;
}

static void put_ksystem_time(uint8_t *mem, uint32_t at, uint64_t v)
{
    rl_st32(mem, at + 8u, (uint32_t)(v >> 32));
    rl_st32(mem, at, (uint32_t)v);
    rl_st32(mem, at + 4u, (uint32_t)(v >> 32));
}

void xb_time_refresh(rl_xbox *m)
{
    uint8_t *mem = m->vm.base;
    uint64_t t = xb_interrupt_time(m);
    rl_st32(mem, RL_XBOX_KDATA + XB_KD_TICK, (uint32_t)(t / 10000u));
    put_ksystem_time(mem, RL_XBOX_KDATA + XB_KD_INTTIME, t);
    put_ksystem_time(mem, RL_XBOX_KDATA + XB_KD_SYSTIME, m->sys_base + t);
}

static bool readable(uint32_t va, uint32_t len)
{
    return rl_xbox_is_ram(va, len) ||
           (va >= RL_XBOX_KDATA && va - RL_XBOX_KDATA < 0x2000u && len <= 0x2000u - (va - RL_XBOX_KDATA));
}

size_t xb_cstr(const uint8_t *mem, uint32_t va, char *out, size_t cap)
{
    size_t n = 0;
    if (cap == 0)
        return 0;
    while (n + 1 < cap && readable(va + (uint32_t)n, 1)) {
        char ch = (char)mem[va + (uint32_t)n];
        if (!ch)
            break;
        out[n++] = ch;
    }
    out[n] = 0;
    return n;
}

static size_t wstr(const uint8_t *mem, uint32_t va, uint32_t max, char *out, size_t cap)
{
    size_t n = 0;
    if (cap == 0)
        return 0;
    for (uint32_t i = 0; i < max && n + 1 < cap && readable(va + 2u * i, 2); i++) {
        uint16_t ch = rl_ld16(mem, va + 2u * i);
        if (!ch)
            break;
        out[n++] = ch < 0x80 ? (char)ch : '?';
    }
    out[n] = 0;
    return n;
}

static void emit(char *out, size_t cap, size_t *n, const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++, (*n)++)
        if (*n + 1 < cap)
            out[*n] = s[i];
}

size_t xb_format(const uint8_t *mem, uint32_t fmt, uint32_t args, char *out, size_t cap)
{
    char f[1024];
    xb_cstr(mem, fmt, f, sizeof f);
    size_t n = 0;
    for (const char *p = f; *p;) {
        if (*p != '%') {
            emit(out, cap, &n, p++, 1);
            continue;
        }
        char spec[64];
        size_t sl = 0;
        spec[sl++] = *p++;
        while (*p && strchr("-+ #0", *p) && sl < 8)
            spec[sl++] = *p++;
        if (*p == '*') {
            sl += (size_t)snprintf(spec + sl, 12, "%d", (int)rl_ld32(mem, args));
            args += 4u;
            p++;
        }
        while (*p >= '0' && *p <= '9' && sl < 16)
            spec[sl++] = *p++;
        if (*p == '.') {
            spec[sl++] = *p++;
            if (*p == '*') {
                sl += (size_t)snprintf(spec + sl, 12, "%d", (int)rl_ld32(mem, args));
                args += 4u;
                p++;
            }
            while (*p >= '0' && *p <= '9' && sl < 24)
                spec[sl++] = *p++;
        }
        int wide = 0;
        if (p[0] == 'l' && p[1] == 'l') {
            wide = 1;
            p += 2;
        } else if (p[0] == 'I' && p[1] == '6' && p[2] == '4') {
            wide = 1;
            p += 3;
        } else {
            while (*p == 'h' || *p == 'l' || *p == 'w')
                p++;
        }
        char conv = *p ? *p++ : 0;
        char piece[1100], text[1024];
        int len = 0;
        switch (conv) {
        case 'd':
        case 'i':
        case 'u':
        case 'x':
        case 'X':
        case 'o': {
            uint64_t v = rl_ld32(mem, args);
            if (wide)
                v |= (uint64_t)rl_ld32(mem, args + 4u) << 32;
            args += wide ? 8u : 4u;
            memcpy(spec + sl, "ll", 2);
            spec[sl + 2] = conv;
            spec[sl + 3] = 0;
            if (conv == 'd' || conv == 'i')
                len = snprintf(piece, sizeof piece, spec, wide ? (long long)v : (long long)(int32_t)v);
            else
                len = snprintf(piece, sizeof piece, spec, (unsigned long long)v);
            break;
        }
        case 'p':
            len = snprintf(piece, sizeof piece, "%08X", rl_ld32(mem, args));
            args += 4u;
            break;
        case 'c':
            spec[sl] = 'c';
            spec[sl + 1] = 0;
            len = snprintf(piece, sizeof piece, spec, (int)(uint8_t)rl_ld32(mem, args));
            args += 4u;
            break;
        case 's':
        case 'S':
        case 'Z': {
            uint32_t a = rl_ld32(mem, args);
            args += 4u;
            if (!a)
                snprintf(text, sizeof text, "(null)");
            else if (conv == 's')
                xb_cstr(mem, a, text, sizeof text);
            else if (conv == 'S')
                wstr(mem, a, 0xFFFFu, text, sizeof text);
            else if (readable(a, 8)) {
                uint32_t sz = rl_ld16(mem, a), buf = rl_ld32(mem, a + 4u);
                size_t take = sz < sizeof text - 1 ? sz : sizeof text - 1;
                for (size_t i = 0; i < take; i++)
                    text[i] = readable(buf + (uint32_t)i, 1) ? (char)mem[buf + i] : '?';
                text[take] = 0;
            } else
                text[0] = 0;
            spec[sl] = 's';
            spec[sl + 1] = 0;
            len = snprintf(piece, sizeof piece, spec, text);
            break;
        }
        case 'n':
            args += 4u;
            break;
        case '%':
            piece[0] = '%';
            len = 1;
            break;
        default:
            spec[sl] = conv;
            len = (int)sl + (conv ? 1 : 0);
            memcpy(piece, spec, (size_t)len);
            break;
        }
        if (len > 0)
            emit(out, cap, &n, piece, (size_t)len < sizeof piece ? (size_t)len : sizeof piece - 1);
    }
    if (cap)
        out[n < cap ? n : cap - 1] = 0;
    return n;
}