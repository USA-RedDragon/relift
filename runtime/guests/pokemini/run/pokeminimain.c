/** @file pokeminimain.c @brief Runs a lifted Pokémon Mini cartridge from its
 * reset slot. */
#include "pokeminimain.h"

#include <relift/post.h>
#include <relift/settings.h>
#include <relift/window.h>

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "number.h"
#include "pokemini.h"
#include "s1c88.h"

#define RESET_SLOT (POKEMINI_CART_BASE + 2u)
#define BIOS_VECTOR_BASE 0x3000000u
#define PIXELS (PM_LCD_WIDTH * PM_LCD_HEIGHT)

static const rl_guest_desc guest = {.name = "pokemini", .page_size = 0x1000, .address_bits = 24, .tick_hz = 4000000};

typedef struct pm_host {
    const rl_pokemini_program *program;
    pokemini machine;
    uint8_t *mem;
    rl_sched *sched;
    rl_sched_cpu *cpu;
    struct rl_thread *thread;
    rl_event event;
    rl_s1c88_bus bus;
    rl_s1c88_bus_device busdev;
    rl_window *window;
    uint64_t frames, stop_frames, hash;
    bool stop, close;
} pm_host;

static void frame(void *opaque, const uint8_t *pixels, uint64_t now)
{
    (void)now;
    pm_host *h = opaque;
    if (h->stop)
        return;
    h->frames++;
    if (h->window) {
        uint8_t rgb[3u * PIXELS];
        for (size_t i = 0; i < PIXELS; i++)
            rgb[3u * i] = rgb[3u * i + 1u] = rgb[3u * i + 2u] = pixels[i];
        (void)rl_window_present_rgb(h->window, rgb, PM_LCD_WIDTH, PM_LCD_HEIGHT);
    }
    if (h->stop_frames && h->frames == h->stop_frames) {
        h->hash = UINT64_C(14695981039346656037);
        for (size_t i = 0; i < PIXELS; i++)
            h->hash = (h->hash ^ pixels[i]) * UINT64_C(1099511628211);
        h->stop = true;
    }
    if (__atomic_load_n(&h->close, __ATOMIC_ACQUIRE))
        h->stop = true;
    if (h->stop)
        rl_sched_break(h->cpu);
}

static void rearm(pm_host *h)
{
    if (h->stop)
        rl_sched_cancel(h->sched, &h->event);
    else
        rl_sched_post(h->sched, &h->event, pokemini_next_event(&h->machine));
}

static void fire(rl_sched *sched, rl_event *event, uint64_t now)
{
    (void)sched;
    pm_host *h = event->opaque;
    pokemini_catch_up(&h->machine, now);
    rl_s1c88_update(h->thread->ctx);
    rearm(h);
}

static uint8_t read_io(void *opaque, uint32_t addr, uint64_t now)
{
    pm_host *h = opaque;
    return pokemini_io_read(&h->machine, (uint8_t)addr, now);
}

static void write_io(void *opaque, uint32_t addr, uint8_t value, uint64_t now)
{
    pm_host *h = opaque;
    pokemini_io_write(&h->machine, (uint8_t)addr, value, now);
    rl_s1c88_update(h->thread->ctx);
    rearm(h);
}

static uint64_t irq(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    pm_host *h = rl_common(c)->thread->guest;
    uint64_t now = rl_sched_now(h->cpu);
    uint64_t end = pokemini_stall_end(&h->machine, now);
    while (!h->stop && end > now) {
        rl_sched_stall(h->cpu, end - now);
        (void)rl_sched_run(h->cpu);
        now = rl_sched_now(h->cpu);
        end = pokemini_stall_end(&h->machine, now);
    }
    if (h->stop) {
        (void)rl_pend_exit_process(c, 0);
        return RL_IRQ_REDIRECT;
    }
    uint8_t source;
    if (rl_s1c88_request(c, &source)) {
        (void)rl_guest_fatal(c, "pokemini", "interrupt source 0x%02x: interrupt dispatch is not implemented",
                             (unsigned)source);
        return RL_IRQ_REDIRECT;
    }
    return rl_s1c88_irq_hook()(c, mem, next);
}

static uint64_t miss(rl_ctx *c, uint8_t *mem)
{
    uint32_t target = c->target;
    if (target >= BIOS_VECTOR_BASE && target - BIOS_VECTOR_BASE < POKEMINI_BIOS_SIZE / 2u)
        return (uint64_t)rl_guest_fatal(c, "pokemini", "BIOS service vector 0x%02" PRIx32 " is not implemented",
                                        target - BIOS_VECTOR_BASE);
    if (target < POKEMINI_BIOS_SIZE)
        return (uint64_t)rl_guest_fatal(c, "pokemini", "BIOS service at 0x%04" PRIx32 " is not implemented", target);
    return (uint64_t)rl_core_miss(c, mem, target, 0);
}

