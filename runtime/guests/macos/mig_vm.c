/**
 * @file mig_vm.c
 * @brief The mach_vm (4800 to 4829) and vm_map (3800 to 3833) MIG subsystems on the task port, as the Mac answers an
 * ordinary process (oracle vm1.c, vm2.c, vm3.c on Mac14,3, macOS 26.4.1). The routines go to mach_vm.c.
 *
 * The Mac's kernel serves vm_map with its 32-bit interface (vm32_user.c): every address and size in a 38xx request
 * and reply is 32 bits, whatever the SDK's vm_map.defs says for a 64-bit caller (whose requests in that layout the
 * kernel refuses with MIG_BAD_ARGUMENTS). An address comes in zero extended, a result goes out truncated, and
 * vm_region and vm_region_recurse answer KERN_INVALID_ADDRESS for a region reaching above 4 GiB, as they do on the
 * Mac. vm_remap_new has no 32-bit form (MIG_BAD_ID).
 */
#include "mach_vm.h"
#include "mig_req.h"

#include <stdlib.h>

enum {
    ID_VM = 4800,
    ID_VM32 = 3800,
    KR_INVALID_ARGUMENT = 4,
    KR_FAILURE = 5,
    KR_NOT_SUPPORTED = 46,
    READ_LIST_MAX = 256,
    VM_RECLAIM_RESOURCE_SHORTAGE = 0x20004006,
    RECLAIM_HEADER = 112,
    RECLAIM_ENTRY = 16,
    OTYPE_PORT_DESC = 0x00110000,
    SUBMAP_V2 = 19,
    SUBMAP_V1 = 17,
    SUBMAP_V0 = 16,
    SUBMAP_SHORT = 12,
};

/** @brief One routine: its handler, whether it is a 32-bit vm_map one. */
typedef struct vq {
    req q;
    bool v32;
} vq;

static uint64_t rd_addr(const vq *v, uint32_t off) { return v->v32 ? rd32(&v->q, off) : rd64(&v->q, off); }

/** @brief Size of an address or size field in the request. */
static uint32_t asz(const vq *v) { return v->v32 ? 4 : 8; }

/** @brief A reply of the return code and one address or size (truncated for vm_map). */
static uint32_t ret_addr(vq *v, int32_t kr, uint64_t a)
{
    uint32_t w[2] = { (uint32_t)a, (uint32_t)(a >> 32) };
    return ret_words(&v->q, kr, w, v->v32 ? 1 : 2);
}

static bool simple_len(vq *v, uint32_t n_addr, uint32_t n_words)
{
    return simple_ok(&v->q, BODY + n_addr * asz(v) + 4 * n_words);
}

static uint32_t bad_args(vq *v) { return fail(&v->q, MIG_BAD_ARGUMENTS); }

/// coverage: macos/mig 4800
static uint32_t vm_allocate(vq *v)
{
    if (!simple_len(v, 2, 1))
        return bad_args(v);
    uint64_t at = rd64(&v->q, 32);
    int32_t kr = mac_vm_allocate(&at, rd64(&v->q, 40), (int32_t)rd32(&v->q, 48));
    return ret_addr(v, kr, at);
}

/// coverage: macos/mig 4801
static uint32_t vm_deallocate(vq *v)
{
    if (!simple_len(v, 2, 0))
        return bad_args(v);
    return ret_only(&v->q, mac_vm_deallocate(rd64(&v->q, 32), rd64(&v->q, 40)));
}

/// coverage: macos/mig 4802
static uint32_t vm_protect(vq *v)
{
    if (!simple_len(v, 2, 2))
        return bad_args(v);
    return ret_only(&v->q, mac_vm_protect(rd64(&v->q, 32), rd64(&v->q, 40), rd32(&v->q, 48) != 0, (int32_t)rd32(&v->q, 52)));
}

/// coverage: macos/mig 4803 3804
static uint32_t vm_inherit(vq *v)
{
    if (!simple_len(v, 2, 1))
        return bad_args(v);
    uint32_t a = asz(v);
    return ret_only(&v->q, mac_vm_inherit(rd_addr(v, 32), rd_addr(v, 32 + a), (int32_t)rd32(&v->q, 32 + 2 * a)));
}

