/** @file genesismain.c
 * @brief Native window, audio and headless capture for the dual-CPU runner.
 */
#include "genesismain.h"
#include <relift/appinfo.h>
#include <relift/audio.h>
#include <relift/filesave.h>
#include <relift/mouse.h>
#include <relift/pacing.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/window.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct host {
    md_machine m;
    md_accessories accessories;
    md_machine_config *cfg;
    const char *title, *picture, *ram, *sound;
    FILE *pcm;
    rl_audio_out *out;
    rl_window *win;
    rl_pacing_frame_clock clock;
    uint64_t limit, frames, samples;
    int peak;
    bool headless, muted, quit, failed;
    char save[RL_FILE_SAVE_PATH_CAP], print_dir[RL_FILE_SAVE_PATH_CAP];
    uint8_t rgb[MD_DUMP_W * MD_DUMP_H * 3];
} host;

static void on_window(void *user, rl_window *w, int event)
{
    (void)w;
    host *h = user;
    if (event == RL_WINDOW_CLOSE)
        __atomic_store_n(&h->quit, true, __ATOMIC_RELEASE);
}

static bool frame(void *user, md_machine *m, const int16_t *pcm, size_t n)
{
    host *h = user;
    h->frames++;
    h->samples += n;
    for (size_t i = 0; i < n * 2; i++) {
        int level = abs((int)pcm[i]);
        if (level > h->peak)
            h->peak = level;
    }
    if (h->pcm && fwrite(pcm, 2 * sizeof *pcm, n, h->pcm) != n)
        h->failed = true;
    if (h->out)
        rl_audio_write(h->out, pcm, (uint32_t)n);
    if (h->win) {
        md_picture(&m->vdp, h->rgb);
        rl_window_present_rgb(h->win, h->rgb, MD_VDP_W, m->vdp.height);
        uint64_t delay = rl_pacing_frame_wait_ratio_ns(&h->clock, rl_clock_ns(),
            1000000000ull * MD_VDP_LINE_MCLK * (h->cfg->pal ? 313u : 262u),
            h->cfg->pal ? MD_MCLK_PAL : MD_MCLK_NTSC);
        if (delay)
            rl_sleep_ns(delay);
    }
    if (h->frames % 60 == 0 && md_cart_save_flush(&m->bus))
        h->failed = true;
    if (h->failed || __atomic_load_n(&h->quit, __ATOMIC_ACQUIRE))
        return true;
    if (h->limit && h->frames >= h->limit) {
        const md_machine_expansion *x = h->cfg->expansion;
        if (x && x->frame_limit)
            x->frame_limit(x->opaque);
        return true;
    }
    md_poll_pads(m, &h->accessories, h->frames);
    return false;
}

static bool dump(const char *path, const void *bytes, size_t size, uint32_t width, uint32_t height)
{
    if (!path)
        return true;
    FILE *f = fopen(path, "wb");
    if (!f)
        return false;
    bool ok = !height || fprintf(f, "P6\n%u %u\n255\n", width, height) > 0;
    ok = ok && fwrite(bytes, 1, size, f) == size;
    return fclose(f) == 0 && ok;
}

static bool uses_mouse(const md_io *io)
{
    for (unsigned port = 0; port < 3; port++) {
        const md_io_port *p = &io->port[port];
        if (p->device == MD_IO_MOUSE || p->device == MD_IO_MOUSE2)
            return true;
        if (p->device == MD_IO_SEGA_TAP)
            for (unsigned slot = 0; slot < 4; slot++)
                if (p->tap[slot].device == MD_IO_MOUSE || p->tap[slot].device == MD_IO_MOUSE2)
                    return true;
    }
    return false;
}

