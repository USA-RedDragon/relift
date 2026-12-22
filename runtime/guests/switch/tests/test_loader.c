/**
 * @file test_loader.c
 * @brief rl_switch_main with a hand-written lifted unit: module mapping,
 * guest debug strings, exit codes and load errors. Each run happens in a
 * forked child that ends the way a shipped title does.
 */
#include "crash.h"
#include "data_sha256.h"
#include "loader.h"
#include "tc.h"
#include <relift/settings.h>

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <ftw.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define BASE 0x8000000ull

/** @brief Image of the fake module: text, rodata and data, 0x1000 each. */
static uint8_t g_image[0x3000] __attribute__((aligned(16)));
static const char g_msg[] = "PASS foo";

static uint64_t g_mode;

static void say(rl_ctx *c, uint8_t *mem, uint64_t addr, uint64_t len)
{
    c->x[0] = addr;
    c->x[1] = len;
    (void)rl_svc(c, mem, 0x27);
}

#define IMPORTED 0x9000000ull

static uint64_t g_code_free;
static unsigned g_defined;

static uint64_t lifted_export(rl_ctx *restrict c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = 1;
    return RL_OK;
}

static uint64_t host_export(rl_ctx *restrict c, uint8_t *mem)
{
    (void)mem;
    c->x[0] = 2;
    return RL_OK;
}

static uint64_t guarded_entry(rl_ctx *restrict c, uint8_t *mem)
{
    bool hooked_direct = !rl_switch_hooked[0] || rl_indirect(c, BASE + 0x100) == lifted_export;
    bool ordinary_direct = !rl_switch_hooked[0] || rl_indirect(c, BASE + 0x200) == lifted_export;
    rl_fn hooked = hooked_direct ? lifted_export : rl_indirect(c, BASE + 0x100);
    rl_fn ordinary = ordinary_direct ? lifted_export : rl_indirect(c, BASE + 0x200);
    bool ok = rl_switch_hooked[0] && !hooked_direct && ordinary_direct;
    ok = ok && hooked(c, mem) == RL_OK && c->x[0] == 2;
    ok = ok && ordinary(c, mem) == RL_OK && c->x[0] == 1;
    if (ok)
        say(c, mem, BASE + 0x1F00, 9);
    c->x[0] = ok ? 0 : 1;
    return rl_svc(c, mem, 0x07);
}

static uint64_t linked_entry(rl_ctx *restrict c, uint8_t *mem)
{
    if (rl_ld64(mem, BASE + 0x2800) == IMPORTED && rl_ld64(mem, BASE + 0x2808) == IMPORTED + 0x10 &&
        rl_ld64(mem, BASE + 0x2810) == 0)
        say(c, mem, BASE + 0x1F00, 9);
    if (rl_indirect(c, BASE + 0x100)(c, mem) == RL_OK && c->x[0] == 2 &&
        rl_indirect(c, BASE + 0x200)(c, mem) == RL_OK && c->x[0] == 1)
        say(c, mem, BASE + 0x1F10, 9);
    if (g_code_free == BASE + 0x4000)
        say(c, mem, BASE + 0x1F20, 9);
    if (g_defined == 3)
        say(c, mem, BASE + 0x1F30, 9);
    c->x[0] = 0;
    return rl_svc(c, mem, 0x07);
}

/** @brief Mode 3: another module defines the import, so the slots keep their link-time zero. */
static uint64_t left_entry(rl_ctx *restrict c, uint8_t *mem)
{
    if (rl_ld64(mem, BASE + 0x2800) == 0 && rl_ld64(mem, BASE + 0x2808) == 0)
        say(c, mem, BASE + 0x1F00, 9);
    c->x[0] = 0;
    return rl_svc(c, mem, 0x07);
}

/** @brief Mode 4: rtld is in the program, so the PLT slot keeps its link-time zero and the data slot is bound. */
static uint64_t plt_left_entry(rl_ctx *restrict c, uint8_t *mem)
{
    if (rl_ld64(mem, BASE + 0x2800) == 0 && rl_ld64(mem, BASE + 0x2808) == IMPORTED + 0x10)
        say(c, mem, BASE + 0x1F00, 9);
    c->x[0] = 0;
    return rl_svc(c, mem, 0x07);
}