/** @brief The reply carrying out-of-line data (mach_vm_read): the descriptor, then NDR and the count. */
static uint32_t ool_reply(vq *v, uint64_t at, uint32_t n)
{
    head(&v->q, 56, true);
    wr32(&v->q, HDR, 1);
    ool_desc(&v->q, 28, at, n);
    put_ndr(v->q.b + 44);
    wr32(&v->q, 52, at ? n : 0);
    return 56;
}

/// coverage: macos/mig 4804 3805
static uint32_t vm_read(vq *v)
{
    if (!simple_len(v, 2, 0))
        return bad_args(v);
    uint64_t at = rd_addr(v, 32), size = rd_addr(v, 32 + asz(v)), copy = 0;
    if (size > UINT32_MAX)
        return ret_only(&v->q, KR_INVALID_ARGUMENT);
    int32_t kr = mac_vm_read(at, size, &copy);
    return kr ? ret_only(&v->q, kr) : ool_reply(v, copy, (uint32_t)size);
}

/** @brief mach_vm_read_list: each entry's range read into a fresh copy whose address replaces the entry's; an entry
 * that cannot be read (or has size 0) becomes 0, 0, and the routine answers the last entry's result. */
/// coverage: macos/mig 4805 3806
static uint32_t vm_read_list(vq *v)
{
    uint32_t a = asz(v), list = READ_LIST_MAX * 2 * a;
    if (!simple_ok(&v->q, BODY + list + 4))
        return bad_args(v);
    uint32_t count = rd32(&v->q, BODY + list);
    if (count > READ_LIST_MAX)
        return ret_only(&v->q, KR_INVALID_ARGUMENT);
    uint8_t *out = malloc(list);
    if (!out)
        return ret_only(&v->q, KR_FAILURE);
    memcpy(out, v->q.b + BODY, list);
    int32_t kr = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t off = BODY + i * 2 * a;
        uint64_t at = rd_addr(v, off), size = rd_addr(v, off + a), copy = 0;
        if (size) {
            kr = mac_vm_read(at, size, &copy);
            if (!kr) {
                memcpy(out + i * 2 * a, &copy, a);
                continue;
            }
        }
        memset(out + i * 2 * a, 0, 2 * a);
    }
    uint32_t size = 36 + (kr ? 0 : list);
    head(&v->q, size, false);
    put_ndr(v->q.b + HDR);
    wr32(&v->q, BODY, (uint32_t)kr);
    if (!kr)
        memcpy(v->q.b + 36, out, list);
    free(out);
    return size;
}

/// coverage: macos/mig 4806 3807
static uint32_t vm_write(vq *v)
{
    uint32_t a = asz(v);
    if (!complex_ok(&v->q, 56 + a))
        return bad_args(v);
    if (v->q.b[39] != DESC_OOL || v->q.nool != 1 || rd32(&v->q, 52 + a) != v->q.ool_size[0])
        return fail(&v->q, MIG_TYPE_ERROR);
    return ret_only(&v->q, mac_vm_copy(v->q.ool_at[0], v->q.ool_size[0], rd_addr(v, 52)));
}

/// coverage: macos/mig 4807 3808
static uint32_t vm_copy(vq *v)
{
    if (!simple_len(v, 3, 0))
        return bad_args(v);
    uint32_t a = asz(v);
    return ret_only(&v->q, mac_vm_copy(rd_addr(v, 32), rd_addr(v, 32 + a), rd_addr(v, 32 + 2 * a)));
}

/// coverage: macos/mig 4808 3809
static uint32_t vm_read_overwrite(vq *v)
{
    if (!simple_len(v, 3, 0))
        return bad_args(v);
    uint32_t a = asz(v);
    uint64_t size = rd_addr(v, 32 + a);
    int32_t kr = mac_vm_copy(rd_addr(v, 32), size, rd_addr(v, 32 + 2 * a));
    return ret_addr(v, kr, size);
}

/// coverage: macos/mig 4809 3810
static uint32_t vm_msync(vq *v)
{
    if (!simple_len(v, 2, 1))
        return bad_args(v);
    uint32_t a = asz(v);
    return ret_only(&v->q, mac_vm_msync(rd_addr(v, 32), rd_addr(v, 32 + a), (int32_t)rd32(&v->q, 32 + 2 * a)));
}

