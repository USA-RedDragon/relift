/**
 * @file loader.c
 * @brief rl_switch_main: process start-up for a lifted Switch title. Maps the
 * NSO modules relift lifted, registers the static units and fsp-srv, links
 * the hooks' symbols, attaches the main thread and runs the entry.
 */
#include "loader.h"

#include "hos.h"
#include "am.h"
#include "hos_mods.h"
#include "owncode.h"
#include "services.h"

#include <relift/arm64/native.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

static const rl_switch_hook *g_hooks[RL_SWITCH_HOOKS];
static uint32_t g_nhooks;

uint8_t rl_switch_hooked[RL_SWITCH_HOOKED_MODULES];

static const rl_switch_native_module *g_native;
static uint32_t g_nnative;
static uint64_t g_origin;

int rl_switch_set_native(const rl_switch_native_module *mods, uint32_t count, uint64_t origin,
                        const rl_arm64_native_hook *hooks, uint32_t hook_count)
{
    /* Whatever the previous call left (modules and host call table) goes first, so a failure keeps nothing. */
    g_native = NULL;
    g_nnative = 0;
    g_origin = 0;
    rl_arm64_native_set_hooks(NULL, 0);
    if (!rl_arm64_native_host() || !mods || !count || !origin || (hook_count && !hooks))
        return -1;
    for (uint32_t i = 0; i < hook_count; i++)
        if (!hooks[i].fn) {
            rl_log(RL_LOG_ERROR, "loader", "native execution: host call table entry %u has no function", i);
            return -1;
        }
    for (uint32_t i = 0; i < count; i++)
        for (uint32_t j = 0; j < mods[i].site_count; j++)
            if (mods[i].sites[j].kind == RL_NATIVE_ENTRY && mods[i].sites[j].arg >= hook_count) {
                rl_log(RL_LOG_ERROR, "loader",
                       "native execution: module %u patches an entry with hook %u but the host call table has %u entries",
                       i, mods[i].sites[j].arg, hook_count);
                return -1;
            }
    if (rl_arm64_native_set_hooks(hooks, hook_count) != 0)
        return -1;
    rl_arm64_native_set_svc(rl_svc);
    g_native = mods;
    g_nnative = count;
    g_origin = origin;
    return 0;
}

static const rl_switch_hook *g_auto[RL_SWITCH_HOOKS];
static uint32_t g_nauto;

int rl_switch_register_auto_hook(const rl_switch_hook *h)
{
    if (!h || !h->wants || g_nauto >= RL_SWITCH_HOOKS)
        return -1;
    g_auto[g_nauto++] = h;
    return 0;
}

int rl_switch_add_hook(const rl_switch_hook *h)
{
    if (!h || g_nhooks >= RL_SWITCH_HOOKS)
        return -1;
    g_hooks[g_nhooks++] = h;
    return 0;
}

static uint64_t align_up(uint64_t v) { return (v + HOS_PAGE - 1) & ~(HOS_PAGE - 1); }

static uint64_t align_down(uint64_t v) { return v & ~(HOS_PAGE - 1); }

static int in_range(uint64_t off, uint64_t size, uint64_t whole)
{
    return off <= whole && size <= whole - off;
}

/** @brief The mapped extent of a module: from its lowest segment to the end of data and bss. */
static void module_extent(const rl_switch_module *m, uint64_t *lo, uint64_t *hi)
{
    uint64_t end = m->data_off + m->data_size + m->bss_size;
    uint64_t t = m->text_off + m->text_size, r = m->ro_off + m->ro_size;
    *lo = m->base + m->text_off;
    *hi = m->base + align_up(end > t ? (end > r ? end : r) : (t > r ? t : r));
}

/** @brief Checks one module's description; prints why and returns -1 when it cannot be loaded. */
static int check_module(const rl_switch_module *m)
{
    uint64_t text_end, ro_end;
    if (!m->name)
        return -1;
    if ((m->base & (HOS_PAGE - 1)) || (m->text_off & (HOS_PAGE - 1)) || (m->ro_off & (HOS_PAGE - 1)) ||
        (m->data_off & (HOS_PAGE - 1))) {
        rl_log(RL_LOG_ERROR, "loader", "module %s: base and segment offsets must be 0x1000 aligned", m->name);
        return -1;
    }
    if (!m->image || !in_range(m->text_off, m->text_size, m->image_size) ||
        !in_range(m->ro_off, m->ro_size, m->image_size) || !in_range(m->data_off, m->data_size, m->image_size)) {
        rl_log(RL_LOG_ERROR, "loader", "module %s: a segment lies outside its image", m->name);
        return -1;
    }
    text_end = m->text_off + align_up(m->text_size);
    ro_end = m->ro_off + align_up(m->ro_size);
    if (text_end > m->ro_off || ro_end > m->data_off) {
        rl_log(RL_LOG_ERROR, "loader", "module %s: text, rodata and data must not overlap and must be in that order",
               m->name);
        return -1;
    }
    return 0;
}