static uint64_t fake_entry(rl_ctx *restrict c, uint8_t *mem)
{
    uint64_t x1 = c->x[1];
    if (g_mode == 6) {
        uint64_t expected = (4096ull + 64 + 32) << 20;
        bool ok = t_svc(c, SVC_GET_INFO, 0, 6, HOS_CUR_PROCESS, 0, 0, 0) == 0 && c->x[1] == expected;
        ok = ok && t_svc(c, SVC_GET_INFO, 0, 21, HOS_CUR_PROCESS, 0, 0, 0) == 0 && c->x[1] == expected;
        ok = ok && hos.cfg.total_memory == expected;
        if (ok)
            say(c, mem, BASE + 0x1000, sizeof g_msg - 1);
        c->x[0] = 0;
        return rl_svc(c, mem, 0x07);
    }
    if (g_mode == 5)
        return guarded_entry(c, mem);
    if (g_mode == 2)
        return linked_entry(c, mem);
    if (g_mode == 3)
        return left_entry(c, mem);
    if (g_mode == 4)
        return plt_left_entry(c, mem);
    if (g_mode == 0) {
        say(c, mem, BASE + 0x1000, sizeof g_msg - 1);
        if (mem[BASE + 0x2000] == 0xAB && mem[BASE + 0x2FFF] == 0x00 && mem[BASE + 0x3000] == 0 &&
            mem[BASE + 0x3FFF] == 0)
            say(c, mem, BASE + 0x1100, 9);
        mem[BASE + 0x3000] = 7;
        if (c->tpidrro_el0 != 0 && c->sp != 0 && (c->sp & 15) == 0 && x1 != 0)
            say(c, mem, BASE + 0x1200, 9);
        c->x[0] = 0;
        return rl_svc(c, mem, 0x07);
    }
    c->x[0] = 0;
    c->x[1] = 0;
    c->x[2] = 0;
    return rl_svc(c, mem, 0x26);
}

static const rl_fn_entry g_fns[] = { { BASE, 4, 0, fake_entry },
                                     { BASE + 0x100, 4, 0, lifted_export },
                                     { BASE + 0x200, 4, 0, lifted_export } };

static const rl_unit g_unit = {
    .abi_version = RL_ABI_VERSION,
    .ctx_size = sizeof(struct rl_ctx),
    .fn_count = 3,
    .fns = g_fns,
    .name = "loader-test",
    .flags = RL_UNIT_HOST,
};

static const rl_unit *const g_units[] = { &g_unit };

static rl_switch_module g_module = {
    .name = "main",
    .base = BASE,
    .image = g_image,
    .image_size = sizeof g_image,
    .text_off = 0,
    .text_size = 0x1000,
    .ro_off = 0x1000,
    .ro_size = 0x1000,
    .data_off = 0x2000,
    .data_size = 0x1000,
    .bss_size = 0x1000,
};

static rl_switch_program g_program = {
    .modules = &g_module,
    .module_count = 1,
    .entry = BASE,
    .address_space_type = 3,
    .main_prio = 44,
    .main_core = 0,
    .main_stack_size = 0x100000,
    .program_id = 0x0100000000012345ull,
    .units = g_units,
    .unit_count = 1,
};

static void fill_image(void)
{
    memset(g_image, 0, sizeof g_image);
    memcpy(g_image + 0x1000, g_msg, sizeof g_msg - 1);
    memcpy(g_image + 0x1100, "PASS data", 9);
    memcpy(g_image + 0x1200, "PASS regs", 9);
    g_image[0x2000] = 0xAB;
}

static int hook_start(void *user, uint64_t *code_free)
{
    (void)user;
    g_code_free = *code_free;
    if (rl_hos_reserve_at(*code_free, 0x1000) != KR_SUCCESS)
        return -1;
    *code_free += 0x1000;
    return 0;
}

static uint64_t hook_import(void *user, const char *symbol)
{
    (void)user;
    return strcmp(symbol, "rl_test_import") ? 0 : IMPORTED;
}

static rl_fn hook_replace(void *user, const char *symbol)
{
    (void)user;
    return strcmp(symbol, "rl_test_export") ? NULL : host_export;
}

static void hook_defined(void *user, const char *symbol, uint64_t addr)
{
    (void)user;
    if (!strcmp(symbol, "rl_test_export") && addr == BASE + 0x100)
        g_defined |= 1;
    else if (!strcmp(symbol, "other_export") && addr == BASE + 0x200)
        g_defined |= 2;
    else
        g_defined |= 4;
}

