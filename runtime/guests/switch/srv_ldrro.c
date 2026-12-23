#include "services.h"
#include "data_sha256.h"
#include "loader.h"
#include <relift/datacheck.h>
#include <relift/finish.h>

#include <stdlib.h>
#include <string.h>

#define RO_ERROR(n) RL_MAKE_RESULT(22, n)
#define RO_LIMIT 64
#define RO_BORROWED (MS_HEAP | ((uint64_t)MA_BORROWED << 32))
#define RO_STATIC ((MS_CODE_STATIC & ~0xffu) | MS_UNMAP_PROCESS_CODE_ALLOWED | 8u)
#define RO_MUTABLE ((MS_CODE_MUTABLE & ~0xffu) | MS_UNMAP_PROCESS_CODE_ALLOWED | 9u)

typedef struct {
    uint64_t addr, size;
    uint8_t *bytes;
    uint32_t offset, count;
} ro_record;

typedef struct {
    const rl_switch_module *module;
    uint64_t src, bss;
} ro_mapping;

typedef struct {
    ro_record records[RO_LIMIT];
    ro_mapping mappings[RO_LIMIT];
} ro_session;

static const rl_switch_program *program;
static ro_session *owner;

int rl_ldrro_prepare(const rl_switch_program *p)
{
    for (uint32_t i = 0; i < p->nro_count; i++) {
        const rl_switch_module *m = &p->nros[i];
        if (rl_hos_reserve_at(m->base, m->image_size + m->bss_size) || rl_dispatch_keep_range(m->base, m->text_size)) {
            rl_log(RL_LOG_ERROR, "ldr:ro", "cannot reserve %s at 0x%llx", m->name, (unsigned long long)m->base);
            return -1;
        }
    }
    program = p;
    return 0;
}

static rl_result source_range(uint64_t addr, uint64_t size)
{
    if (addr & (HOS_PAGE - 1))
        return RO_ERROR(1025);
    if (!size || size > UINT32_MAX || (size & (HOS_PAGE - 1)) || addr + size < addr)
        return RO_ERROR(1026);
    rl_vm_block block;
    if (!rl_vm_uniform(&hos.vm, addr, size, &block) || block.tag != MS_HEAP || block.perm != RL_VM_RW)
        return RO_ERROR(1027);
    return KR_SUCCESS;
}

static int borrow(uint64_t addr, uint64_t size)
{
    return rl_vm_set(&hos.vm, addr, size, RL_VM_NONE, RO_BORROWED, RL_VM_KEEP);
}

static void release(uint64_t addr, uint64_t size)
{
    if (rl_vm_set(&hos.vm, addr, size, RL_VM_RW, MS_HEAP, RL_VM_KEEP))
        rl_stop("ldr:ro", "cannot return borrowed pages at 0x%llx", (unsigned long long)addr);
}

static void digest(const uint8_t *data, size_t size, uint8_t hash[32])
{
    rl_data_sha256_state s;
    rl_data_sha256_init(&s);
    rl_data_sha256_add(&s, data, size);
    rl_data_sha256_final(&s, hash);
}

static rl_result register_record(rl_ipc_req *r, uint64_t addr, uint64_t size)
{
    rl_result rc = source_range(addr, size);
    if (rc)
        return rc;
    ro_record *slot = NULL;
    for (unsigned i = 0; i < RO_LIMIT; i++)
        if (!owner->records[i].bytes) {
            slot = &owner->records[i];
            break;
        }
    if (!slot)
        return RO_ERROR(8);
    uint8_t *bytes = malloc(size);
    if (!bytes)
        return KR_OUT_OF_MEMORY;
    rc = RO_ERROR(6);
    if (rl_vm_kernel_read_checked(&hos.vm, bytes, addr, size) || memcmp(bytes, "NRR0", 4))
        goto fail;
    uint32_t base = bytes[5] ? 0x4b0 : 0x330;
    uint32_t offset = rl_ld32(bytes, base + 16), count = rl_ld32(bytes, base + 20);
    if (bytes[5] > 1 || bytes[6] != bytes[5] || bytes[7] || rl_ld32(bytes, base + 8) != size ||
        offset < base + 32 || offset > size || count > (size - offset) / 32)
        goto fail;
    uint8_t hash[32];
    digest(bytes, size, hash);
    for (uint32_t i = 0; program && i < program->nrr_count; i++) {
        if (memcmp(program->nrr_hashes[i], hash, 32))
            continue;
        if (borrow(addr, size)) {
            rc = KR_OUT_OF_MEMORY;
            goto fail;
        }
        *slot = (ro_record){ addr, size, bytes, offset, count };
        return KR_SUCCESS;
    }
    char hex[65];
    rl_data_sha256(bytes, size, hex);
    rl_ipc_stop(r, "ldr:ro", "RegisterModuleInfo: unbuilt NRR (%llu bytes, SHA-256 %s); rebuild with this record",
                (unsigned long long)size, hex);
fail:
    free(bytes);
    return rc;
}