static int map_segment(const rl_switch_module *m, const char *what, uint64_t off, uint64_t size, uint32_t perm,
                       uint32_t state)
{
    rl_result rc;
    if (!size)
        return 0;
    rc = rl_hos_map_segment(m->base + off, align_up(size), perm, state);
    if (rc != KR_SUCCESS) {
        rl_log(RL_LOG_ERROR, "loader", "module %s: mapping %s at 0x%llx (0x%llx bytes) failed: result 0x%x", m->name,
               what, (unsigned long long)(m->base + off), (unsigned long long)align_up(size), rc);
        return -1;
    }
    return 0;
}

uint64_t rl_switch_native_bank(uint64_t *code_free, const rl_fn_entry *entries, uint32_t count)
{
    uint64_t base = (*code_free + RL_NATIVE_BANK_SIZE - 1) & ~(uint64_t)(RL_NATIVE_BANK_SIZE - 1);
    rl_arm64_native_slots slots;
    const void *image = rl_arm64_native_bank(base, entries, count);
    if (!image || rl_arm64_native_slots_fill(&slots) != 0 ||
        rl_hos_map_segment(base, RL_NATIVE_BANK_SIZE, HOS_PERM_RX, MS_INACCESSIBLE) != KR_SUCCESS ||
        rl_hos_map_segment(base + RL_NATIVE_BANK_SIZE, RL_NATIVE_BANK_SIZE, HOS_PERM_R, MS_INACCESSIBLE) != KR_SUCCESS ||
        rl_vm_map_host_file(&hos.vm, base, image, RL_NATIVE_BANK_SIZE, NULL, 0) != 0)
        return 0;
    rl_vm_kernel_write(&hos.vm, base + RL_NATIVE_BANK_SIZE, &slots, sizeof slots);
    uintptr_t host = (uintptr_t)hos.vm.base + base;
    if (!rl_own_code_add(host, host + RL_NATIVE_BANK_SIZE))
        return 0;
    *code_free = base + 2 * RL_NATIVE_BANK_SIZE;
    return base;
}

static int load_module(const rl_switch_module *m, bool native)
{
    if (map_segment(m, "text", m->text_off, m->text_size, HOS_PERM_RX, MS_CODE_STATIC) != 0 ||
        map_segment(m, "rodata", m->ro_off, m->ro_size, HOS_PERM_R, MS_CODE_STATIC) != 0 ||
        map_segment(m, "data", m->data_off, m->data_size + m->bss_size, HOS_PERM_RW, MS_CODE_MUTABLE) != 0)
        return -1;
    if (m->text_size && !native)
        rl_vm_kernel_write(&hos.vm, m->base + m->text_off, m->image + m->text_off, m->text_size);
    if (m->ro_size)
        rl_vm_kernel_write(&hos.vm, m->base + m->ro_off, m->image + m->ro_off, m->ro_size);
    if (m->data_size)
        rl_vm_kernel_write(&hos.vm, m->base + m->data_off, m->image + m->data_off, m->data_size);
    return 0;
}