/** @brief vm_behavior_set; under Rosetta the Mac answers VM_BEHAVIOR_CAN_REUSE with KERN_INVALID_ADDRESS and
 * VM_BEHAVIOR_ZERO with KERN_NO_ACCESS (its 4 KiB map in 16 KiB pages), and an x86_64 process gets the same. */
/// coverage: macos/mig 4810 3811
static uint32_t vm_behavior(vq *v)
{
    if (!simple_len(v, 2, 1))
        return bad_args(v);
    uint32_t a = asz(v);
    int32_t b = (int32_t)rd32(&v->q, 32 + 2 * a);
    int32_t kr = mac_vm_behavior_set(rd_addr(v, 32), rd_addr(v, 32 + a), b);
#if defined(RL_MAC_X64)
    if (kr == 0 && b == 10)
        kr = 1;
    if (kr == 2 && b == 12)
        kr = 8;
#endif
    return ret_only(&v->q, kr);
}

/** @brief The memory object a request's port descriptor names: none for the null port, the entry for a named entry's
 * port, MAC_VM_BAD_OBJECT for any other. */
static int64_t object_of(const vq *v)
{
    if (!v->q.nr || v->q.r[0].port == 0)
        return MAC_VM_NO_OBJECT;
    uint64_t id = 0;
    return mac_ipc_right_kobject(v->q.r[0], &id) == MAC_KO_MEMENTRY ? (int64_t)id : MAC_VM_BAD_OBJECT;
}

/** @brief mach_vm_map, vm_map and vm_map_64: the object's port at 28, then address, size, mask, flags, offset (64-bit
 * in vm_map_64), copy, protections, inheritance. */
/// coverage: macos/mig 4811 3812 3826
static uint32_t vm_map(vq *v)
{
    uint32_t a = asz(v), offs = v->q.id == ID_VM32 + 26 ? 8 : a, f = 48 + 3 * a;
    if (!complex_ok(&v->q, f + 4 + offs + 16))
        return bad_args(v);
    if (v->q.b[39] != DESC_PORT)
        return fail(&v->q, MIG_TYPE_ERROR);
    uint32_t o = f + 4 + offs;
    uint64_t at = rd_addr(v, 48), off = offs == 8 ? rd64(&v->q, f + 4) : rd32(&v->q, f + 4);
    int32_t kr = mac_vm_map(&at, rd_addr(v, 48 + a), rd_addr(v, 48 + 2 * a), (int32_t)rd32(&v->q, f), object_of(v), off,
                            rd32(&v->q, o) != 0, (int32_t)rd32(&v->q, o + 4), (int32_t)rd32(&v->q, o + 8),
                            (int32_t)rd32(&v->q, o + 12));
    drop_rights(&v->q);
    return ret_addr(v, kr, at);
}

/// coverage: macos/mig 4812 3813
static uint32_t vm_machine_attribute(vq *v)
{
    if (!simple_len(v, 2, 2))
        return bad_args(v);
    uint32_t a = asz(v);
    int32_t value = (int32_t)rd32(&v->q, 36 + 2 * a);
    int32_t kr = mac_vm_machine_attribute(rd_addr(v, 32), rd_addr(v, 32 + a), (int32_t)rd32(&v->q, 32 + 2 * a), &value);
    uint32_t w = (uint32_t)value;
    return ret_words(&v->q, kr, &w, 1);
}

/** @brief mach_vm_remap, mach_vm_remap_new and vm_remap: the source task's port at 28 (only the task itself exists,
 * any other port is KERN_INVALID_ARGUMENT), then target, size, mask, flags, source, copy, (the new protections,)
 * inheritance; the reply gives the target and both protections. */
