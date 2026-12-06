/**
 * @file gcmain.c
 * @brief The GameCube program's host side: the guest space with MEM1 at
 * its cached window, the boot of the DOL, the units, and one guest thread
 * from the DOL's entry to its halt. No interrupts, video or audio yet.
 */
#include "gcmain.h"

#include <stdlib.h>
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
    /* One CPU on the scheduler, a tick per cycle; lifted code charges a
     * cycle per instruction and syncs after each block. The slice bounds
     * how late an interrupt pending while MSR[EE] was clear is taken once
     * an mtmsr sets it (10 us; rl_set_irq_mask is not lowered yet). */
    rl_sched_config cfg = {.slice = RL_GC_CPU_HZ / 100000u};
    rl_sched *s = rl_sched_create(&cfg);
    rl_sched_cpu *k = s ? rl_sched_add_cpu(s, 1) : NULL;
    if (!k || rl_sched_attach(k, t) != 0) {
        fprintf(stderr, "relift-gc: cannot set up the scheduler\n");
        return 1;
    }
    rl_gc_run_clock(k);
    rl_sched_run(k);
    int r = rl_call_guest(c, vm.base, entry);
    if (getenv("RELIFT_GC_STATS")) {
        const rl_gc_run_stats *g = rl_gc_run_get_stats();
        const rl_ppc_stats *a = rl_ppc_get_stats();
        uint64_t cyc = rl_sched_cycles(k);
        /* Per guest second at the CPU clock, for the thread-switch costs
         * (docs/abi.md, "The Gekko"): a switch drops the host frames above
         * the run loop, and each later return into one of them goes
         * through dispatch (returns elsewhere). */
        double secs = (double)cyc / RL_GC_CPU_HZ;
        fprintf(stderr,
                "relift-gc: cycles %llu (%.3f guest s), interrupts %llu, switches at interrupts %llu, "
                "returns elsewhere %llu (%.0f/s), misses %llu\n",
                (unsigned long long)cyc, secs, (unsigned long long)g->irqs, (unsigned long long)g->switches,
                (unsigned long long)a->elsewhere, secs > 0 ? (double)a->elsewhere / secs : 0.0,
                (unsigned long long)a->misses);
    }
    rl_gc_run_clock(NULL);
    rl_sched_destroy(s);
    int status = r == RL_PENDING && c->pend.kind == RL_PEND_EXIT_PROCESS ? (int)c->pend.code : 1;
    fflush(out);
    if (out != stdout)
        fclose(out);
    rl_gc_destroy(m);
    return status;
}