/** @brief Maps a module's native island, fills its slots, adds its trap sites and sends its text to the native entry. */
static int load_native(rl_startup *tx, const rl_switch_module *m, const rl_switch_native_module *n)
{
    uint64_t at = m->base + n->island_off;
    rl_arm64_native_slots s;
    if ((n->island_code_size &&
         map_segment(m, "native island", n->island_off, n->island_code_size, HOS_PERM_RX, MS_INACCESSIBLE) != 0) ||
        (n->island_size > n->island_code_size &&
         map_segment(m, "native slots", n->island_off + n->island_code_size, n->island_size - n->island_code_size,
                     HOS_PERM_RW, MS_INACCESSIBLE) != 0))
        return -1;
    char path[512];
    if (rl_vm_map_host_file(&hos.vm, m->base + m->text_off, n->text, m->text_size, path, sizeof path) == 0 &&
        rl_vm_map_host_file(&hos.vm, at, n->island, n->island_code_size, path, sizeof path) == 0) {
        rl_vm_kernel_write(&hos.vm, at + n->island_code_size, n->island + n->island_code_size,
                           n->island_size - n->island_code_size);
        rl_log(RL_LOG_INFO, "loader", "module %s: native text and island mapped from %s", m->name, path);
    } else {
        rl_log(RL_LOG_WARN, "loader",
               "module %s: native text and island copied into anonymous memory (its file pages could not be mapped)",
               m->name);
        rl_vm_kernel_write(&hos.vm, m->base + m->text_off, n->text, m->text_size);
        rl_vm_kernel_write(&hos.vm, at, n->island, n->island_size);
    }
    if (rl_arm64_native_slots_fill(&s) != 0 || rl_arm64_native_add_sites(n->sites, n->site_count, m->base) != 0 ||
        rl_arm64_native_add_code(m->base + m->text_off, m->base + m->text_off + m->text_size) != 0 ||
        rl_arm64_native_add_code(at, at + n->island_code_size) != 0) {
        rl_log(RL_LOG_ERROR, "loader", "module %s: this host cannot run its code natively", m->name);
        return -1;
    }
    rl_vm_kernel_write(&hos.vm, at + n->slots_off, &s, sizeof s);
    rl_arm64_native_set_exit(at + n->exit_off);
    uintptr_t host = (uintptr_t)hos.vm.base;
    uintptr_t text = host + m->base + m->text_off, island = host + at;
    if ((m->text_size && !rl_own_code_add(text, text + m->text_size)) ||
        (n->island_code_size && !rl_own_code_add(island, island + n->island_code_size))) {
        rl_log(RL_LOG_ERROR, "loader", "module %s: native code range registry is full", m->name);
        return -1;
    }
    for (uint64_t a = m->base + m->text_off; a < m->base + m->text_off + m->text_size; a += 4)
        if (rl_startup_set(tx, a, rl_arm64_native_enter) != 0)
            return -1;
    rl_log(RL_LOG_INFO, "loader", "module %s runs natively at 0x%llx: %u trap sites, island 0x%llx bytes", m->name,
           (unsigned long long)m->base, n->site_count, (unsigned long long)n->island_size);
    return 0;
}

enum {
    DT_NULL = 0,
    DT_PLTRELSZ = 2,
    DT_HASH = 4,
    DT_STRTAB = 5,
    DT_SYMTAB = 6,
    DT_RELA = 7,
    DT_RELASZ = 8,
    DT_STRSZ = 10,
    DT_JMPREL = 23,
    R_ABS64 = 257,
    R_GLOB_DAT = 1025,
    R_JUMP_SLOT = 1026,
    SYM_SIZE = 24,
    RELA_SIZE = 24
};

typedef struct dyn_info {
    uint64_t symtab, nsyms, strtab, strsz;
    uint64_t rela[2], relasz[2];
} dyn_info;

static bool img64(const rl_switch_module *m, uint64_t off, uint64_t *v)
{
    if (!in_range(off, 8, m->image_size))
        return false;
    memcpy(v, m->image + off, 8);
    return true;
}

static bool img32(const rl_switch_module *m, uint64_t off, uint32_t *v)
{
    if (!in_range(off, 4, m->image_size))
        return false;
    memcpy(v, m->image + off, 4);
    return true;
}

/** @brief Reads the dynamic section MOD0 names; false when the module has none. */
static bool dyn_of(const rl_switch_module *m, dyn_info *d)
{
    uint32_t mod0, magic, rel;
    if (!img32(m, m->text_off + 4, &mod0) || !img32(m, mod0, &magic) || memcmp(&magic, "MOD0", 4) ||
        !img32(m, (uint64_t)mod0 + 4, &rel))
        return false;
    uint64_t at = (uint64_t)mod0 + (uint64_t)(int64_t)(int32_t)rel, hash = 0;
    memset(d, 0, sizeof *d);
    for (;; at += 16) {
        uint64_t tag, val;
        if (!img64(m, at, &tag) || !img64(m, at + 8, &val))
            return false;
        if (tag == DT_NULL)
            break;
        switch (tag) {
        case DT_SYMTAB:
            d->symtab = val;
            break;
        case DT_STRTAB:
            d->strtab = val;
            break;
        case DT_STRSZ:
            d->strsz = val;
            break;
        case DT_HASH:
            hash = val;
            break;
        case DT_RELA:
            d->rela[0] = val;
            break;
        case DT_RELASZ:
            d->relasz[0] = val;
            break;
        case DT_JMPREL:
            d->rela[1] = val;
            break;
        case DT_PLTRELSZ:
            d->relasz[1] = val;
            break;
        default:
            break;
        }
    }
    uint32_t nchain;
    if (hash && img32(m, hash + 4, &nchain))
        d->nsyms = nchain;
    else if (d->strtab > d->symtab)
        d->nsyms = (d->strtab - d->symtab) / SYM_SIZE;
    return d->symtab && d->strtab && in_range(d->strtab, d->strsz, m->image_size);
}

/** @brief Name, section index and value of symbol i; NULL when it is out of range. */
static const char *sym_of(const rl_switch_module *m, const dyn_info *d, uint64_t i, uint16_t *shndx, uint64_t *value)
{
    uint64_t at = d->symtab + i * SYM_SIZE;
    uint32_t name;
    if (i >= d->nsyms || !in_range(at, SYM_SIZE, m->image_size) || !img32(m, at, &name) || name >= d->strsz)
        return NULL;
    memcpy(shndx, m->image + at + 6, 2);
    img64(m, at + 8, value);
    const char *s = (const char *)m->image + d->strtab + name;
    return memchr(s, 0, d->strsz - name) ? s : NULL;
}