/// coverage: macos/mig 4813 4821 3814
static uint32_t vm_remap(vq *v)
{
    uint32_t a = asz(v);
    bool fresh = v->q.id == ID_VM + 21;
    uint32_t f = 48 + 3 * a, o = f + 4 + a;
    if (!complex_ok(&v->q, o + (fresh ? 16 : 8)))
        return bad_args(v);
    if (v->q.b[39] != DESC_PORT)
        return fail(&v->q, MIG_TYPE_ERROR);
    uint64_t id = 0;
    bool task = v->q.nr && mac_ipc_right_kobject(v->q.r[0], &id) == MAC_KO_TASK;
    drop_rights(&v->q);
    if (!task)
        return ret_only(&v->q, KR_INVALID_ARGUMENT);
    uint64_t target = rd_addr(v, 48);
    int32_t cur = fresh ? (int32_t)rd32(&v->q, o + 4) : 0, max = fresh ? (int32_t)rd32(&v->q, o + 8) : 0;
    int32_t kr = mac_vm_remap(&target, rd_addr(v, 48 + a), rd_addr(v, 48 + 2 * a), (int32_t)rd32(&v->q, f),
                              rd_addr(v, f + 4), rd32(&v->q, o) != 0, &cur, &max, (int32_t)rd32(&v->q, o + (fresh ? 12 : 4)),
                              fresh);
    uint32_t w[4] = { (uint32_t)target, (uint32_t)(target >> 32), (uint32_t)cur, (uint32_t)max };
    if (v->v32) {
        w[1] = w[2];
        w[2] = w[3];
    }
    return ret_words(&v->q, kr, w, v->v32 ? 3 : 4);
}

/// coverage: macos/mig 4814 3817
static uint32_t vm_page_query(vq *v)
{
    if (!simple_len(v, 1, 0))
        return bad_args(v);
    int32_t d = 0, ref = 0;
    int32_t kr = mac_vm_page_query(rd_addr(v, 32), &d, &ref);
    uint32_t w[2] = { (uint32_t)d, (uint32_t)ref };
    return ret_words(&v->q, kr, w, 2);
}

/** @brief Writes region info flavor fl of r into w (vm_region_basic_info_64, the legacy vm_region_basic_info as
 * -10, extended, top); the count it fills, or 0 for a flavor or count the Mac refuses. */
static uint32_t region_words(const mac_vm_info *r, int32_t fl, uint32_t cnt, uint32_t w[10])
{
    memset(w, 0, 10 * sizeof *w);
    uint32_t sm = (uint32_t)r->share_mode << 24 | (r->external_pager ? 1u << 16 : 0);
    switch (fl) {
    case -10:
        if (cnt < 8)
            return 0;
        w[0] = r->prot;
        w[1] = r->max;
        w[2] = r->inh;
        w[3] = r->shared;
        w[4] = r->submap;
        w[5] = (uint32_t)r->offset;
        w[6] = r->behavior;
        return 8;
    case 9:
    case 10:
        if (cnt < 9)
            return 0;
        w[0] = r->prot;
        w[1] = r->max;
        w[2] = r->inh;
        w[3] = r->shared;
        w[4] = r->submap;
        w[5] = (uint32_t)r->offset;
        w[6] = (uint32_t)(r->offset >> 32);
        w[7] = r->behavior;
        return 9;
    case 11:
    case 13:
        if (cnt < 8)
            return 0;
        w[0] = r->prot;
        w[1] = r->tag;
        w[2] = r->resident;
        w[5] = r->dirtied;
        w[6] = r->ref_count;
        w[7] = sm;
        return fl == 13 && cnt >= 9 ? 9 : 8;
    case 12:
        if (cnt < 5)
            return 0;
        w[0] = r->object_id;
        w[1] = r->ref_count;
        w[r->share_mode == 2 ? 2 : 3] = r->resident;
        w[4] = r->share_mode;
        return 5;
    default:
        return 0;
    }
}

/** @brief The 32-bit vm_map routines' check: a region reaching above 4 GiB is KERN_INVALID_ADDRESS. */
static bool above_4g(const mac_vm_info *r) { return r->addr + r->size > 0xffffffffull; }

/** @brief mach_vm_region, vm_region and vm_region_64: the region holding the address or the next one, with the null
 * object-name port in a descriptor. VM_REGION_BASIC_INFO goes to mach_vm_region as VM_REGION_BASIC_INFO_64 (9
 * words), but vm_region (vm_map_region in the kernel) answers it in its legacy 8-word form with a 32-bit offset. */
