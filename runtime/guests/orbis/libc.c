/** @file libc.c
 * @brief Standard libc byte operations in the guest address space. Contracts:
 * FreeBSD libc string manuals, cf678cafceedbc4029c506edec5c6f793ea26655.
 */
#include "orbis_int.h"
#include "hle_handlers.h"

#include <stdlib.h>
#include <string.h>

uint64_t h___stack_chk_fail(rl_orbis_call *k)
{
    (void)k;
    rl_orbis_stop("orbis-stack", "__stack_chk_fail: guest stack protector detected a smashed stack");
}

#define LIBC_CHUNK 256u
#define LIBC_TRANSFER_MIN 4096u

typedef struct guest_string {
    uint64_t base, chunk;
    size_t count;
    uint8_t bytes[LIBC_CHUNK];
} guest_string;

static size_t chunk_size(uint64_t n)
{
    return n < LIBC_CHUNK ? (size_t)n : LIBC_CHUNK;
}

static void require_range(const char *name, uint64_t addr, uint64_t n, uint32_t perm)
{
    if (n && (!addr || n > SIZE_MAX || !rl_orbis_guest_accessible(addr, (size_t)n, perm)))
        rl_orbis_stop("orbis-libc", "%s: inaccessible guest byte range", name);
}

static void read_bytes(const char *name, uint64_t addr, void *buf, size_t n)
{
    if (!rl_orbis_read(addr, buf, n))
        rl_orbis_stop("orbis-libc", "%s: cannot read guest bytes", name);
}

static void write_bytes(const char *name, uint64_t addr, const void *buf, size_t n)
{
    if (!rl_orbis_write(addr, buf, n))
        rl_orbis_stop("orbis-libc", "%s: cannot write guest bytes", name);
}

static uint8_t char_at(const char *name, guest_string *s, uint64_t i, uint64_t limit)
{
    if (i < s->chunk || i - s->chunk >= s->count) {
        uint64_t addr = s->base + i;
        if (!s->base || addr < s->base)
            rl_orbis_stop("orbis-libc", "%s: invalid guest string address", name);
        size_t n = chunk_size(limit - i);
        size_t page_left = RL_ORBIS_PAGE - (addr & (RL_ORBIS_PAGE - 1));
        if (n > page_left)
            n = page_left;
        require_range(name, addr, n, RL_VM_R);
        read_bytes(name, addr, s->bytes, n);
        s->chunk = i;
        s->count = n;
    }
    return s->bytes[i - s->chunk];
}

static uint64_t length(const char *name, uint64_t a, uint64_t limit)
{
    guest_string s = { .base = a };
    uint64_t n = 0;
    while (n < limit && char_at(name, &s, n, limit))
        n++;
    return n;
}

/** @brief Use heap scratch so a wide transfer doesn't consume a host thread's stack. */
static bool large_transfer(const char *name, uint64_t dst, uint64_t src, uint8_t value, uint64_t len)
{
    uint8_t *buf = malloc(RL_ORBIS_PAGE);
    if (!buf)
        return false;
    if (!src)
        memset(buf, value, len < RL_ORBIS_PAGE ? (size_t)len : RL_ORBIS_PAGE);
    const char *error = NULL;
    while (len) {
        const size_t n = len < RL_ORBIS_PAGE ? (size_t)len : RL_ORBIS_PAGE;
        if (src && !rl_orbis_read(src, buf, n)) {
            error = "cannot read guest bytes";
            break;
        }
        if (!rl_orbis_write(dst, buf, n)) {
            error = "cannot write guest bytes";
            break;
        }
        if (src)
            src += n;
        dst += n;
        len -= n;
    }
    free(buf);
    if (error)
        rl_orbis_stop("orbis-libc", "%s: %s", name, error);
    return true;
}