static rl_fn hook_replace(const char *name)
{
    for (uint32_t h = 0; h < g_nhooks; h++)
        if (g_hooks[h]->replace) {
            rl_fn f = g_hooks[h]->replace(g_hooks[h]->user, name);
            if (f)
                return f;
        }
    return NULL;
}

static void hook_defined(const char *name, uint64_t addr)
{
    for (uint32_t h = 0; h < g_nhooks; h++)
        if (g_hooks[h]->defined)
            g_hooks[h]->defined(g_hooks[h]->user, name, addr);
}

static uint64_t hook_import(const char *name)
{
    for (uint32_t h = 0; h < g_nhooks; h++)
        if (g_hooks[h]->import) {
            uint64_t a = g_hooks[h]->import(g_hooks[h]->user, name);
            if (a)
                return a;
        }
    return 0;
}

/** @brief Tells the hooks the module's definitions and replaces those they name; returns the number replaced or -1. */
static int replace_exports(rl_startup *tx, const rl_switch_module *m, const dyn_info *d, uint64_t *code_free)
{
    rl_fn_entry *e = NULL;
    uint32_t n = 0;
    for (uint64_t i = 1; i < d->nsyms; i++) {
        uint16_t shndx;
        uint64_t value;
        const char *name = sym_of(m, d, i, &shndx, &value);
        if (name && shndx && value)
            hook_defined(name, m->base + value);
        rl_fn f = name && shndx && value ? hook_replace(name) : NULL;
        if (!f)
            continue;
        rl_fn_entry *ne = realloc(e, (n + 1) * sizeof *e);
        if (!ne) {
            free(e);
            return -1;
        }
        e = ne;
        e[n++] = (rl_fn_entry){ m->base + value, 4, RL_FN_OVERRIDE, f };
    }
    if (!n)
        return 0;
    rl_unit *u = calloc(1, sizeof *u);
    if (!u) {
        free(e);
        return -1;
    }
    *u = (rl_unit){
        .abi_version = RL_ABI_VERSION,
        .ctx_size = sizeof(rl_ctx),
        .fn_count = n,
        .fns = e,
        .name = m->name,
        .flags = RL_UNIT_HOST,
    };
    if (g_native) {
        /* Native calls do not consult dispatch. Give rtld the addresses of
         * executable thunks before it binds the importing modules' PLTs. */
        uint64_t bank = rl_switch_native_bank(code_free, e, n);
        if (!bank)
            return -1;
        uint32_t next = 0;
        for (uint64_t i = 1; i < d->nsyms && next < n; ++i) {
            uint16_t shndx;
            uint64_t value;
            const char *name = sym_of(m, d, i, &shndx, &value);
            if (!name || !shndx || m->base + value != e[next].guest_addr || hook_replace(name) != e[next].fn)
                continue;
            uint64_t target = bank + 4u * next++ - m->base;
            rl_vm_kernel_write(&hos.vm, m->base + d->symtab + i * SYM_SIZE + 8, &target, 8);
        }
        if (next != n)
            return -1;
    }
    const rl_unit *list[1] = { u };
    int rc = rl_startup_units(tx, list, 1);
    if (!g_native)
        free(e);
    free(u);
    return rc == 0 ? (int)n : -1;
}

/** @brief True when a module of p other than m defines name: the guest's own loader binds those. */
static bool defined_elsewhere(const rl_switch_program *p, const rl_switch_module *m, const char *name)
{
    for (uint32_t i = 0; i < p->module_count; i++) {
        const rl_switch_module *o = &p->modules[i];
        dyn_info d;
        if (o == m || !o->image || !dyn_of(o, &d))
            continue;
        for (uint64_t k = 1; k < d.nsyms; k++) {
            uint16_t shndx;
            uint64_t value;
            const char *s = sym_of(o, &d, k, &shndx, &value);
            if (s && shndx && value && !strcmp(s, name))
                return true;
        }
    }
    return false;
}

/** @brief True when the program carries the console's dynamic loader, a module named rtld. */
static bool has_rtld(const rl_switch_program *p)
{
    for (uint32_t i = 0; i < p->module_count; i++)
        if (p->modules[i].name && !strcmp(p->modules[i].name, "rtld"))
            return true;
    return false;
}

/**
 * @brief Writes the module's relocations against undefined symbols the hooks
 * resolve and no other module defines; returns how many. An import another
 * module defines is left to the guest's dynamic loader, which binds it to that
 * module's export (replaced by the hook when the hook replaces it). PLT slots
 * are left to rtld when the program has one: it aborts unless every slot still
 * holds its link-time value, then writes every slot itself, the bound address
 * or, for a symbol no module defines, the relocated link-time value.
 */