static const rl_switch_hook g_hook = {
    .name = "loader-test",
    .start = hook_start,
    .import = hook_import,
    .replace = hook_replace,
    .defined = hook_defined,
};

static int auto_wants(void *user, const char *symbol)
{
    (void)user;
    return !strcmp(symbol, "rl_test_import");
}

/** @brief Auto hooks for one console each; the test program is a Switch program, so only the first turns on. */
static const rl_switch_hook g_switch_hook = {
    .name = "loader-switch",
    .wants = auto_wants,
    .consoles = 1u << RL_CONSOLE_SWITCH,
};

static const rl_switch_hook g_switch2_hook = {
    .name = "loader-switch2",
    .wants = auto_wants,
    .consoles = 1u << RL_CONSOLE_SWITCH2,
};

static void put32(uint32_t off, uint32_t v) { memcpy(g_image + off, &v, 4); }
static void put64(uint32_t off, uint64_t v) { memcpy(g_image + off, &v, 8); }

static void put_sym(uint32_t i, uint32_t name, uint16_t shndx, uint64_t value)
{
    uint32_t at = 0x1100 + 24 * i;
    put32(at, name);
    g_image[at + 4] = (uint8_t)(1u << 4 | (shndx ? 2u : 0u));
    memcpy(g_image + at + 6, &shndx, 2);
    put64(at + 8, value);
}

static void put_rela(uint32_t i, uint64_t off, uint32_t sym, uint32_t type, uint64_t addend)
{
    uint32_t at = 0x1300 + 24 * i;
    put64(at, off);
    put64(at + 8, (uint64_t)sym << 32 | type);
    put64(at + 16, addend);
}

/** @brief A module with MOD0, a dynamic section, four symbols and three relocations. */
static void fill_linked_image(void)
{
    static const char strtab[] = "\0rl_test_import\0rl_test_export\0other_export\0";
    memset(g_image, 0, sizeof g_image);
    put32(4, 0x1000);
    memcpy(g_image + 0x1000, "MOD0", 4);
    put32(0x1004, 0x1000);
    put_sym(1, 1, 0, 0);
    put_sym(2, 16, 1, 0x100);
    put_sym(3, 31, 1, 0x200);
    memcpy(g_image + 0x1200, strtab, sizeof strtab);
    put_rela(0, 0x2800, 1, 1025, 0);
    put_rela(1, 0x2808, 1, 257, 0x10);
    put_rela(2, 0x2810, 3, 1026, 0);
    put32(0x1400, 1);
    put32(0x1404, 4);
    const uint64_t dyn[][2] = { { 4, 0x1400 }, { 5, 0x1200 }, { 6, 0x1100 }, { 10, sizeof strtab }, { 7, 0x1300 },
                                { 8, 72 }, { 0, 0 } };
    for (unsigned i = 0; i < sizeof dyn / sizeof dyn[0]; i++) {
        put64(0x2000 + 16 * i, dyn[i][0]);
        put64(0x2008 + 16 * i, dyn[i][1]);
    }
    memcpy(g_image + 0x1F00, "PASS link", 9);
    memcpy(g_image + 0x1F10, "PASS repl", 9);
    memcpy(g_image + 0x1F20, "PASS hook", 9);
    memcpy(g_image + 0x1F30, "PASS defs", 9);
}

static char g_base[PATH_MAX];
static char g_sdmc[PATH_MAX];

static int rm_cb(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static void remove_base(void)
{
    if (g_base[0])
        nftw(g_base, rm_cb, 8, FTW_DEPTH | FTW_PHYS);
    g_base[0] = 0;
    g_sdmc[0] = 0;
}

/** @brief Runs rl_switch_main in a child; output (stdout and stderr) goes to out, the wait status to *status. */
static void run_program(const rl_switch_program *p, char *out, size_t n, int *status)
{
    int fds[2];
    pid_t pid;
    size_t used = 0;
    if (!g_sdmc[0]) {
        const char *base = getenv("TMPDIR");
        if (!base || !*base)
            base = "/tmp";
        snprintf(g_base, sizeof g_base, "%s/relift-loader-XXXXXX", base);
        if (!mkdtemp(g_base))
            _exit(2);
        snprintf(g_sdmc, sizeof g_sdmc, "%s/sdmc/inner", g_base);
    }
    setenv("RELIFT_SDMC", g_sdmc, 1);
    if (pipe(fds) != 0)
        _exit(2);
    fflush(NULL);
    pid = fork();
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        dup2(fds[1], 2);
        close(fds[1]);
        if ((g_mode == 1 || g_mode == 7) && setenv("RELIFT_REPORT_DIR", g_base, 1) != 0)
            _exit(2);
        _exit(rl_switch_main(p, 0, NULL));
    }
    close(fds[1]);
    for (;;) {
        ssize_t k = read(fds[0], out + used, n - 1 - used);
        if (k <= 0)
            break;
        used += (size_t)k;
    }
    out[used] = 0;
    close(fds[0]);
    waitpid(pid, status, 0);
}