/// coverage: macos/mig 4816 3800 3824
static uint32_t vm_region(vq *v)
{
    if (!simple_len(v, 1, 2))
        return bad_args(v);
    uint32_t a = asz(v), w[10], cnt = rd32(&v->q, 36 + a);
    int32_t fl = (int32_t)rd32(&v->q, 32 + a);
    if (v->q.id == ID_VM32 && fl == 10)
        fl = -10;
    mac_vm_info r = { 0 };
    uint64_t at = rd_addr(v, 32);
    uint32_t n = region_words(&r, fl, cnt, w);
    if (!n)
        return ret_only(&v->q, KR_INVALID_ARGUMENT);
    int32_t kr = mac_vm_region(&at, 0, &r);
    if (!kr && v->q.id == ID_VM32 && above_4g(&r))
        kr = 1;
    if (kr)
        return ret_only(&v->q, kr);
    n = region_words(&r, fl, cnt, w);
    uint32_t base = 48 + 2 * a, size = base + 4 + 4 * n;
    head(&v->q, size, true);
    uint32_t d[4] = { 1, 0, 0, OTYPE_PORT_DESC };
    memcpy(v->q.b + HDR, d, sizeof d);
    put_ndr(v->q.b + 40);
    if (v->v32) {
        wr32(&v->q, 48, (uint32_t)r.addr);
        wr32(&v->q, 52, (uint32_t)r.size);
    } else {
        wr64(&v->q, 48, r.addr);
        wr64(&v->q, 56, r.size);
    }
    wr32(&v->q, base, n);
    memcpy(v->q.b + base + 4, w, 4 * n);
    return size;
}

/** @brief vm_region_submap_info_64 (19, 17 or 16 words) or its short form (12) of r into w; the count. */
static uint32_t submap_words(const mac_vm_info *r, uint32_t cnt, uint32_t w[SUBMAP_V2])
{
    memset(w, 0, SUBMAP_V2 * sizeof *w);
    uint32_t sm = (uint32_t)r->share_mode << 24 | (r->external_pager ? 1u << 16 : 0);
    w[0] = r->prot;
    w[1] = r->max;
    w[2] = r->inh;
    w[3] = (uint32_t)r->offset;
    w[4] = (uint32_t)(r->offset >> 32);
    w[5] = r->tag;
    if (cnt < SUBMAP_V0) {
        w[6] = r->ref_count;
        w[7] = sm;
        w[8] = r->submap;
        w[9] = r->behavior;
        w[10] = r->object_id;
        return SUBMAP_SHORT;
    }
    w[6] = r->resident;
    w[9] = r->dirtied;
    w[10] = r->ref_count;
    w[11] = sm;
    w[12] = r->submap;
    w[13] = r->behavior;
    w[14] = r->object_id;
    w[17] = r->object_id;
    return cnt >= SUBMAP_V2 ? SUBMAP_V2 : cnt >= SUBMAP_V1 ? SUBMAP_V1 : SUBMAP_V0;
}

/** @brief mach_vm_region_recurse, vm_region_recurse_64 and vm_region_recurse (the old 16-word form, with the offset
 * cut to 32 bits): the region at the depth asked for or the shallower one there is. */
/// coverage: macos/mig 4815 3821 3822
static uint32_t vm_recurse(vq *v)
{
    if (!simple_len(v, 1, 2))
        return bad_args(v);
    uint32_t a = asz(v), cnt = rd32(&v->q, 36 + a), depth = rd32(&v->q, 32 + a), w[SUBMAP_V2];
    bool old = v->q.id == ID_VM32 + 21;
    if (cnt < (old ? SUBMAP_V0 : SUBMAP_SHORT))
        return ret_only(&v->q, KR_INVALID_ARGUMENT);
    mac_vm_info r;
    uint64_t at = rd_addr(v, 32);
    int32_t kr = mac_vm_region(&at, depth, &r);
    if (!kr && old && above_4g(&r))
        kr = 1;
    if (kr)
        return ret_only(&v->q, kr);
    uint32_t n = submap_words(&r, cnt, w);
    if (old) {
        n = SUBMAP_V0;
        memmove(&w[4], &w[5], 11 * sizeof *w);
        w[15] = 0;
    }
    uint32_t base = 36 + 2 * a, size = base + 8 + 4 * n;
    head(&v->q, size, false);
    put_ndr(v->q.b + HDR);
    wr32(&v->q, BODY, 0);
    if (v->v32) {
        wr32(&v->q, 36, (uint32_t)r.addr);
        wr32(&v->q, 40, (uint32_t)r.size);
    } else {
        wr64(&v->q, 36, r.addr);
        wr64(&v->q, 44, r.size);
    }
    wr32(&v->q, base, r.depth);
    wr32(&v->q, base + 4, n);
    memcpy(v->q.b + base + 8, w, 4 * n);
    return size;
}