static int resolve_imports(const rl_switch_program *p, const rl_switch_module *m, const dyn_info *d)
{
    uint64_t lo, hi;
    int n = 0;
    bool rtld_binds_plt = has_rtld(p);
    module_extent(m, &lo, &hi);
    for (int t = 0; t < 2; t++)
        for (uint64_t at = d->rela[t]; d->rela[t] && at + RELA_SIZE <= d->rela[t] + d->relasz[t]; at += RELA_SIZE) {
            uint64_t off, info, addend;
            if (!img64(m, at, &off) || !img64(m, at + 8, &info) || !img64(m, at + 16, &addend))
                break;
            uint32_t type = (uint32_t)info;
            if (type != R_ABS64 && type != R_GLOB_DAT && type != R_JUMP_SLOT)
                continue;
            if (type == R_JUMP_SLOT && rtld_binds_plt)
                continue;
            uint16_t shndx;
            uint64_t value;
            const char *name = sym_of(m, d, info >> 32, &shndx, &value);
            uint64_t where = m->base + off;
            if (!name || shndx || where < lo || where + 8 > hi)
                continue;
            uint64_t a = hook_import(name);
            if (!a || defined_elsewhere(p, m, name))
                continue;
            a += addend;
            rl_vm_kernel_write(&hos.vm, where, &a, 8);
            n++;
        }
    return n;
}

static void mark_hooked(void *flag) { *(uint8_t *)flag = 1; }

static int link_module(rl_startup *tx, const rl_switch_program *p, uint32_t i, uint64_t *code_free)
{
    const rl_switch_module *m = &p->modules[i];
    dyn_info d;
    if (!g_nhooks || !dyn_of(m, &d))
        return 0;
    int replaced = replace_exports(tx, m, &d, code_free);
    if (replaced < 0) {
        rl_log(RL_LOG_ERROR, "loader", "module %s: replacing its functions failed", m->name);
        return -1;
    }
    if (replaced && i < RL_SWITCH_HOOKED_MODULES &&
        rl_startup_defer(tx, mark_hooked, NULL, &rl_switch_hooked[i]) != 0)
        return -1;
    int imported = resolve_imports(p, m, &d);
    if (replaced || imported)
        rl_log(RL_LOG_INFO, "loader", "module %s: hooks replaced functions: %d, resolved imports: %d", m->name,
               replaced, imported);
    return 0;
}

typedef struct main_args {
    const rl_switch_program *p;
} main_args;

/** @brief Tells the data mods which module is main: the one named main, else the second (after rtld), else the first. */
static void attach_mods(const rl_switch_program *p)
{
    const rl_switch_module *m = NULL;
    for (uint32_t i = 0; i < p->module_count && !m; i++)
        if (p->modules[i].name && !strcmp(p->modules[i].name, "main"))
            m = &p->modules[i];
    if (!m && p->module_count)
        m = &p->modules[p->module_count > 1 ? 1 : 0];
    if (m)
        rl_hos_mods_attach(m->base, m->build_id);
}

static const rl_switch_program *g_program;

/** @brief Report peek: bytes of a module's image (text, rodata, data as loaded), never bss or other memory. */
static bool report_peek(uint64_t a, void *out, size_t n)
{
    const rl_switch_program *p = g_program;
    for (uint32_t i = 0; p && i < p->module_count; i++) {
        const rl_switch_module *m = &p->modules[i];
        if (a >= m->base && a - m->base <= m->image_size && n <= m->image_size - (a - m->base)) {
            memcpy(out, rl_mem_base() + a, n);
            return true;
        }
    }
    return false;
}

/** @brief Report place: the module segment that holds a. */
static void report_where(uint64_t a, char *buf, size_t n)
{
    const rl_switch_program *p = g_program;
    for (uint32_t i = 0; p && i < p->module_count; i++) {
        const rl_switch_module *m = &p->modules[i];
        if (a < m->base)
            continue;
        uint64_t off = a - m->base;
        const char *seg = off >= m->text_off && off - m->text_off < m->text_size   ? "text"
                          : off >= m->ro_off && off - m->ro_off < m->ro_size       ? "rodata"
                          : off >= m->data_off && off - m->data_off < m->data_size ? "data"
                          : off >= m->data_off + m->data_size && off - m->data_off - m->data_size < m->bss_size
                              ? "bss"
                              : NULL;
        if (seg) {
            snprintf(buf, n, "%s %s segment", m->name ? m->name : "?", seg);
            return;
        }
    }
    snprintf(buf, n, "no module (heap, stack or unmapped)");
}