static void unregister_record(ro_record *rec)
{
    release(rec->addr, rec->size);
    free(rec->bytes);
    *rec = (ro_record){ 0 };
}

static bool authorized(const uint8_t hash[32])
{
    for (unsigned i = 0; i < RO_LIMIT; i++) {
        const ro_record *rec = &owner->records[i];
        for (uint32_t j = 0; j < rec->count; j++)
            if (!memcmp(rec->bytes + rec->offset + j * 32, hash, 32))
                return true;
    }
    return false;
}

static void discard(const rl_switch_module *m)
{
    if (rl_vm_set(&hos.vm, m->base, m->image_size + m->bss_size, RL_VM_NONE, MS_INACCESSIBLE, RL_VM_DISCARD))
        rl_stop("ldr:ro", "cannot unmap %s", m->name);
}

static rl_result map_module(const rl_switch_module *m, uint64_t src, uint64_t bss)
{
    ro_mapping *slot = NULL;
    for (unsigned i = 0; i < RO_LIMIT; i++) {
        if (owner->mappings[i].module == m)
            return RO_ERROR(3);
        if (!owner->mappings[i].module)
            slot = &owner->mappings[i];
    }
    if (!slot)
        return RO_ERROR(7);
    if (borrow(src, m->image_size))
        return KR_OUT_OF_MEMORY;
    if (m->bss_size && borrow(bss, m->bss_size)) {
        release(src, m->image_size);
        return KR_OUT_OF_MEMORY;
    }
    uint64_t data = m->data_size + m->bss_size;
    if (rl_vm_set(&hos.vm, m->base, m->text_size, RL_VM_RX, RO_STATIC, RL_VM_FRESH) ||
        (m->ro_size && rl_vm_set(&hos.vm, m->base + m->ro_off, m->ro_size, RL_VM_R, RO_STATIC, RL_VM_FRESH)) ||
        (data && rl_vm_set(&hos.vm, m->base + m->data_off, data, RL_VM_RW, RO_MUTABLE, RL_VM_FRESH)) ||
        rl_vm_kernel_write_checked(&hos.vm, m->base, m->image, m->image_size)) {
        discard(m);
        release(src, m->image_size);
        if (m->bss_size)
            release(bss, m->bss_size);
        return KR_OUT_OF_MEMORY;
    }
    *slot = (ro_mapping){ m, src, bss };
    rl_dispatch_restore(m->base, m->text_size);
    rl_log(RL_LOG_INFO, "ldr:ro", "loaded %s at 0x%llx", m->name, (unsigned long long)m->base);
    return KR_SUCCESS;
}

static void unmap_module(ro_mapping *slot)
{
    const rl_switch_module *m = slot->module;
    rl_dispatch_drop(m->base, m->text_size);
    if (m->data_size)
        rl_vm_kernel_copy(&hos.vm, slot->src + m->data_off, m->base + m->data_off, m->data_size);
    if (m->bss_size) {
        rl_vm_kernel_copy(&hos.vm, slot->bss, m->base + m->image_size, m->bss_size);
        release(slot->bss, m->bss_size);
    }
    discard(m);
    release(slot->src, m->image_size);
    rl_log(RL_LOG_INFO, "ldr:ro", "unloaded %s at 0x%llx", m->name, (unsigned long long)m->base);
    *slot = (ro_mapping){ 0 };
}