static void window_event(void *opaque, rl_window *w, int event)
{
    (void)w;
    pm_host *h = opaque;
    if (event == RL_WINDOW_CLOSE)
        __atomic_store_n(&h->close, true, __ATOMIC_RELEASE);
}

static int start(pm_host *h)
{
    const rl_pokemini_program *p = h->program;
    if (rl_core_init(&guest, rl_s1c88_cpu()) != 0)
        return -1;
    rl_units_reset();
    if (rl_units_register(p->units, p->unit_count) != 0)
        return -1;
    h->mem = malloc(RL_S1C88_WINDOW);
    if (!h->mem || pokemini_init(&h->machine, h->mem, p->rom, p->rom_len) != 0)
        return -1;
    memset(h->mem + POKEMINI_MEM_SIZE, 0xff, RL_S1C88_WINDOW - POKEMINI_MEM_SIZE);
    h->sched = rl_sched_create(NULL);
    h->thread = rl_thread_alloc();
    if (!h->sched || !h->thread)
        return -1;
    h->thread->guest = h;
    h->cpu = rl_sched_add_cpu(h->sched, 1);
    if (!h->cpu || rl_s1c88_attach(h->cpu, h->thread, pokemini_ints(&h->machine)) != 0)
        return -1;
    rl_sched_set_irq(h->cpu, irq);
    h->thread->ctx->sp = POKEMINI_IO_BASE;
    h->bus = (rl_s1c88_bus){.read = read_io, .write = write_io, .opaque = h};
    if (rl_s1c88_bus_map(h->sched, &h->busdev, &h->bus, POKEMINI_IO_BASE, POKEMINI_IO_SIZE) != 0)
        return -1;
    h->machine.prc.frame = frame;
    h->machine.prc.frame_opaque = h;
    h->event = (rl_event){.fire = fire, .opaque = h};
    rearm(h);
    return 0;
}

static int run(void *opaque)
{
    pm_host *h = opaque;
    const rl_window_backend *backend = rl_window_backend_current();
    int code = 1;
    if (start(h) == 0) {
        if (backend && backend->present_rgb)
            h->window = rl_window_open_rgb(backend, h->program->title, PM_LCD_WIDTH * 4u, PM_LCD_HEIGHT * 4u);
        rl_thread_bind(h->thread);
        rl_set_mem_base(h->mem);
        rl_ctx *c = h->thread->ctx;
        rl_dispatch_view(c);
        (void)rl_sched_run(h->cpu);
        rl_s1c88_set_miss(miss);
        int status = rl_s1c88_run(c, h->mem, RESET_SLOT);
        rl_s1c88_set_miss(NULL);
        const rl_pending *pending = &rl_common(c)->pend;
        code = pending->kind == RL_PEND_EXIT_PROCESS ? (int)pending->code : (status == RL_OK ? 0 : 1);
        if (h->stop_frames && h->frames == h->stop_frames)
            printf("frames %" PRIu64 " hash %016" PRIx64 "\n", h->frames, h->hash);
        rl_thread_bind(NULL);
        rl_set_mem_base(NULL);
    } else {
        fputs("relift-pokemini: the machine did not start\n", stderr);
    }
    if (h->window)
        backend->close(h->window);
    if (h->sched)
        rl_sched_destroy(h->sched);
    rl_thread_free(h->thread);
    free(h->mem);
    return code;
}

int rl_pokemini_main(const rl_pokemini_program *p, int argc, char **argv)
{
    pm_host h = {.program = p};
    rl_settings_args(argc, argv);
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless")) {
            rl_settings_set("video", "headless");
        } else if (!strcmp(a, "--frames")) {
            char error[128];
            const char *value = i + 1 < argc ? argv[++i] : "";
            if (!rl_number_u64(a, value, 10, 1, UINT64_MAX, &h.stop_frames, error, sizeof error)) {
                fprintf(stderr, "%s\n", error);
                return 2;
            }
        } else if (!strncmp(a, "--relift-", 9)) {
            i += strchr(a, '=') ? 0 : 1;
        } else {
            fprintf(stderr, "relift-pokemini: unknown option %s\n", a);
            return 2;
        }
    }
    if (p->ram_count) {
        fputs("relift-pokemini: execution from RAM is not supported by the native "
              "runner\n",
              stderr);
        return 1;
    }
    rl_window_set_events(window_event, &h);
    rl_post_set_pixel_art(true);
    int status = rl_window_main(run, &h);
    rl_post_set_pixel_art(false);
    rl_window_set_events(NULL, NULL);
    return status;
}