static const rl_report_guest g_report_guest = { report_peek, report_where, 4, NULL };

/** @brief Tells stop reports the program's identity and modules. */
static void report_program(const rl_switch_program *p)
{
    char v[64];
    g_program = p;
    rl_report_set_guest(&g_report_guest);
    rl_report_info("guest", "switch");
    snprintf(v, sizeof v, "%016llx", (unsigned long long)p->program_id);
    rl_report_info("program", v);
    for (uint32_t i = 0; i < p->module_count; i++) {
        const rl_switch_module *m = &p->modules[i];
        rl_report_module(m->name, m->base, m->image_size + m->bss_size, m->build_id);
    }
}

static void write_mod(void *user, uint64_t addr, const uint8_t *bytes, uint32_t size)
{
    (void)user;
    rl_vm_kernel_write(&hos.vm, addr, bytes, size);
}

/** @brief Guest memory for mods (relift_guest_memory): reserved pages above the program's regions, mapped read and write. */
static uint64_t mod_memory(uint64_t size)
{
    uint64_t at = 0;
    if (rl_hos_reserve(size, HOS_PAGE, &at) != KR_SUCCESS || rl_hos_reserved_set(at, size, RL_VM_RW, RL_VM_FRESH) != 0)
        return 0;
    return at;
}

static void read_mod(void *user, uint64_t addr, uint8_t *bytes, uint32_t size)
{
    (void)user;
    rl_vm_kernel_read(&hos.vm, bytes, addr, size);
}