/** @brief mach_make_memory_entry_64 and mach_make_memory_entry: the parent entry's port at 28, then size, offset (both
 * 64-bit but in the 32-bit vm_map form) and permission; the reply moves a send right to the new entry's port. */
/// coverage: macos/mig 4817 3816 3825
static uint32_t make_entry(vq *v)
{
    uint32_t a = v->q.id == ID_VM32 + 16 ? 4 : 8;
    if (!complex_ok(&v->q, 52 + 2 * a))
        return bad_args(v);
    if (v->q.b[39] != DESC_PORT)
        return fail(&v->q, MIG_TYPE_ERROR);
    int64_t parent = object_of(v);
    drop_rights(&v->q);
    uint64_t size = a == 4 ? rd32(&v->q, 48) : rd64(&v->q, 48), off = a == 4 ? rd32(&v->q, 52) : rd64(&v->q, 56);
    uint32_t id = 0;
    int32_t kr = mac_vm_make_entry(&size, off, (int32_t)rd32(&v->q, 48 + 2 * a), parent, &id);
    uint32_t name = kr ? 0 : mac_ipc_kernel_send(MAC_KO_MEMENTRY, id);
    if (!kr && !name) {
        mac_vm_entry_gone(id);
        kr = KR_FAILURE;
    }
    if (kr)
        return ret_only(&v->q, kr);
    uint32_t reply = 48 + a;
    head(&v->q, reply, true);
    uint32_t d[4] = { 1, name, 0, OTYPE_PORT_DESC };
    memcpy(v->q.b + HDR, d, sizeof d);
    put_ndr(v->q.b + 40);
    if (a == 4)
        wr32(&v->q, 48, (uint32_t)size);
    else
        wr64(&v->q, 48, size);
    return reply;
}

/// coverage: macos/mig 4818 3830
static uint32_t vm_purgable(vq *v)
{
    if (!simple_len(v, 1, 2))
        return bad_args(v);
    uint32_t a = asz(v);
    int32_t state = (int32_t)rd32(&v->q, 36 + a);
    int32_t kr = mac_vm_purgable(rd_addr(v, 32), (int32_t)rd32(&v->q, 32 + a), &state);
    uint32_t w = (uint32_t)state;
    return ret_words(&v->q, kr, &w, 1);
}

/// coverage: macos/mig 4819
static uint32_t vm_page_info(vq *v)
{
    if (!simple_len(v, 1, 2))
        return bad_args(v);
    if (rd32(&v->q, 40) != 1 || rd32(&v->q, 44) < 8)
        return ret_only(&v->q, KR_INVALID_ARGUMENT);
    uint32_t w[9] = { 8 };
    int32_t kr = mac_vm_page_info(rd64(&v->q, 32), &w[1]);
    return ret_words(&v->q, kr, w, 9);
}

/// coverage: macos/mig 4820
static uint32_t vm_page_range_query(vq *v)
{
    if (!simple_len(v, 4, 0))
        return bad_args(v);
    uint64_t count = rd64(&v->q, 56);
    int32_t kr = mac_vm_page_range_query(rd64(&v->q, 32), rd64(&v->q, 40), rd64(&v->q, 48), &count);
    return ret_addr(v, kr, count);
}

/** @brief The deferred reclamation ring the task has (mach_vm_deferred_reclamation_buffer_allocate), its size and its
 * current length. */
static uint64_t g_ring, g_ring_size;

static uint32_t reclaim_reply(vq *v, int32_t kr, uint64_t a, uint64_t b)
{
    uint32_t w[4] = { (uint32_t)a, (uint32_t)(a >> 32), (uint32_t)b, (uint32_t)(b >> 32) };
    return ret_words(&v->q, kr, w, 4);
}

static uint64_t ring_size(uint32_t len) { return (RECLAIM_HEADER + (uint64_t)len * RECLAIM_ENTRY + MAC_PAGE - 1) & ~(MAC_PAGE - 1); }