static int run(void *arg)
{
    host *h = arg;
    const rl_window_backend *b = rl_window_backend_current();
    if (md_start(&h->m, h->cfg)) {
        fprintf(stderr, "relift-genesis: machine or save initialization failed\n");
        return 1;
    }
    md_accessories_attach(&h->accessories, &h->m.io);
    h->accessories.printer.output_dir = h->print_dir;
    bool mouse = !h->headless && uses_mouse(&h->m.io);
    if (mouse)
        rl_mouse_hid_request(true);
    if (b && b->present_rgb && !h->headless)
        h->win = rl_window_open_rgb(b, h->title, MD_VDP_W * 3, 224 * 3);
    if (h->win && !h->muted)
        h->out = rl_audio_open(48000, 2);
    if (h->out)
        rl_audio_pause(h->out, false);
    md_poll_pads(&h->m, &h->accessories, 0);
    int rc = md_machine_run(&h->m);
    if (mouse)
        rl_mouse_hid_request(false);
    if (h->out)
        rl_audio_close(h->out);
    if (h->win)
        b->close(h->win);
    uint32_t width = 0, height = 0;
    if (h->picture && h->frames)
        md_dump_picture(&h->m.vdp, h->rgb, &width, &height);
    if (!dump(h->picture, h->rgb, width * height * 3, width, height) ||
        !dump(h->ram, h->m.bus.ram, sizeof h->m.bus.ram, 0, 0))
        h->failed = true;
    if (h->limit && h->frames == h->limit)
        printf("frames %llu %s\naudio frames %llu peak %d\n", (unsigned long long)h->frames,
               h->cfg->pal ? "PAL" : "NTSC", (unsigned long long)h->samples, h->peak);
    if (!md_accessories_flush(&h->accessories, h->print_dir))
        rc = 1;
    md_accessories_free(&h->accessories, &h->m.io);
    md_machine_free(&h->m);
    if (h->failed) {
        fprintf(stderr, "relift-genesis: save or capture failed\n");
        return 1;
    }
    return rc;
}

int md_main(md_machine_config *cfg, const char *title, const char *id, bool battery, int argc, char **argv)
{
    static host h;
    memset(&h, 0, sizeof h);
    h.cfg = cfg;
    h.title = title;
    cfg->frame = frame;
    cfg->user = &h;
    if (!md_declare_pads() || !md_console_declare())
        return 1;
    rl_report_info("guest", "genesis");
    rl_settings_set_game(id);
    rl_settings_args(argc, argv);
    if (rl_settings_game_file(h.print_dir, sizeof h.print_dir)) {
        char *sep = strrchr(h.print_dir, '/');
#if defined(_WIN32)
        char *win = strrchr(h.print_dir, '\\');
        if (win && (!sep || win > sep))
            sep = win;
#endif
        if (sep)
            *sep = 0;
        else
            h.print_dir[0] = 0;
    }
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--headless"))
            h.headless = true;
        else if (!strcmp(a, "--no-save"))
            battery = false;
        else if (!strcmp(a, "--no-audio"))
            h.muted = true;
        else if (!strcmp(a, "--frames") && i + 1 < argc) {
            char *end;
            const char *count = argv[++i];
            errno = 0;
            h.limit = strtoull(count, &end, 10);
            if (errno || *count < '0' || *count > '9' || *end || !h.limit)
                return 2;
        } else if (!strcmp(a, "--dump-frame") && i + 1 < argc)
            h.picture = argv[++i];
        else if (!strcmp(a, "--dump-ram") && i + 1 < argc)
            h.ram = argv[++i];
        else if (!strcmp(a, "--dump-audio") && i + 1 < argc)
            h.sound = argv[++i];
        else if (!strcmp(a, "--save") && i + 1 < argc) {
            if (!rl_file_save_cli_path(h.save, sizeof h.save, argv[++i]) || !h.save[0])
                return 2;
        } else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-genesis: unknown or incomplete option %s\n", a);
            return 2;
        }
    }
    if (battery) {
        if (!h.save[0] && !rl_file_save_path(h.save, sizeof h.save, id, ".sav"))
            return 1;
        cfg->save_path = h.save;
    }
    if (h.sound && !(h.pcm = fopen(h.sound, "wb")))
        return 1;
    if (h.headless)
        rl_settings_set("video", "headless");
    rl_window_set_events(on_window, &h);
    rl_post_set_pixel_art(true);
    int rc = rl_window_main(run, &h);
    rl_post_set_pixel_art(false);
    rl_window_set_events(NULL, NULL);
    if (h.pcm && fclose(h.pcm))
        return 1;
    return rc;
}