static rl_result load_module(rl_ipc_req *r, uint64_t addr, uint64_t size, uint64_t bss, uint64_t bss_size)
{
    rl_result rc = source_range(addr, size);
    if (rc)
        return rc;
    if (bss_size) {
        rc = source_range(bss, bss_size);
        if (rc)
            return rc;
        if (addr < bss + bss_size && bss < addr + size)
            return RO_ERROR(1027);
    }
    rl_vm_resolve(&hos.vm, addr, size);
    const uint8_t *bytes = hos.vm.base + addr;
    const char *name = "(unknown)";
    for (uint32_t i = 0; program && i < program->nro_count; i++) {
        const rl_switch_module *m = &program->nros[i];
        if (!memcmp(bytes + 0x40, m->image + 0x40, 32))
            name = m->name;
        if (size != m->image_size || memcmp(bytes, m->image, size))
            continue;
        if (m->bss_size != bss_size)
            return RO_ERROR(11);
        uint8_t hash[32];
        digest(m->image, size, hash);
        if (!authorized(hash))
            return RO_ERROR(9);
        rc = map_module(m, addr, bss);
        if (!rc)
            memcpy(rl_ipc_out(r, 8), &m->base, 8);
        return rc;
    }
    char hex[65];
    rl_data_sha256(bytes, size, hex);
    rl_ipc_stop(r, "ldr:ro", "LoadModule: unbuilt NRO %.96s (%llu bytes, SHA-256 %s); rebuild with this module",
                name, (unsigned long long)size, hex);
    return RO_ERROR(4);
}

static rl_result request_locked(rl_ipc_req *r)
{
    if (!r->has_pid || r->pid != HOS_PID)
        return RO_ERROR(1031);
    uint64_t args[5] = { 0 };
    uint32_t words = r->cmd == 4 ? 1 : r->cmd == 0 ? 5 : r->cmd == 1 || r->cmd == 3 ? 2 : 3;
    if (!rl_srv_in(r, args, words * 8))
        return RO_ERROR(1026);
    if (r->cmd == 4) {
        if (r->n_in_copy != 1 || r->in_copy[0] != HOS_CUR_PROCESS)
            return RO_ERROR(1031);
        if (owner)
            return RO_ERROR(1030);
        owner = r->self->state;
        return KR_SUCCESS;
    }
    if (owner != r->self->state)
        return RO_ERROR(1030);
    uint64_t addr = args[1];
    if (addr & (HOS_PAGE - 1))
        return RO_ERROR(1025);
    switch (r->cmd) {
    case 0: return load_module(r, addr, args[2], args[3], args[4]);
    case 1:
        for (unsigned i = 0; i < RO_LIMIT; i++) {
            ro_mapping *slot = &owner->mappings[i];
            if (slot->module && slot->module->base == addr) {
                unmap_module(slot);
                return KR_SUCCESS;
            }
        }
        return RO_ERROR(1028);
    case 2:
    case 10: return register_record(r, addr, args[2]);
    case 3:
        for (unsigned i = 0; i < RO_LIMIT; i++) {
            ro_record *rec = &owner->records[i];
            if (rec->bytes && rec->addr == addr) {
                unregister_record(rec);
                return KR_SUCCESS;
            }
        }
        return RO_ERROR(1029);
    default: return RO_ERROR(1022);
    }
}

static rl_result request(rl_ipc_req *r)
{
    hos_lock();
    rl_result rc = request_locked(r);
    hos_unlock();
    return rc;
}

static void destroy(void *state)
{
    hos_lock();
    if (state == owner) {
        for (unsigned i = 0; i < RO_LIMIT; i++) {
            if (owner->mappings[i].module)
                unmap_module(&owner->mappings[i]);
            if (owner->records[i].bytes)
                unregister_record(&owner->records[i]);
        }
        owner = NULL;
    }
    hos_unlock();
    free(state);
}

static const rl_ipc_cmd commands[] = {
    { 0, "LoadModule", request }, { 1, "UnloadModule", request }, { 2, "RegisterModuleInfo", request },
    { 3, "UnregisterModuleInfo", request }, { 4, "Initialize", request }, { 10, "RegisterModuleInfoEx", request },
};

static const rl_ipc_class service_class = { "ldr:ro", commands, sizeof commands / sizeof commands[0], 0, destroy };

static rl_ipc_object *service_factory(void)
{
    ro_session *s = calloc(1, sizeof *s);
    rl_ipc_object *obj = s ? rl_srv_object(&service_class, s) : NULL;
    if (!obj)
        free(s);
    return obj;
}

void rl_srv_install_ldrro(void)
{
    program = NULL;
    owner = NULL;
    rl_ipc_register_service("ldr:ro", service_factory);
    rl_ipc_register_service("ro:1", service_factory);
}
