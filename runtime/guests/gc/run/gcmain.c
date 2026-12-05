/**
 * @file gcmain.c
 * @brief The GameCube program's host side: the guest space with MEM1 at
 * its cached window, the boot of the DOL, the units, and one guest thread
 * from the DOL's entry to its halt. No interrupts, video or audio yet.
 */
#include "gcmain.h"
#include "ppc.h"

#include <stdio.h>
#include <string.h>

static void to_file(void *user, uint8_t b) { fputc(b, (FILE *)user); }

int rl_gc_main(const rl_gc_program *p, int argc, char **argv)
{
    const char *uart = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--uart") && i + 1 < argc)
            uart = argv[++i];
        else {
            fprintf(stderr, "relift-gc: unknown option %s\n", argv[i]);
            return 2;
        }
    }
    static const rl_guest_desc guest = {.name = "gc", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_GC_CPU_HZ};
    if (rl_core_init(&guest, rl_ppc_cpu()) != 0)
        return 1;
    static rl_vm vm;
    if (rl_vm_init_size(&vm, 1ull << 32, 0) != 0) {
        fprintf(stderr, "relift-gc: cannot reserve the guest address space\n");
        return 1;
    }
    rl_set_mem_base(vm.base);
    if (rl_vm_set(&vm, RL_GC_MEM1_CACHED, RL_GC_MEM1_SIZE, RL_VM_RW, 0, RL_VM_FRESH) != 0) {
        fprintf(stderr, "relift-gc: cannot map MEM1\n");
        return 1;
    }
    rl_gc *m = rl_gc_create_on(vm.base + RL_GC_MEM1_CACHED);
    if (!m) {
        fprintf(stderr, "relift-gc: cannot create the machine\n");
        return 1;
    }
    uint32_t entry = 0;
    rl_gc_boot_err e = rl_gc_boot_dol(m, p->dol, p->dol_len, &entry);
    if (e != RL_GC_BOOT_OK) {
        fprintf(stderr, "relift-gc: the DOL does not boot (error %d)\n", (int)e);
        return 1;
    }
    if (rl_units_register(p->units, p->unit_count) != 0) {
        fprintf(stderr, "relift-gc: the lifted units do not match this runtime\n");
        return 1;
    }
    FILE *out = stdout;
    if (uart && !(out = fopen(uart, "wb"))) {
        fprintf(stderr, "relift-gc: cannot write %s\n", uart);
        return 1;
    }
    rl_gc_set_uart(m, to_file, out);
    rl_gc_run_attach(m);
    if (rl_gc_code_init(p->units, p->unit_count, p->traced, p->traced_count) != 0)
        return 1;
    struct rl_thread *t = rl_thread_alloc();
    if (!t)
        return 1;
    rl_thread_bind(t);
    rl_ctx *c = t->ctx;
    rl_gc_boot_cpu(c);
    int r = rl_call_guest(c, vm.base, entry);
    int status = r == RL_PENDING && c->pend.kind == RL_PEND_EXIT_PROCESS ? (int)c->pend.code : 1;
    fflush(out);
    if (out != stdout)
        fclose(out);
    rl_gc_destroy(m);
    return status;
}