static void copy_bytes(const char *name, uint64_t dst, uint64_t src, uint64_t len, bool wide)
{
    require_range(name, src, len, RL_VM_R);
    const uint64_t distance = dst < src ? src - dst : dst - src;
    if (wide && len >= LIBC_TRANSFER_MIN && distance >= len &&
        rl_orbis_guest_private(src, (size_t)len) && rl_orbis_guest_private(dst, (size_t)len) &&
        large_transfer(name, dst, src, 0, len))
        return;
    uint8_t buf[LIBC_CHUNK];
    while (len) {
        size_t n = chunk_size(len);
        read_bytes(name, src, buf, n);
        write_bytes(name, dst, buf, n);
        dst += n;
        src += n;
        len -= n;
    }
}

static void fill_bytes(const char *name, uint64_t dst, uint8_t value, uint64_t len, bool wide)
{
    if (wide && len >= LIBC_TRANSFER_MIN && large_transfer(name, dst, 0, value, len))
        return;
    uint8_t buf[LIBC_CHUNK];
    memset(buf, value, sizeof buf);
    while (len) {
        size_t n = chunk_size(len);
        write_bytes(name, dst, buf, n);
        dst += n;
        len -= n;
    }
}

#include "libc_format.inc"
#include "libc_mspace.inc"

uint64_t h_memcpy(rl_orbis_call *k)
{
    require_range("memcpy", k->a[0], k->a[2], RL_VM_W);
    copy_bytes("memcpy", k->a[0], k->a[1], k->a[2], true);
    return k->a[0];
}

uint64_t h_memset(rl_orbis_call *k)
{
    require_range("memset", k->a[0], k->a[2], RL_VM_W);
    fill_bytes("memset", k->a[0], (uint8_t)k->a[1], k->a[2], true);
    return k->a[0];
}

uint64_t h_strlen(rl_orbis_call *k)
{
    return length("strlen", k->a[0], UINT64_MAX);
}

static uint64_t compare(const char *name, const rl_orbis_call *k, uint64_t limit)
{
    guest_string a = { .base = k->a[0] }, b = { .base = k->a[1] };
    for (uint64_t i = 0; i < limit; ++i) {
        uint8_t x = char_at(name, &a, i, limit), y = char_at(name, &b, i, limit);
        if (x != y)
            return (uint32_t)((int32_t)x - y);
        if (!x)
            break;
    }
    return 0;
}

uint64_t h_strcmp(rl_orbis_call *k) { return compare("strcmp", k, UINT64_MAX); }
uint64_t h_strncmp(rl_orbis_call *k) { return compare("strncmp", k, k->a[2]); }

uint64_t h_strncpy(rl_orbis_call *k)
{
    uint64_t dst = k->a[0], src = k->a[1], len = k->a[2];
    require_range("strncpy", dst, len, RL_VM_W);
    uint64_t n = length("strncpy", src, len);
    copy_bytes("strncpy", dst, src, n, false);
    fill_bytes("strncpy", dst + n, 0, len - n, false);
    return dst;
}

uint64_t h_strncat(rl_orbis_call *k)
{
    uint64_t dst = k->a[0], src = k->a[1];
    uint64_t at = dst + length("strncat", dst, UINT64_MAX);
    uint64_t n = length("strncat", src, k->a[2]);
    require_range("strncat", at, n + 1, RL_VM_W);
    copy_bytes("strncat", at, src, n, false);
    fill_bytes("strncat", at + n, 0, 1, false);
    return dst;
}

uint64_t h_strstr(rl_orbis_call *k)
{
    guest_string hay = { .base = k->a[0] }, needle = { .base = k->a[1] };
    uint8_t first = char_at("strstr", &needle, 0, UINT64_MAX);
    if (!first)
        return k->a[0];
    for (uint64_t i = 0;; ++i) {
        uint8_t x = char_at("strstr", &hay, i, UINT64_MAX);
        if (!x)
            return 0;
        if (x != first)
            continue;
        for (uint64_t j = 1;; ++j) {
            uint8_t y = char_at("strstr", &needle, j, UINT64_MAX);
            if (!y)
                return k->a[0] + i;
            if (char_at("strstr", &hay, i + j, UINT64_MAX) != y)
                break;
        }
    }
}