static int count_lines(const char *out, const char *text)
{
    int n = 0;
    size_t len = strlen(text);
    for (const char *p = out; (p = strstr(p, text)) != NULL; p += len)
        if (p[len] == '\n' && (p == out || p[-1] == '\n' || p[-1] == ' '))
            n++;
    return n;
}

#define NRO_BASE (BASE + 0x4000)
#define NRO_FN (NRO_BASE + 0x100)

static uint8_t nro[0x3000], nrr[0x1000];

static void hash_bytes(const uint8_t *bytes, size_t size, uint8_t *out)
{
    rl_data_sha256_state s;
    rl_data_sha256_init(&s);
    rl_data_sha256_add(&s, bytes, size);
    rl_data_sha256_final(&s, out);
}

static tc_res ro_call(rl_ctx *c, tc_obj o, uint32_t cmd, uint64_t addr, uint64_t size, uint64_t bss)
{
    tc_req q = tc_new(cmd);
    q.send_pid = true;
    tc_put64(&q, 0);
    if (cmd == 4) {
        q.copy[q.ncopy++] = HOS_CUR_PROCESS;
    } else {
        tc_put64(&q, addr);
        if (cmd != 1 && cmd != 3)
            tc_put64(&q, size);
        if (cmd == 0) {
            tc_put64(&q, bss);
            tc_put64(&q, 0x1000);
        }
    }
    tc_res r = tc_send(c, o, q);
    if (r.svc_rc)
        r.result = r.svc_rc;
    return r;
}