static int run_program(void *arg)
{
    const rl_switch_program *p = ((main_args *)arg)->p;
    rl_hos_config cfg;
    uint64_t lo = UINT64_MAX, hi = 0, top = 0;
    rl_ctx *c = NULL;
    rl_result rc;
    int ret;
    if (!p || !p->modules || p->module_count == 0) {
        rl_log(RL_LOG_ERROR, "loader", "the program has no modules");
        return 1;
    }
    static rl_switch_program moved_p;
    if (g_native) {
        rl_switch_module *moved = calloc(p->module_count, sizeof *moved);
        if (g_nnative != p->module_count || !moved) {
            rl_log(RL_LOG_ERROR, "loader", "native execution: %u native modules for %u modules", g_nnative,
                   p->module_count);
            free(moved);
            return 1;
        }
        for (uint32_t i = 0; i < p->module_count; i++) {
            moved[i] = p->modules[i];
            moved[i].base += g_origin;
        }
        moved_p = *p;
        moved_p.modules = moved;
        moved_p.entry += g_origin;
        p = &moved_p;
    }
    for (uint32_t i = 0; i < p->module_count; i++) {
        uint64_t mlo, mhi;
        if (check_module(&p->modules[i]) != 0)
            return 1;
        module_extent(&p->modules[i], &mlo, &mhi);
        if (g_native && p->modules[i].base + g_native[i].island_off + g_native[i].island_size > mhi)
            mhi = p->modules[i].base + g_native[i].island_off + g_native[i].island_size;
        if (mlo < lo)
            lo = mlo;
        if (mhi > hi)
            hi = mhi;
    }
    if ((p->nro_count && (!p->nros || g_native)) || (p->nrr_count && !p->nrr_hashes))
        return 1;
    for (uint32_t i = 0; i < p->nro_count; i++) {
        const rl_switch_module *m = &p->nros[i];
        if (check_module(m) != 0 || m->base < hi || m->text_off || !m->text_size ||
            m->image_size > UINT32_MAX || m->bss_size > UINT32_MAX ||
            ((m->image_size | m->bss_size) & (HOS_PAGE - 1)) || m->text_size != m->ro_off ||
            m->ro_off + m->ro_size != m->data_off || m->data_off + m->data_size != m->image_size ||
            m->base > UINT64_MAX - m->image_size - m->bss_size) {
            rl_log(RL_LOG_ERROR, "loader", "invalid NRO layout at index %u", i);
            return 1;
        }
        hi = m->base + m->image_size + m->bss_size;
    }
    {
        const rl_switch_module *f = &p->modules[0];
        if (p->entry < f->base + f->text_off || p->entry >= f->base + f->text_off + align_up(f->text_size)) {
            rl_log(RL_LOG_ERROR, "loader", "entry 0x%llx is outside the text of module %s", (unsigned long long)p->entry,
                   f->name);
            return 1;
        }
    }
    rl_hos_default_config(&cfg);
    if (p->console == RL_CONSOLE_SWITCH2)
        rl_hos_switch2_config(&cfg);
    if (p->application_memory_mib)
        cfg.total_memory = (uint64_t)p->application_memory_mib << 20;
    if (p->mods && p->mod_memory_mib) {
        if (!rl_mods_valid_layout(p->mods))
            return 1;
        for (uint32_t i = 0; i < p->mods->count; i++) {
            const rl_switch_mod_budget *budget = &p->mod_memory_mib[i];
            if ((!budget->mib && !budget->key) || !rl_setting_bool(p->mods->mods[i].key))
                continue;
            uint32_t mib = budget->mib;
            if (budget->key) {
                const rl_setting_def *def = rl_settings_def(budget->key);
                if (!def || (def->type != RL_SETTING_FLOAT && def->type != RL_SETTING_INT)) {
                    rl_log(RL_LOG_ERROR, "loader", "unknown numeric memory setting: %s", budget->key);
                    return 1;
                }
                double value = def->type == RL_SETTING_FLOAT ? rl_setting_float(budget->key)
                                                            : (double)rl_setting_int(budget->key);
                uint32_t j = 0;
                while (j < budget->count && value > budget->steps[j].through)
                    j++;
                if (j == budget->count) {
                    rl_log(RL_LOG_ERROR, "loader", "memory table does not cover %s", budget->key);
                    return 1;
                }
                mib = budget->steps[j].mib;
            }
            uint64_t extra = (uint64_t)mib << 20;
            if (extra > INT64_MAX - cfg.total_memory) {
                rl_log(RL_LOG_ERROR, "loader", "application memory exceeds the signed resource limit");
                return 1;
            }
            cfg.total_memory += extra;
        }
    }
    if (p->application_memory_mib || p->mod_memory_mib)
        rl_log(RL_LOG_INFO, "loader", "application memory: %llu MiB", (unsigned long long)(cfg.total_memory >> 20));
    cfg.address_space_type = p->address_space_type;
    cfg.code_start = align_down(p->modules[0].base);
    if (hi - cfg.code_start > cfg.code_size)
        cfg.code_size = hi - cfg.code_start;
    cfg.program_id = p->program_id;
    cfg.system_resource_size = p->system_resource_size;
    cfg.native_origin = g_native ? g_origin : 0;
    rl_am_set_display_version(p->display_version);
    cfg.main_prio = p->main_prio;
    cfg.main_core = p->main_core;
    if (p->main_stack_size)
        cfg.main_stack_size = p->main_stack_size;
    if (rl_hos_init(&cfg) != 0) {
        rl_log(RL_LOG_ERROR, "loader", "cannot start the process (address space type %u)", p->address_space_type);
        return 1;
    }
    rl_startup *tx = rl_startup_begin();
    if (!tx)
        goto failed;
    if (lo < hos.lay.code_start || hi > hos.lay.code_end) {
        rl_log(RL_LOG_ERROR, "loader", "modules span 0x%llx-0x%llx but the code region is 0x%llx-0x%llx",
               (unsigned long long)lo, (unsigned long long)hi, (unsigned long long)hos.lay.code_start,
               (unsigned long long)hos.lay.code_end);
        goto failed;
    }
    uint64_t code_free = align_up(hi);
    for (uint32_t h = 0; h < g_nhooks; h++)
        if (g_hooks[h]->start && g_hooks[h]->start(g_hooks[h]->user, &code_free) != 0) {
            rl_log(RL_LOG_ERROR, "loader", "hook %s failed to start", g_hooks[h]->name ? g_hooks[h]->name : "?");
            goto failed;
        }
    uint32_t unit_count = p->units ? p->unit_count : 0;
    if (rl_startup_flat(tx, lo, hi, p->units, unit_count, p->image_id) != 0) {
        rl_log(RL_LOG_ERROR, "loader", "cannot register static units in the dispatch table");
        goto failed;
    }
    if (!unit_count && !g_native)
        rl_log(RL_LOG_WARN, "loader", "no static units are linked into this program");
    for (uint32_t i = 0; i < p->module_count; i++)
        if (load_module(&p->modules[i], g_native != NULL) != 0 ||
            (g_native && load_native(tx, &p->modules[i], &g_native[i]) != 0))
            goto failed;
    if (g_native) {
        uint64_t glo = (uint64_t)(uintptr_t)hos.vm.map_start, ghi = glo + hos.vm.map_len;
        if (rl_arm64_native_guard(glo, ghi) == 0)
            rl_log(RL_LOG_INFO, "loader", "host system calls from guest code stop the program (0x%llx-0x%llx)",
                   (unsigned long long)glo, (unsigned long long)ghi);
        else
            rl_log(RL_LOG_WARN, "loader", "this host cannot stop host system calls from guest code");
        uint32_t wx, anon;
        if (rl_vm_exec_audit(&hos.vm, &wx, &anon) == 0)
            rl_log(wx ? RL_LOG_ERROR : RL_LOG_INFO, "loader", "executable guest mappings: %u writable, %u anonymous", wx,
                   anon);
    }
    for (uint32_t i = 0; i < p->module_count; i++)
        if (link_module(tx, p, i, &code_free) != 0)
            goto failed;
    attach_mods(p);
    report_program(p);
    if (p->code_map_count) {
#if defined(RL_HOTLOAD)
        rl_fn cold_first = rl_dispatch_cold;
#else
        rl_fn cold_first = NULL;
#endif
        if (rl_startup_code_maps(tx, p->code_maps, p->code_map_count, cold_first) != 0) {
            rl_log(RL_LOG_ERROR, "loader", "the code maps disagree with the lifted units");
            goto failed;
        }
    }
    if (rl_ldrro_prepare(p) != 0)
        goto failed;
    if (p->mods && rl_mods_attach(p->mods, read_mod, write_mod, NULL) != 0)
        goto failed;
    rl_mods_set_memory(mod_memory);
    c = rl_hos_attach_thread(p->main_prio, p->main_core);
    if (!c) {
        rl_log(RL_LOG_ERROR, "loader", "cannot attach the main thread");
        goto failed;
    }
    rc = rl_hos_map_main_stack(cfg.main_stack_size, &top);
    if (rc != KR_SUCCESS) {
        rl_log(RL_LOG_ERROR, "loader", "cannot map the main stack (0x%llx bytes): result 0x%x",
               (unsigned long long)cfg.main_stack_size, rc);
        goto failed;
    }
    if (rl_startup_commit(tx) != 0) {
        tx = NULL;
        goto failed;
    }
    for (uint32_t i = 0; i < p->nro_count; i++)
        rl_dispatch_drop(p->nros[i].base, p->nros[i].image_size + p->nros[i].bss_size);
    ret = rl_hos_run_main(p->entry, top);
    if (ret != RL_OK && rl_common(c)->pend.kind == RL_PEND_EXIT_PROCESS)
        return (int)rl_common(c)->pend.code;
    return 0;

failed:
    if (c)
        rl_hos_detach_thread();
    rl_startup_abort(tx);
    rl_hos_shutdown();
    return 1;
}

