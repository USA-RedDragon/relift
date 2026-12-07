/**
 * @file link.c
 * @brief The chained fixups map_with_linking_np (BSD 550) applies to the pages it maps, as xnu's dyld pager does
 * (struct mwl_info_hdr, version 7): rebases and binds in the 64-bit and arm64e userland pointer formats, authenticated
 * pointers signed with the process's keys. The Mac's call for hello is in runtime/tools/macos/sccap-hello.txt.
 */
#include "mac_priv.h"

#include <stdlib.h>
#include <string.h>

enum {
    MWL_VERSION = 7,
    MWL_HDR_SIZE = 40,
    PTR_ARM64E = 1,
    PTR_64 = 2,
    PTR_64_OFFSET = 6,
    PTR_ARM64E_USERLAND = 9,
    PTR_ARM64E_USERLAND24 = 12,
    PAGE_START_NONE = 0xffff,
    MAC_EINVAL = 22,
};

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

static bool arm64e(uint16_t f) { return f == PTR_ARM64E || f == PTR_ARM64E_USERLAND || f == PTR_ARM64E_USERLAND24; }

/** @brief The fixed value of one chain entry v at guest address loc; false when it names a bind out of range. */
static bool fix_one(const mac_link *l, uint64_t loc, uint64_t v, uint64_t *out)
{
    if (!arm64e(l->format)) {
        if (v >> 63) {
            uint32_t ord = (uint32_t)(v & 0xffffff);
            if (ord >= l->bind_count)
                return false;
            *out = rd64(l->binds + 8 * ord) + ((v >> 24) & 0xff);
            return true;
        }
        uint64_t t = (v & 0xfffffffffull) + l->slide;
        if (l->format == PTR_64_OFFSET)
            t += l->image;
        *out = t | ((v >> 36) & 0xff) << 56;
        return true;
    }
    bool auth = v >> 63, bind = (v >> 62) & 1;
    uint64_t target;
    if (bind) {
        uint32_t ord = (uint32_t)(v & (l->format == PTR_ARM64E_USERLAND24 ? 0xffffff : 0xffff));
        if (ord >= l->bind_count)
            return false;
        target = rd64(l->binds + 8 * ord);
        if (!auth) {
            int64_t addend = (int64_t)((v >> 32) & 0x7ffff) << 45 >> 45;
            *out = target + (uint64_t)addend;
            return true;
        }
    } else if (auth) {
        target = (v & 0xffffffffull) + l->image + l->slide;
    } else {
        uint64_t t = v & 0x7ffffffffffull;
        if (l->format != PTR_ARM64E)
            t += l->image;
        *out = (t + l->slide) | ((v >> 43) & 0xff) << 56;
        return true;
    }
    uint64_t div = (v >> 32) & 0xffff;
    unsigned key = (unsigned)((v >> 49) & 3);
    uint64_t mod = (v >> 48) & 1 ? (loc & ~(0xffffull << 48)) | div << 48 : div;
#if defined(RL_MAC_X64)
    /* An x86_64 process has no arm64e pointers: dyld never passes this format to it. */
    (void)mod;
    (void)key;
    *out = target;
#else
    *out = mac_pac_sign(target, mod, key);
#endif
    return true;
}

/** @brief Walks the chain of one page from offset start and rewrites every entry in guest memory. */
static bool fix_page(const mac_link *l, uint64_t page, uint16_t start)
{
    uint64_t stride = arm64e(l->format) ? 8 : 4;
    uint64_t at = page + start;
    for (;;) {
        uint64_t v = 0, nv = 0;
        rl_vm_kernel_read(&mac.vm, &v, at, 8);
        if (!fix_one(l, at, v, &nv))
            return false;
        rl_vm_kernel_write(&mac.vm, at, &nv, 8);
        uint64_t next = arm64e(l->format) ? (v >> 51) & 0x7ff : (v >> 51) & 0xfff;
        if (!next)
            return true;
        at += next * stride;
        if (at + 8 > page + l->page_size)
            return false;
    }
}

int mac_link_parse(const uint8_t *info, uint64_t size, mac_link *l)
{
    memset(l, 0, sizeof *l);
    if (size < MWL_HDR_SIZE || rd32(info) != MWL_VERSION)
        return MAC_EINVAL;
    l->page_size = rd16(info + 4);
    l->format = rd16(info + 6);
    uint32_t binds_at = rd32(info + 8), nbinds = rd32(info + 12);
    uint32_t chains_at = rd32(info + 16), chains_size = rd32(info + 20);
    l->slide = rd64(info + 24);
    l->image = rd64(info + 32);
    if (l->page_size != MAC_PAGE || !(arm64e(l->format) || l->format == PTR_64 || l->format == PTR_64_OFFSET))
        return MAC_EINVAL;
    if ((uint64_t)binds_at + (uint64_t)nbinds * 8 > size || (uint64_t)chains_at + chains_size > size || chains_size < 8)
        return MAC_EINVAL;
    l->binds = info + binds_at;
    l->bind_count = nbinds;
    l->chains = info + chains_at;
    l->chains_size = chains_size;
    return 0;
}

int mac_link_apply(const mac_link *l, uint64_t lo, uint64_t hi)
{
    const uint8_t *c = l->chains;
    uint32_t segs = rd32(c);
    if (4 + (uint64_t)segs * 4 > l->chains_size)
        return MAC_EINVAL;
    for (uint32_t s = 0; s < segs; s++) {
        uint32_t off = rd32(c + 4 + 4 * s);
        if (!off)
            continue;
        if ((uint64_t)off + 22 > l->chains_size)
            return MAC_EINVAL;
        const uint8_t *seg = c + off;
        uint64_t seg_off = rd64(seg + 8);
        uint16_t pages = rd16(seg + 20);
        if ((uint64_t)off + 22 + (uint64_t)pages * 2 > l->chains_size || rd16(seg + 6) != l->format)
            return MAC_EINVAL;
        for (uint16_t p = 0; p < pages; p++) {
            uint16_t start = rd16(seg + 22 + 2 * p);
            uint64_t page = l->image + l->slide + seg_off + (uint64_t)p * l->page_size;
            if (start == PAGE_START_NONE || page < lo || page >= hi)
                continue;
            if (!fix_page(l, page, start))
                return MAC_EINVAL;
        }
    }
    return 0;
}