static void exercise_ro(rl_ctx *c, uint8_t *mem)
{
    uint64_t heap = t_heap(c, 0x200000), record = heap + 0x4000, src = heap + 0x8000, bss = heap + 0xc000;
    CHECK(heap);
    tc_obj o = tc_open_service(c, heap, "ldr:ro");
    CHECK(o.handle);
    CHECK(!rl_dispatch_find(NRO_FN));
    CHECK(rl_lookup(c, NRO_FN) != lifted_export);
    CHECK_EQ(rl_vm_query(&hos.vm, NRO_BASE).perm, RL_VM_NONE);
    memcpy(mem + record, nrr, sizeof nrr);
    memcpy(mem + src, nro, sizeof nro);
    CHECK_EQ(ro_call(c, o, 2, record, sizeof nrr, 0).result, RL_MAKE_RESULT(22, 1030));
    CHECK_EQ(ro_call(c, o, 4, 0, 0, 0).result, 0);
    if (g_mode == 1) {
        mem[src + 0x2010] ^= 1;
        ro_call(c, o, 0, src, sizeof nro, bss);
        return;
    }
    if (g_mode == 7) {
        mem[record + 0xff0] ^= 1;
        ro_call(c, o, 2, record, sizeof nrr, 0);
        return;
    }
    CHECK_EQ(ro_call(c, o, 0, src, sizeof nro, bss).result, RL_MAKE_RESULT(22, 9));
    CHECK_EQ(ro_call(c, o, 2, record, sizeof nrr, 0).result, 0);
    CHECK_EQ(ro_call(c, o, 0, src + 1, sizeof nro, bss).result, RL_MAKE_RESULT(22, 1025));
    CHECK_EQ(ro_call(c, o, 0, src, sizeof nro, src).result, RL_MAKE_RESULT(22, 1027));
    tc_res r = ro_call(c, o, 0, src, sizeof nro, bss);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(tc_u64(&r, 0), NRO_BASE);
    CHECK_EQ(rl_vm_query(&hos.vm, NRO_BASE).perm, RL_VM_RX);
    CHECK_EQ(rl_vm_query(&hos.vm, NRO_BASE + 0x1000).perm, RL_VM_R);
    CHECK_EQ(rl_vm_query(&hos.vm, NRO_BASE + 0x2000).perm, RL_VM_RW);
    CHECK_EQ(rl_vm_query(&hos.vm, NRO_BASE + 0x3000).perm, RL_VM_RW);
    CHECK_EQ(rl_vm_query(&hos.vm, src).perm, RL_VM_NONE);
    CHECK_EQ(rl_vm_query(&hos.vm, bss).perm, RL_VM_NONE);
    CHECK_EQ(memcmp(mem + NRO_BASE, nro, sizeof nro), 0);
    CHECK_EQ(mem[NRO_BASE + 0x3000], 0);
    CHECK(rl_indirect(c, NRO_FN) == lifted_export);
    CHECK_EQ(rl_indirect(c, NRO_FN)(c, mem), RL_OK);
    CHECK_EQ(c->x[0], 1);
    mem[NRO_BASE + 0x2000] = 17;
    mem[NRO_BASE + 0x3000] = 23;
    CHECK_EQ(ro_call(c, o, 1, NRO_BASE, 0, 0).result, 0);
    CHECK(!rl_dispatch_find(NRO_FN));
    CHECK(rl_lookup(c, NRO_FN) != lifted_export);
    CHECK_EQ(rl_vm_query(&hos.vm, NRO_BASE).perm, RL_VM_NONE);
    CHECK_EQ(mem[src + 0x2000], 17);
    CHECK_EQ(mem[bss], 23);
    CHECK_EQ(ro_call(c, o, 1, NRO_BASE, 0, 0).result, RL_MAKE_RESULT(22, 1028));
    CHECK_EQ(ro_call(c, o, 3, record, 0, 0).result, 0);
    CHECK_EQ(ro_call(c, o, 3, record, 0, 0).result, RL_MAKE_RESULT(22, 1029));
    memcpy(mem + src, nro, sizeof nro);
    CHECK_EQ(ro_call(c, o, 0, src, sizeof nro, bss).result, RL_MAKE_RESULT(22, 9));
    CHECK_EQ(ro_call(c, o, 10, record, sizeof nrr, 0).result, 0);
    CHECK_EQ(ro_call(c, o, 0, src, sizeof nro, bss).result, 0);
    CHECK(rl_lookup(c, NRO_FN) == lifted_export);
    tc_close(c, o.handle);
    CHECK(!rl_dispatch_find(NRO_FN));
    say(c, mem, BASE + 0x1000, sizeof g_msg - 1);
}

static uint64_t ro_entry(rl_ctx *restrict c, uint8_t *mem)
{
    exercise_ro(c, mem);
    if (t_svc_rc == RL_PENDING)
        return RL_PENDING;
    c->x[0] = 0;
    return rl_svc(c, mem, SVC_EXIT_PROCESS);
}

static void run_ro(unsigned version, char *out, size_t n, int *status)
{
    fill_image();
    memcpy(nro + 0x10, "NRO0", 4);
    rl_st32(nro, 0x18, sizeof nro);
    for (unsigned i = 0; i < 3; i++) {
        rl_st32(nro, 0x20 + 8 * i, i * 0x1000);
        rl_st32(nro, 0x24 + 8 * i, 0x1000);
    }
    rl_st32(nro, 0x38, 0x1000);
    nro[0x2000] = 0x35;
    memset(nrr, 0, sizeof nrr);
    memcpy(nrr, "NRR0", 4);
    nrr[5] = nrr[6] = version;
    uint32_t at = version ? 0x4b0 : 0x330;
    rl_st64(nrr, at, g_program.program_id);
    rl_st32(nrr, at + 8, sizeof nrr);
    rl_st32(nrr, at + 16, at + 32);
    rl_st32(nrr, at + 20, 1);
    hash_bytes(nro, sizeof nro, nrr + at + 32);
    uint8_t digest[1][32];
    hash_bytes(nrr, sizeof nrr, digest[0]);
    rl_fn_entry entries[] = { { BASE, 4, 0, ro_entry }, { NRO_FN, 4, 0, lifted_export } };
    rl_unit unit = g_unit;
    unit.fns = entries;
    unit.fn_count = 2;
    const rl_unit *units[] = { &unit };
    rl_switch_module m = g_module;
    m.name = "plugins/sample.nro";
    m.base = NRO_BASE;
    m.image = nro;
    rl_switch_program p = g_program;
    p.units = units;
    p.nros = &m;
    p.nro_count = 1;
    p.nrr_hashes = digest;
    p.nrr_count = 1;
    run_program(&p, out, n, status);
}