static bool is_added(const rl_switch_hook *h)
{
    for (uint32_t i = 0; i < g_nhooks; i++)
        if (g_hooks[i] == h)
            return true;
    return false;
}

/** @brief True when a dynamic symbol of any module (defined or imported) is one the hook wants. */
static bool wants_hook(const rl_switch_program *p, const rl_switch_hook *h)
{
    if (!h->wants || !p || !p->modules || (h->consoles && !(h->consoles & (1u << p->console))))
        return false;
    for (uint32_t i = 0; i < p->module_count; i++) {
        const rl_switch_module *m = &p->modules[i];
        dyn_info d;
        if (!m->image || !dyn_of(m, &d))
            continue;
        for (uint64_t k = 1; k < d.nsyms; k++) {
            uint16_t shndx;
            uint64_t value;
            const char *name = sym_of(m, &d, k, &shndx, &value);
            if (name && *name && h->wants(h->user, name))
                return true;
        }
    }
    return false;
}

/* Static units are emitted into the program even when this loader is in a shared runtime. */
static uintptr_t lifted_code(const rl_switch_program *p)
{
    if (p && p->units)
        for (uint32_t i = 0; i < p->unit_count; ++i) {
            const rl_unit *unit = p->units[i];
            if (unit && unit->fns)
                for (uint32_t j = 0; j < unit->fn_count; ++j)
                    if (unit->fns[j].fn)
                        return (uintptr_t)unit->fns[j].fn;
        }
    return 0;
}

int rl_switch_main(const rl_switch_program *p, int argc, char **argv)
{
#if defined(_WIN32)
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
    rl_switch_declare_settings();
    rl_switch_declare_ports();
    if (p && p->program_id) {
        char id[24];
        snprintf(id, sizeof id, "%016llx", (unsigned long long)p->program_id);
        rl_settings_set_game(id);
    }
    rl_settings_args(argc, argv);
    rl_switch_declare_touchpad_port();
    rl_switch_apply_pac_settings();
    main_args a = { p };
    uint32_t base = g_nhooks;
    for (uint32_t i = 0; i < g_nauto; i++) {
        const rl_switch_hook *h = g_auto[i];
        if (is_added(h) || g_nhooks >= RL_SWITCH_HOOKS || !wants_hook(p, h))
            continue;
        g_hooks[g_nhooks++] = h;
        rl_log(RL_LOG_INFO, "loader", "hook %s turned on by the program's symbols", h->name ? h->name : "?");
    }
    rl_window_quit_on_signals();
    int ret = g_nhooks ? rl_window_main_with_code(run_program, &a, lifted_code(p)) : run_program(&a);
    rl_window_set_events(NULL, NULL); /* installed by rl_srv_install_am */
    while (g_nhooks > base)
        g_hooks[--g_nhooks] = NULL;
    return ret;
}