/**
 * @brief mach_vm_deferred_reclamation_buffer_allocate as vm_reclaim.c answers it on macOS: len at 32, max_len at 36; a
 * zero-filled read-write ring of the 112-byte header and max_len 16-byte entries, rounded to a page, anywhere; the
 * sampling period is xnu's default 10 s in mach_absolute_time units. A second ring is VM_RECLAIM_RESOURCE_SHORTAGE,
 * as the Mac answered a second call (reclaimcap.c).
 */
/// coverage: macos/mig 4822
static uint32_t reclaim_allocate(vq *v)
{
    if (!simple_len(v, 0, 2))
        return bad_args(v);
    uint32_t len = rd32(&v->q, 32), max_len = rd32(&v->q, 36);
    int32_t kr = 0;
    uint64_t at = 0, period = 0;
    if (len == 0 || max_len == 0 || max_len < len) {
        kr = KR_INVALID_ARGUMENT;
    } else if (g_ring) {
        kr = VM_RECLAIM_RESOURCE_SHORTAGE;
    } else {
        at = 0;
        kr = mac_vm_allocate(&at, ring_size(max_len), 1);
        if (!kr) {
            g_ring = at;
            g_ring_size = ring_size(max_len);
        }
        period = 10 * mac_tick_hz();
    }
    return reclaim_reply(v, kr, at, period);
}

/**
 * @brief mach_vm_deferred_reclamation_buffer_flush and _resize: the kernel reclaims the ring's entries (resize all of
 * them, after which the length is the new one, at most what the ring holds). relift reclaims none: the entries'
 * memory stays mapped and 0 bytes are reported reclaimed (GAPS.md), which the client takes as memory it still owns.
 * A task without a ring is KERN_INVALID_ARGUMENT (flush) or KERN_INVALID_TASK (resize), as vm_reclaim.c answers.
 */
/// coverage: macos/mig 4823 4826
static uint32_t reclaim_flush(vq *v)
{
    if (!simple_len(v, 0, 1))
        return bad_args(v);
    bool resize = v->q.id == ID_VM + 26;
    uint32_t n = rd32(&v->q, 32);
    int32_t kr = 0;
    if (resize && n == 0)
        kr = KR_INVALID_ARGUMENT;
    else if (!g_ring)
        kr = resize ? 16 : KR_INVALID_ARGUMENT;
    else if (resize && ring_size(n) > g_ring_size)
        kr = 3;
    uint64_t deadline = kr ? 0 : mac_ticks(NULL) + 10 * mac_tick_hz();
    return reclaim_reply(v, kr, 0, deadline);
}

/// coverage: macos/mig 4828
static uint32_t reclaim_query(vq *v)
{
    if (!simple_ok(&v->q, HDR))
        return bad_args(v);
    return reclaim_reply(v, 0, g_ring, g_ring_size);
}

static uint64_t g_ring_sample;

int32_t mac_vm_reclaim_account(uint64_t *bytes, uint64_t *deadline)
{
    if (!g_ring)
        return 56;
    uint64_t now = mac_ticks(NULL), period = 10 * mac_tick_hz();
    if (!g_ring_sample || now - g_ring_sample >= period)
        g_ring_sample = now;
    *bytes = 0;
    *deadline = g_ring_sample + period;
    return 0;
}

/** @brief mach_vm_range_create: KERN_NOT_SUPPORTED for an ordinary process, whatever it asks (oracle vm1.c). */
/// coverage: macos/mig 4825
static uint32_t range_create(vq *v)
{
    uint32_t n = v->q.len >= 40 ? rd32(&v->q, 36) : 0xffffffffu;
    if (n > 1024 || !simple_ok(&v->q, 40 + ((n + 3) & ~3u)))
        return bad_args(v);
    return ret_only(&v->q, KR_NOT_SUPPORTED);
}

/** @brief mach_vm_update_pointers_with_remote_tags: KERN_FAILURE on a Mac without memory tagging (oracle vm2.c). */
/// coverage: macos/mig 4827
static uint32_t update_pointers(vq *v)
{
    uint32_t n = v->q.len >= 36 ? rd32(&v->q, 32) : 0xffffffffu;
    if (n > 1024 || !simple_ok(&v->q, 40 + 8 * n))
        return bad_args(v);
    return ret_only(&v->q, KR_FAILURE);
}