TEST(ldrro_dispatch_follows_mapping_lifetime)
{
    char out[8192];
    int status;
    g_mode = 0;
    for (unsigned i = 0; i < 2; i++) {
        run_ro(i, out, sizeof out, &status);
        remove_base();
        if (!strstr(out, "PASS foo"))
            t_note("%s", out);
        CHECK(WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), 0);
        CHECK_EQ(count_lines(out, "PASS foo"), 1);
    }
}

TEST(switch_loader_rejects_a_later_bad_map_without_publishing)
{
    fill_image();
    g_mode = 0;
    CHECK(t_mkdtemp(g_base, sizeof g_base, "relift-loader-XXXXXX"));
    CHECK(snprintf(g_sdmc, sizeof g_sdmc, "%s/sdmc/inner", g_base) < (int)sizeof g_sdmc);
    CHECK_EQ(setenv("RELIFT_SDMC", g_sdmc, 1), 0);
    const rl_fn_info info = {BASE, BASE, 4, 0, g_fns[0].fn, "entry", "entry"};
    const rl_fn_map first_map = {RL_FN_MAP_VERSION, 1, &info, "main", "main", BASE, NULL, NULL};
    rl_fn_map later_map = {0, 0, NULL, "later", "later", BASE, NULL, NULL};
    const rl_fn_map *first_maps[] = {&first_map}, *later_maps[] = {&later_map};
    rl_unit first = g_unit, later = g_unit;
    first.map_count = later.map_count = 1;
    first.maps = first_maps;
    later.maps = later_maps;
    later.fn_count = 0;
    const rl_unit *units[] = {&first, &later};
    const uint8_t id[RL_IMAGE_ID_BYTES] = {7};
    rl_switch_program p = g_program;
    p.units = units;
    p.unit_count = 2;
    p.image_id = id;
    CHECK_EQ(rl_switch_main(&p, 0, NULL), 1);
    CHECK(rl_dispatch_image() == NULL);
    CHECK_EQ(rl_dispatch_set(BASE + 0x3000, g_fns[0].fn), -1);
    CHECK(rl_dispatch_find(BASE) == NULL);
    rl_fn_hit hit;
    CHECK(!rl_fn_find_guest(BASE, &hit));
    CHECK(!rl_mem_base());
    later_map.version = RL_FN_MAP_VERSION;
    p.main_stack_size = UINT32_MAX;
    CHECK_EQ(rl_switch_main(&p, 0, NULL), 1);
    CHECK(!rl_dispatch_image() && !rl_dispatch_find(BASE));
    CHECK_EQ(rl_dispatch_set(BASE + 0x3000, g_fns[0].fn), -1);
    CHECK(!rl_fn_find_guest(BASE, &hit));
    CHECK(!rl_thread_current());
    CHECK(!rl_mem_base());
    p.main_stack_size = g_program.main_stack_size;
    CHECK_EQ(rl_switch_main(&p, 0, NULL), 0);
    CHECK(rl_dispatch_image() != NULL && rl_dispatch_image()[0] == id[0]);
    CHECK(rl_dispatch_find(BASE) == g_fns[0].fn);
    CHECK_EQ(rl_dispatch_set(BASE + 0x3000, g_fns[0].fn), 0);
    CHECK(rl_fn_find_guest(BASE, &hit) && hit.map == &first_map);
    remove_base();
}

TEST(loader_runs_a_module_and_prints_guest_strings)
{
    char out[8192];
    int status = 0;
    struct stat st;
    fill_image();
    g_mode = 0;
    run_program(&g_program, out, sizeof out, &status);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK_EQ(count_lines(out, "PASS foo"), 1);
    CHECK_EQ(count_lines(out, "PASS data"), 1);
    CHECK_EQ(count_lines(out, "PASS regs"), 1);
    CHECK_EQ(stat(g_sdmc, &st), 0);
    CHECK(S_ISDIR(st.st_mode));
    remove_base();
}

TEST(loader_adds_only_enabled_mod_memory_to_the_project_pool)
{
    static const rl_setting_def defs[] = {
        {.key = "mod.one", .type = RL_SETTING_BOOL, .def_int = 1},
        {.key = "mod.two", .type = RL_SETTING_BOOL},
        {.key = "mod.three", .type = RL_SETTING_BOOL, .def_int = 1},
        {.key = "distance", .type = RL_SETTING_FLOAT, .def_float = 2.25, .min_float = 1, .max_float = 8},
    };
    static const rl_mod list[] = {{.key = "mod.one"}, {.key = "mod.two"}, {.key = "mod.three"}};
    static const rl_mods mods = {.abi = RL_MODS_ABI_V2, .mod_size = sizeof(rl_mod), .count = 3, .mods = list};
    static const rl_memory_step steps[] = {{1, 0}, {4, 32}, {8, 512}};
    static const rl_switch_mod_budget extra[] = {{.mib = 64}, {.mib = 512}, {.key = "distance", .steps = steps, .count = 3}};
    char out[8192];
    int status = 0;
    rl_switch_program p = g_program;
    p.mods = &mods;
    p.application_memory_mib = 4096;
    p.mod_memory_mib = extra;
    fill_image();
    g_mode = 6;
    CHECK_EQ(rl_settings_declare(defs, 4), 4);
    run_program(&p, out, sizeof out, &status);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK_EQ(count_lines(out, "PASS foo"), 1);
    remove_base();
}

TEST(loader_checks_the_mod_table_abi_before_budgeting_memory)
{
    static const rl_mod list[] = {{.key = "mod.one"}};
    static const rl_mods stale = {.count = 1, .mods = list};
    static const rl_switch_mod_budget extra[] = {{.mib = 64}};
    rl_switch_program p = g_program;
    p.mods = &stale;
    p.mod_memory_mib = extra;
    char out[8192];
    int status = 0;
    fill_image();
    g_mode = 0;
    run_program(&p, out, sizeof out, &status);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 1);
    CHECK(strstr(out, "bundled mod ABI mismatch") != NULL);
    CHECK(strstr(out, "application memory:") == NULL);
    remove_base();
}

static void check_report(const char *expected)
{
    char out[8192];
    DIR *dir = opendir(g_base);
    CHECK(dir != NULL);
    unsigned reports = 0;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (strncmp(entry->d_name, "relift-stop-", 12) != 0)
            continue;
        int fd = openat(dirfd(dir), entry->d_name, O_RDONLY);
        CHECK(fd >= 0);
        ssize_t len = read(fd, out, sizeof out - 1);
        close(fd);
        CHECK(len > 0);
        out[len] = 0;
        CHECK(strstr(out, expected) != NULL);
        reports++;
    }
    closedir(dir);
    remove_base();
    CHECK_EQ(reports, 1);
}

TEST(loader_returns_the_guest_fatal_status)
{
    char out[8192];
    int status = 0;
    fill_image();
    g_mode = 1;
    run_program(&g_program, out, sizeof out, &status);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), RL_EXIT_SOFTWARE);
    check_report("\nkind: guest\nsummary: svcBreak reason 0x0 (0x0, 0x0), lr 0x");
}

TEST(ldrro_stops_on_unbuilt_images)
{
    char out[8192];
    int status = 0;
    g_mode = 1;
    run_ro(0, out, sizeof out, &status);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), RL_EXIT_SOFTWARE);
    check_report("\nkind: ldr:ro\nsummary: LoadModule: unbuilt NRO plugins/sample.nro (12288 bytes, SHA-256 ");
    g_mode = 7;
    run_ro(1, out, sizeof out, &status);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), RL_EXIT_SOFTWARE);
    check_report("\nkind: ldr:ro\nsummary: RegisterModuleInfo: unbuilt NRR (4096 bytes, SHA-256 ");
}

TEST(loader_refuses_bad_programs)
{
    char out[8192];
    int status = 0;
    rl_switch_module m = g_module;
    rl_switch_program p = g_program;
    fill_image();
    g_mode = 0;

    p.entry = BASE + 0x1000;
    run_program(&p, out, sizeof out, &status);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 1);
    CHECK(strstr(out, "outside the text") != NULL);

    p = g_program;
    m.ro_off = 0x800;
    p.modules = &m;
    run_program(&p, out, sizeof out, &status);
    CHECK_EQ(WEXITSTATUS(status), 1);
    CHECK(strstr(out, "aligned") != NULL);

    m = g_module;
    m.image_size = 0x2800;
    run_program(&p, out, sizeof out, &status);
    CHECK_EQ(WEXITSTATUS(status), 1);
    CHECK(strstr(out, "outside its image") != NULL);

    m = g_module;
    m.base = 0x90000000ull;
    p.entry = 0x90000000ull;
    p.address_space_type = 1;
    run_program(&p, out, sizeof out, &status);
    CHECK_EQ(WEXITSTATUS(status), 1);
    CHECK(strstr(out, "code region") != NULL);

    p = g_program;
    p.module_count = 0;
    run_program(&p, out, sizeof out, &status);
    CHECK_EQ(WEXITSTATUS(status), 1);
    remove_base();
}