/// coverage: macos/mig 4829 3833
static uint32_t vm_reallocate(vq *v)
{
    if (!simple_len(v, 5, 2))
        return bad_args(v);
    uint32_t a = asz(v);
    uint64_t dst = rd_addr(v, 32 + 2 * a);
    int32_t kr = mac_vm_reallocate(rd_addr(v, 32), rd_addr(v, 32 + a), &dst, rd_addr(v, 32 + 3 * a), rd_addr(v, 32 + 4 * a),
                                   (int32_t)rd32(&v->q, 32 + 5 * a), (int32_t)rd32(&v->q, 36 + 5 * a));
    return ret_addr(v, kr, dst);
}

/** @brief task_wire: KERN_NOT_SUPPORTED, as the Mac answers it. */
/// coverage: macos/mig 3815
static uint32_t task_wire(vq *v) { return simple_len(v, 0, 1) ? ret_only(&v->q, KR_NOT_SUPPORTED) : bad_args(v); }

/** @brief vm_map_exec_lockdown: the task's map refuses new executable mappings from now on; relift maps nothing
 * executable for the guest, so there is nothing to refuse. */
/// coverage: macos/mig 3831
static uint32_t exec_lockdown(vq *v) { return simple_ok(&v->q, HDR) ? ret_only(&v->q, 0) : bad_args(v); }

/** @brief mach_vm_region_info, mach_vm_region_info_64 and vm_mapped_pages_info: KERN_FAILURE, as a release kernel
 * without the VM debug interface answers them. */
/// coverage: macos/mig 3818 3819 3823
static uint32_t vm_debug(vq *v)
{
    bool ok = v->q.id == ID_VM32 + 19 ? simple_ok(&v->q, HDR) : simple_len(v, 1, 0);
    return ok ? ret_only(&v->q, KR_FAILURE) : bad_args(v);
}

static uint32_t bad_id(vq *v) { return fail(&v->q, MIG_BAD_ID); }

typedef uint32_t (*vm_fn)(vq *);

static const vm_fn g_vm[30] = {
    vm_allocate, vm_deallocate, vm_protect,    vm_inherit,       vm_read,         vm_read_list,     vm_write,
    vm_copy,     vm_read_overwrite, vm_msync,  vm_behavior,      vm_map,          vm_machine_attribute, vm_remap,
    vm_page_query, vm_recurse,  vm_region,     make_entry,       vm_purgable,     vm_page_info,     vm_page_range_query,
    vm_remap,    reclaim_allocate, reclaim_flush, bad_id,        range_create,    reclaim_flush,    update_pointers,
    reclaim_query, vm_reallocate,
};

static const vm_fn g_vm32[34] = {
    vm_region,  bad_id,        bad_id,        bad_id,       vm_inherit,    vm_read,       vm_read_list,
    vm_write,   vm_copy,       vm_read_overwrite, vm_msync, vm_behavior,   vm_map,        vm_machine_attribute,
    vm_remap,   task_wire,     make_entry,    vm_page_query, vm_debug,     vm_debug,      bad_id,
    vm_recurse, vm_recurse,    vm_debug,      vm_region,    make_entry,    vm_map,        bad_id,
    bad_id,     bad_id,        vm_purgable,   exec_lockdown, bad_id,       vm_reallocate,
};

uint32_t mac_mig_vm(uint8_t *buf, uint32_t len, uint32_t local, int32_t id, uint32_t rcv, mac_ko ko, uint32_t *mr)
{
    vq v;
    memset(&v, 0, sizeof v);
    *mr = req_begin(&v.q, buf, len, local, id, rcv);
    if (*mr)
        return 0;
    v.v32 = id < ID_VM;
    vm_fn fn = v.v32 ? g_vm32[id - ID_VM32] : g_vm[id - ID_VM];
    if (fn == bad_id)
        return bad_id(&v);
    if (ko != MAC_KO_TASK)
        return fail(&v.q, KR_INVALID_ARGUMENT);
    return fn(&v);
}

void mac_mig_vm_reset(void)
{
    g_ring = 0;
    g_ring_size = 0;
    g_ring_sample = 0;
}