/** @brief A second module whose image is the linked one with the import defined. */
static uint8_t g_image2[0x3000] __attribute__((aligned(16)));

TEST(loader_leaves_imports_another_module_defines)
{
    char out[8192];
    int status = 0;
    static bool added;
    if (!added) {
        CHECK_EQ(rl_switch_add_hook(&g_hook), 0);
        added = true;
    }
    fill_linked_image();
    memcpy(g_image2, g_image, sizeof g_image2);
    {
        uint16_t shndx = 1;
        uint64_t value = 0x300;
        memcpy(g_image2 + 0x1100 + 24 + 6, &shndx, 2);
        memcpy(g_image2 + 0x1100 + 24 + 8, &value, 8);
    }
    rl_switch_module mods[2] = { g_module, g_module };
    mods[1].name = "lib";
    mods[1].base = BASE + 0x10000;
    mods[1].image = g_image2;
    rl_switch_program p = g_program;
    p.modules = mods;
    p.module_count = 2;
    g_mode = 3;
    run_program(&p, out, sizeof out, &status);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK_EQ(count_lines(out, "PASS link"), 1);
    CHECK(strstr(out, "module main: hooks replaced functions: 1, resolved imports: 0") != NULL);
    g_mode = 0;
    remove_base();
}

TEST(loader_leaves_plt_slots_to_rtld)
{
    char out[8192];
    int status = 0;
    static bool added;
    if (!added) {
        CHECK_EQ(rl_switch_add_hook(&g_hook), 0);
        added = true;
    }
    fill_linked_image();
    put_rela(0, 0x2800, 1, 1026, 0);
    memcpy(g_image2, g_image, sizeof g_image2);
    rl_switch_module mods[2] = { g_module, g_module };
    mods[1].name = "rtld";
    mods[1].base = BASE + 0x10000;
    mods[1].image = g_image2;
    rl_switch_program p = g_program;
    p.modules = mods;
    p.module_count = 2;
    g_mode = 4;
    run_program(&p, out, sizeof out, &status);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK_EQ(count_lines(out, "PASS link"), 1);
    CHECK(strstr(out, "resolved imports: 1") != NULL);
    g_mode = 0;
    remove_base();
}

TEST(loader_target_guard_preserves_hooks_without_disabling_other_exports)
{
    char out[8192];
    int status = 0;
    CHECK_EQ(rl_switch_add_hook(&g_hook), 0);
    fill_linked_image();
    g_mode = 5;
    run_program(&g_program, out, sizeof out, &status);
    g_mode = 0;
    remove_base();
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK_EQ(count_lines(out, "PASS link"), 1);
}

TEST(loader_links_hook_symbols)
{
    char out[8192];
    int status = 0;
    static bool added;
    if (!added) {
        CHECK_EQ(rl_switch_add_hook(&g_hook), 0);
        CHECK_EQ(rl_switch_register_auto_hook(&g_switch_hook), 0);
        CHECK_EQ(rl_switch_register_auto_hook(&g_switch2_hook), 0);
        added = true;
    }
    fill_linked_image();
    g_mode = 2;
    run_program(&g_program, out, sizeof out, &status);
    CHECK(WIFEXITED(status));
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK_EQ(count_lines(out, "PASS link"), 1);
    CHECK_EQ(count_lines(out, "PASS repl"), 1);
    CHECK_EQ(count_lines(out, "PASS hook"), 1);
    CHECK_EQ(count_lines(out, "PASS defs"), 1);
    CHECK(strstr(out, "replaced functions: 1, resolved imports: 2") != NULL);
    CHECK(strstr(out, "hook loader-switch turned on") != NULL);
    CHECK(strstr(out, "hook loader-switch2 turned on") == NULL);
    remove_base();
    fill_image();
    g_mode = 0;
    run_program(&g_program, out, sizeof out, &status);
    CHECK_EQ(WEXITSTATUS(status), 0);
    CHECK_EQ(count_lines(out, "PASS foo"), 1);
    remove_base();
}
