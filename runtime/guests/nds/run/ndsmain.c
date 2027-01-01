/**
 * @file ndsmain.c
 * @brief The program of a lifted Nintendo DS cartridge: the machine, both
 * CPUs, the windows (both screens laid out by the video.nds_layout and video.nds_displays settings, the sound
 * controller's output, the keys and the touch screen from the native ports
 * once per frame) or the headless run, its report, frame hashes and PNG dumps
 * of both screens (the top one above the bottom one, 256 x 384).
 */
#include <relift/finish.h>
#include "nds.h"
#include "png.h"
#include "cpu.h"
#include "play.h"

#include "frame_pacing.h"
#include "number.h"

#include <relift/audio.h>
#include <relift/frame.h>
#include <relift/net.h>
#include <relift/nds/modal.h>
#include <relift/pacing.h>
#include <relift/post.h>
#include <relift/settings.h>
#include <relift/touchpad.h>
#include <relift/window.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/** @brief Width and height of a dumped frame: both screens stacked. */
#define W RL_NDS_SCREEN_W
#define H_PX (2u * RL_NDS_SCREEN_H)
#define AUDIO_CHUNK 1024u

typedef struct host {
    rl_nds_run run;
    const char *wifi_local;
    rl_net_sock *wifi_socket;
    rl_event wifi_event;
    uint32_t wifi_bind_ip, wifi_peer_ip;
    uint16_t wifi_bind_port, wifi_peer_port;
    rl_event save_ev;
    rl_event max_ev;
    char save[RL_FILE_SAVE_PATH_CAP];
    bool stats;
    bool no_save;
    uint32_t *peek;
    size_t peeks, peek_capacity;
    /** @brief --png: the last frame at the end of the run. */
    const char *png;
    /** @brief --png-dir with --png-every or --png-frames: frames written as DIR/frameNNNNNN.png. */
    const char *png_dir;
    uint32_t png_every;
    uint32_t *png_frames;
    size_t png_frame_count, png_frame_capacity;
    /** @brief --frames: stop after this many frames (0: never). */
    uint32_t stop_frames;
    /** @brief --until-debug: the run ends when the debug port prints a line that starts with it. */
    const char *stop_debug;
    /** @brief Frames the frame hook saw. */
    uint32_t frames;
    /** @brief --frame-log: one line per frame on stdout (number, ARM9 tick, frame hash, the --peek words). */
    bool frame_log;
    /** @brief --png-shown: the PNG dumps hold what the window shows (after the LCD's response) instead of the frame as drawn. */
    bool png_shown;
    /** @brief The window, the host's audio and the pace without audio. */
    rl_window *win;
    uint8_t rgb[RL_NDS_RGB_BYTES];
    rl_nds_lcd lcd;
    /** @brief The player's swap of the screens and the controls of their arrangement held at the last poll. */
    rl_nds_arrangement arrange;
    /** @brief The pen as the last poll saw it, for the frame that follows. */
    rl_audio_out *out;
    rl_audio_input *mic;
    uint32_t mic_rate, mic_pos, mic_count;
    int16_t mic_pcm[128];
    rl_pacing_frame_clock frame_clock;
    /** @brief The controls the input comes from. */
    rl_nds_controls controls;
    /** @brief The window was closed. */
    bool quit;
    bool save_requested;
    bool headless;
} host;

static host H;

#if defined(__linux__) && !defined(__ANDROID__)
enum { WIFI_WIRE_HEADER = 8, WIFI_RX_BUDGET = 8, WIFI_POLL_TICKS = 32768 };
static const uint8_t wifi_magic[] = {'R', 'L', 'N', 'D', 1, 0};

static bool wifi_number(const char **text, unsigned max, unsigned *value)
{
    const char *p = *text;
    unsigned n = 0;
    if (*p < '0' || *p > '9')
        return false;
    do {
        n = n * 10 + (unsigned)(*p++ - '0');
        if (n > max)
            return false;
    } while (*p >= '0' && *p <= '9');
    *text = p;
    *value = n;
    return true;
}

static bool wifi_endpoint(const char **text, uint32_t *ip, uint16_t *port)
{
    const char *p = *text;
    uint32_t addr = 0;
    unsigned n;
    for (unsigned i = 0; i < 4; ++i) {
        if (!wifi_number(&p, 255, &n) || *p != (i == 3 ? ':' : '.'))
            return false;
        ++p;
        addr = (addr << 8) | n;
    }
    if (!wifi_number(&p, 65535, &n) || !n)
        return false;
    *text = p;
    *ip = addr;
    *port = (uint16_t)n;
    return true;
}

static bool wifi_parse(host *h, const char *p)
{
    const char *q = p;
    if (wifi_endpoint(&q, &h->wifi_bind_ip, &h->wifi_bind_port) && *q == ',' &&
        (++q, wifi_endpoint(&q, &h->wifi_peer_ip, &h->wifi_peer_port)) && !*q) {
        if ((h->wifi_bind_ip && h->wifi_bind_ip >> 24 >= 224) || !h->wifi_peer_ip || h->wifi_peer_ip >> 24 >= 224)
            return false;
    } else {
        unsigned listen, peer;
        if (!wifi_number(&p, 65535, &listen) || !listen || *p != ':')
            return false;
        ++p;
        if (!wifi_number(&p, 65535, &peer) || !peer || *p)
            return false;
        h->wifi_bind_ip = h->wifi_peer_ip = 0x7F000001u;
        h->wifi_bind_port = (uint16_t)listen;
        h->wifi_peer_port = (uint16_t)peer;
    }
    return h->wifi_bind_port != h->wifi_peer_port ||
           (h->wifi_bind_ip && h->wifi_bind_ip != h->wifi_peer_ip);
}

static void wifi_close(host *h)
{
    rl_net_close(h->wifi_socket);
    h->wifi_socket = NULL;
}

static bool wifi_open(host *h)
{
    int error = 0;
    h->wifi_socket = rl_net_open_nonblocking(true, &error);
    if (h->wifi_socket && rl_net_bind(h->wifi_socket, h->wifi_bind_ip, h->wifi_bind_port, &error))
        return true;
    wifi_close(h);
    return false;
}

static void wifi_reset(void *user)
{
    host *h = user;
    wifi_close(h);
    (void)wifi_open(h);
}

static void wifi_send(void *user, const uint8_t *frame, size_t size)
{
    host *h = user;
    if (!h->wifi_socket || size < RL_NDS_WIFI_FRAME_MIN || size > RL_NDS_WIFI_FRAME_MAX)
        return;
    uint8_t packet[WIFI_WIRE_HEADER + RL_NDS_WIFI_FRAME_MAX];
    memcpy(packet, wifi_magic, sizeof wifi_magic);
    packet[6] = (uint8_t)(size >> 8);
    packet[7] = (uint8_t)size;
    memcpy(packet + WIFI_WIRE_HEADER, frame, size);
    (void)rl_net_sendto(h->wifi_socket, packet, size + WIFI_WIRE_HEADER, h->wifi_peer_ip, h->wifi_peer_port);
}

static void wifi_poll(rl_sched *sched, rl_event *event, uint64_t now)
{
    host *h = event->opaque;
    for (unsigned i = 0; h->wifi_socket && i < WIFI_RX_BUDGET; ++i) {
        uint8_t packet[WIFI_WIRE_HEADER + RL_NDS_WIFI_FRAME_MAX + 1];
        uint32_t ip;
        uint16_t port;
        long received = rl_net_recvfrom(h->wifi_socket, packet, sizeof packet, &ip, &port);
        if (received < 0)
            break;
        if (ip != h->wifi_peer_ip || port != h->wifi_peer_port ||
            received < WIFI_WIRE_HEADER + RL_NDS_WIFI_FRAME_MIN || received >= (long)sizeof packet ||
            memcmp(packet, wifi_magic, sizeof wifi_magic))
            continue;
        size_t len = (size_t)packet[6] << 8 | packet[7];
        if (len == (size_t)received - WIFI_WIRE_HEADER)
            (void)rl_nds_dsi_wifi_receive(h->run.m, packet + WIFI_WIRE_HEADER, len, now);
    }
    rl_sched_post(sched, event, now + WIFI_POLL_TICKS);
}
#endif

static bool wifi_start(host *h)
{
    if (!h->wifi_local)
        return true;
#if !defined(__linux__) || defined(__ANDROID__)
    fprintf(stderr, "relift-nds: --wifi-local is supported only by the Linux desktop runner.\n");
    return false;
#else
    if (!rl_nds_is_dsi(h->run.m)) {
        fprintf(stderr, "relift-nds: --wifi-local requires DSi mode.\n");
        return false;
    }
    if (!wifi_parse(h, h->wifi_local)) {
        fprintf(stderr, "relift-nds: --wifi-local requires two distinct numeric IPv4 endpoints (LOCAL:PORT,PEER:PORT) or two loopback ports (LISTEN:PEER).\n");
        return false;
    }
    if (!wifi_open(h)) {
        fprintf(stderr, "relift-nds: --wifi-local could not bind the requested UDP endpoint.\n");
        return false;
    }
    rl_nds_dsi_wifi_set_link(h->run.m, wifi_send, wifi_reset, h);
    h->wifi_event = (rl_event){.fire = wifi_poll, .opaque = h};
    rl_sched_post(h->run.s, &h->wifi_event, WIFI_POLL_TICKS);
    return true;
#endif
}

/** @brief Writes a frame as RGB888 (both screens stacked). */
static bool write_rgb_png(const char *path, const uint8_t *rgb)
{
    return rl_png_write_rgb24(path, W, H_PX, rgb, W * 3);
}

/** @brief Writes a frame (rl_nds_frame) as an RGB PNG. */
static bool write_png(const char *path, const uint32_t *pixels)
{
    static uint8_t rgb[W * H_PX * 3];
    rl_nds_frame_rgb(pixels, rgb);
    return write_rgb_png(path, rgb);
}

/** @brief True when frame n is in --png-frames. */
static bool listed(uint32_t n)
{
    for (size_t i = 0; i < H.png_frame_count; i++)
        if (H.png_frames[i] == n)
            return true;
    return false;
}

/** @brief The input for the next frame: the native ports, with the pointer mapped onto the window's picture. */
static rl_nds_input poll_input(void)
{
    rl_input_snapshot s;
    rl_input_sample(&s);
    rl_nds_point point = RL_NDS_POINT_NONE;
    uint8_t tx = 0, ty = 0;
    if (H.win) {
        rl_screens_pen pen = rl_screens_touch(H.win, &s);
        if (pen.down) {
            point = RL_NDS_POINT_BOTTOM;
            tx = (uint8_t)pen.x;
            ty = (uint8_t)pen.y;
        } else if (pen.active) {
            point = RL_NDS_POINT_OFF;
        }
    }
    static bool pen_was;
    if (pen_was != (point == RL_NDS_POINT_BOTTOM))
        rl_log(RL_LOG_DEBUG, "nds", "pen %s", point == RL_NDS_POINT_BOTTOM ? "down" : "up");
    pen_was = point == RL_NDS_POINT_BOTTOM;
    rl_nds_arrange(&H.controls, &s, &H.arrange);
    rl_nds_input in;
    rl_nds_input_from(&H.controls, &s, point, tx, ty, &in);
    return in;
}

/** @brief Hands the sound made so far to the host, then waits while three frames of it are queued. */
static void audio_pace(void)
{
    int16_t pcm[AUDIO_CHUNK * 2];
    uint32_t n;
    while ((n = rl_nds_audio_take(H.run.m, pcm, AUDIO_CHUNK)) > 0)
        rl_audio_write(H.out, pcm, n);
    uint64_t wait_ns;
    while ((wait_ns = rl_pacing_audio_wait(__atomic_load_n(&H.quit, __ATOMIC_ACQUIRE), H.out, RL_NDS_AUDIO_RATE)))
        rl_sleep_ns(wait_ns);
}

/** @brief The frame as the window shows it, in H.rgb: both screens, through the LCD's response when the setting is on. */
static void shown(const uint32_t *pixels, rl_screens_frame frames[RL_SCREENS])
{
    rl_nds_screens_frames(pixels, H.rgb, frames);
    if (rl_setting_bool("video.nds_lcd_response"))
        rl_nds_lcd_response(&H.lcd, H.rgb);
}

/** @brief Shows the frame and keeps the run at the console's pace: by the audio queue, else by the clock. */
static void present(const rl_screens_frame frames[RL_SCREENS], bool with_audio)
{
    rl_screens_config cfg = rl_nds_screens_config(H.arrange.swap);
    rl_screens_present(H.win, &cfg, frames);
    if (with_audio && H.out) {
        audio_pace();
        return;
    }
    uint64_t wait_ns = nds_frame_wait(&H.frame_clock, rl_clock_ns());
    if (wait_ns)
        rl_sleep_ns(wait_ns);
}

void rl_nds_modal_run(rl_nds_modal_callback callback, void *userdata)
{
    static uint32_t pixels[W * H_PX];
    if (!callback || (!H.win && !rl_ports_script_wanted()))
        return;
    memset(pixels, 0, sizeof pixels);
    if (!rl_frame_count())
        rl_ports_script_frame(0);
    bool draining = false;
    unsigned remaining = 3600;
    for (;;) {
        if (__atomic_load_n(&H.quit, __ATOMIC_ACQUIRE))
            rl_process_exit(0);
        if (!H.win && !remaining--) {
            rl_process_exit(rl_stop_code(NULL, "nds", "headless modal timed out waiting for %s; use present-based input holds",
                                         draining ? "release" : "completion"));
        }
        rl_nds_input held = poll_input();
        if (!draining)
            draining = !callback(userdata, pixels, &held);
        if (draining && !held.keys && !held.x && !held.y && !held.touch) {
            rl_nds_set_input(H.run.m, &held);
            break;
        }
        rl_frame_presented();
        if (H.win) {
            rl_screens_frame frames[RL_SCREENS];
            shown(pixels, frames);
            present(frames, false);
        }
        rl_ports_script_frame(H.frames);
    }
}

/** @brief The frame hook: the window, the input for the next frame, PNG dumps and the --frames stop. */
static void on_frame(void *user, const uint32_t *pixels, uint64_t when)
{
    (void)user;
    H.frames++;
    rl_frame_presented();
    rl_ports_script_frame(H.frames);
    rl_screens_frame frames[RL_SCREENS];
    if (H.win || H.png_shown)
        shown(pixels, frames);
    if (H.win)
        present(frames, true);
    rl_nds_input in = poll_input();
    rl_nds_set_input(H.run.m, &in);
    if (__atomic_load_n(&H.quit, __ATOMIC_ACQUIRE))
        rl_process_exit(0);
    if (H.frame_log) {
        printf("F %u tick=%llu h=%016llx", H.frames, (unsigned long long)when, (unsigned long long)rl_nds_frame_hash(pixels));
        for (size_t i = 0; i < H.peeks; i++)
            printf(" %08x", rl_nds_read(H.run.m, RL_NDS_ARM9, H.peek[i], 4));
        putchar('\n');
    }
    if ((H.png_every && H.frames % H.png_every == 0) || listed(H.frames)) {
        char path[4096];
        snprintf(path, sizeof path, "%s/frame%06u.png", H.png_dir ? H.png_dir : ".", H.frames);
        if (!(H.png_shown ? write_rgb_png(path, H.rgb) : write_png(path, pixels)))
            fprintf(stderr, "relift-nds: could not write %s\n", path);
    }
    if (H.stop_frames && H.frames >= H.stop_frames)
        rl_process_exit(0);
}

/** @brief The debug port hook: the --until-debug stop. */
static void on_debug(void *user, const char *line)
{
    (void)user;
    if (!strncmp(line, H.stop_debug, strlen(H.stop_debug))) {
        fflush(stdout);
        rl_process_exit(0);
    }
}

/** @brief The end of a run: --png of the last frame. */
static void finish(void)
{
    const uint32_t *px = H.run.m ? rl_nds_frame(H.run.m) : NULL;
    if (H.png && px && !write_png(H.png, px))
        fprintf(stderr, "relift-nds: could not write %s\n", H.png);
}

static void print_cpu(const rl_nds_arm *k)
{
    const rl_nds_arm_stats *s = &k->stats;
    fprintf(stderr, "relift-nds: %s tick %llu, %s, swis %llu (%llu unknown), irqs %llu, variants %llu, unfound %llu, colds %llu, compares %llu\n",
            k->id == RL_NDS_ARM9 ? "arm9" : "arm7", (unsigned long long)rl_sched_now(k->k),
            k->stopped == 1 ? "halted" : k->stopped == 2 ? "stopped" : "running", (unsigned long long)s->swis,
            (unsigned long long)s->unknown_swis, (unsigned long long)s->irqs, (unsigned long long)s->variants,
            (unsigned long long)s->unfound, (unsigned long long)s->colds, (unsigned long long)s->compares);
    const rl_ctx *c = k->c;
    fprintf(stderr, "relift-nds: %s pc %08x (last sync), cpsr %08x, r0 %08x r1 %08x r2 %08x r3 %08x r4 %08x r5 %08x sp %08x lr %08x\n",
            k->id == RL_NDS_ARM9 ? "arm9" : "arm7", c->pc, rl_arm32_cpsr(c), c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5],
            c->r[13], c->r[14]);
}

/** @brief The end of a run: the frame count and hash and the peeked words on stdout, the counters on stderr. */
static void report(void)
{
    finish();
    const uint32_t *px = rl_nds_frame(H.run.m);
    printf("frames %llu hash %016llx\n", (unsigned long long)rl_nds_frames(H.run.m), (unsigned long long)(px ? rl_nds_frame_hash(px) : 0));
    for (size_t i = 0; i < H.peeks; i++)
        printf("peek 0x%08x = 0x%08x\n", H.peek[i], rl_nds_read(H.run.m, RL_NDS_ARM9, H.peek[i], 4));
    fflush(stdout);
    if (!H.stats)
        return;
    print_cpu(&H.run.cpu[RL_NDS_ARM9]);
    print_cpu(&H.run.cpu[RL_NDS_ARM7]);
    const rl_arm32_stats *a = rl_arm32_get_stats();
    const rl_sched_stats *s = rl_sched_get_stats(H.run.s);
    fprintf(stderr, "relift-nds: returns %llu, redirects %llu, misses %llu, orders %llu (%llu waited), switches %llu\n",
            (unsigned long long)a->returns, (unsigned long long)a->redirects, (unsigned long long)a->misses,
            (unsigned long long)s->orders, (unsigned long long)s->order_waits, (unsigned long long)s->switches);
}

/** @brief Writes the save now when it changed. */
static void save_now(void)
{
    if (H.save[0] && rl_nds_save_dirty(H.run.m) && rl_nds_save_write(H.run.m, H.save) < 0)
        rl_log(RL_LOG_WARN, "nds", "could not write the save %s", H.save);
    if (rl_nds_dsi_storage_flush(H.run.m) != 0)
        rl_log(RL_LOG_WARN, "nds", "DSi storage commit failed; recent SD card or NAND changes are not saved");
}

/** @brief The machine stopped on something relift does not do (such as an AES use other than the eMMC pass-through). */
static void on_stop(void *user, const char *why)
{
    (void)user;
    rl_process_exit(rl_stop_code(NULL, "nds", "%s", why));
}

/**
 * @brief Puts the DSi's SD card and eMMC in place from the dsi.sd and dsi.nand settings (DSi mode only). A NAND image
 * that is not decrypted is refused. Returns false when a path is set but cannot be used.
 */
static bool attach_storage(rl_nds *m)
{
    static const char *const keys[2] = {"dsi.sd", "dsi.nand"};
    for (int slot = 0; slot < 2; slot++) {
        const char *path = rl_setting_str(keys[slot]);
        if (!path || !*path)
            continue;
        if (!rl_nds_is_dsi(m)) {
            rl_log(RL_LOG_WARN, "nds", "%s is set but the cartridge runs in DS mode; it is not used", keys[slot]);
            continue;
        }
        char err[512] = "";
        rl_nds_blockdev *d = rl_nds_blockdev_open(path, slot, err, sizeof err);
        if (!d) {
            fprintf(stderr, "relift-nds: %s: %s\n", keys[slot], err);
            return false;
        }
        rl_nds_dsi_attach_storage(m, slot, d);
    }
    return true;
}

/**
 * @brief The --max-ticks bound as an event, so that it ends a run whose
 * CPUs sit in halts and never reach a sync point's tick check.
 */
static void max_tick(rl_sched *s, rl_event *e, uint64_t when)
{
    (void)s;
    (void)e;
    rl_process_exit(rl_stop_code(NULL, "nds", "the run passed tick %llu (--max-ticks)", (unsigned long long)when));
}

/** @brief The program turned the console off: the run ends with status 0. */
static void power_off(void *user, uint64_t when)
{
    (void)user;
    fprintf(stderr, "relift-nds: the program turned the console off at tick %llu\n", (unsigned long long)when);
    rl_process_exit(0);
}

/** @brief Service background requests at a scheduler safe point; otherwise wait for quiet media. */
static void save_tick(rl_sched *s, rl_event *e, uint64_t when)
{
    if (__atomic_exchange_n(&H.save_requested, false, __ATOMIC_ACQUIRE))
        save_now();
    else if (H.save[0] && rl_nds_save_poll(H.run.m, H.save, RL_NDS_TICK_HZ) < 0)
        rl_log(RL_LOG_WARN, "nds", "could not write the save %s", H.save);
    if (rl_nds_dsi_storage_poll(H.run.m, RL_NDS_TICK_HZ) < 0)
        rl_log(RL_LOG_WARN, "nds", "DSi storage commit failed; recent SD card or NAND changes are not saved");
    rl_sched_post(s, e, when + RL_NDS_FRAME_TICKS);
}

/** @brief The clock's start: the rtc.time setting ("YYYY-MM-DD HH:MM:SS") or the host's local time. */
static bool start_clock(rl_nds *m)
{
    rl_nds_time t = {2000, 1, 1, 0, 0, 0};
    const char *pin = rl_setting_str("rtc.time");
    if (*pin) {
        static const char *names[] = {"rtc.time year", "rtc.time month", "rtc.time day", "rtc.time hour",
                                      "rtc.time minute", "rtc.time second"};
        static const uint64_t min[] = {2000, 1, 1, 0, 0, 0};
        static const uint64_t max[] = {2099, 12, 31, 23, 59, 59};
        static const char separators[] = {'-', '-', ' ', ':', ':'};
        uint64_t values[6];
        for (size_t i = 0; i < 6; i++) {
            const char *end = i < 5 ? strchr(pin, separators[i]) : pin + strlen(pin);
            char error[128];
            size_t len = end ? (size_t)(end - pin) : strlen(pin);
            char *field = malloc(len + 1);
            if (!field) {
                fprintf(stderr, "relift-nds: cannot allocate memory for %s\n", names[i]);
                return false;
            }
            memcpy(field, pin, len);
            field[len] = 0;
            bool valid = rl_number_u64(names[i], field, 10, min[i], max[i], &values[i], error, sizeof error);
            free(field);
            if (!valid) {
                fprintf(stderr, "relift-nds: %s\n", error);
                return false;
            }
            if (i < 5 && !end) {
                fprintf(stderr, "relift-nds: rtc.time needs YYYY-MM-DD HH:MM:SS\n");
                return false;
            }
            pin = end + (i < 5);
        }
        static const unsigned days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        unsigned limit = days[values[1] - 1] + (values[1] == 2 && values[0] % 4 == 0);
        if (values[2] > limit) {
            fprintf(stderr, "relift-nds: invalid rtc.time day (expected 1..%u for month and year)\n", limit);
            return false;
        }
        t = (rl_nds_time){(uint16_t)values[0], (uint8_t)values[1], (uint8_t)values[2], (uint8_t)values[3],
                          (uint8_t)values[4], (uint8_t)values[5]};
    } else {
        time_t now = time(NULL);
        const struct tm *lt = localtime(&now);
        if (lt)
            t = (rl_nds_time){(uint16_t)(lt->tm_year + 1900), (uint8_t)(lt->tm_mon + 1), (uint8_t)lt->tm_mday,
                              (uint8_t)lt->tm_hour, (uint8_t)lt->tm_min, (uint8_t)lt->tm_sec};
    }
    rl_nds_set_time(m, &t);
    return true;
}

static bool frame_number(const char *option, const char *value, uint32_t *out)
{
    char *end;
    errno = 0;
    unsigned long n = strtoul(value, &end, 10);
    if (*value < '0' || *value > '9' || *end || errno == ERANGE || n > UINT32_MAX) {
        fprintf(stderr, "relift-nds: %s needs a number from 0 to 4294967295\n", option);
        return false;
    }
    *out = (uint32_t)n;
    return true;
}

static bool append_value(uint32_t **values, size_t *count, size_t *capacity, uint32_t value)
{
    if (*count == *capacity) {
        if (*capacity > SIZE_MAX / sizeof **values / 2)
            return false;
        size_t next = *capacity ? *capacity * 2 : 16;
        uint32_t *grown = realloc(*values, next * sizeof *grown);
        if (!grown)
            return false;
        *values = grown;
        *capacity = next;
    }
    (*values)[(*count)++] = value;
    return true;
}

static void free_options(void)
{
    free(H.png_frames);
    free(H.peek);
}

static int16_t microphone_sample(void *user, uint32_t rate)
{
    host *h = user;
    if (h->mic_rate != rate) {
        h->mic_rate = rate;
        h->mic_pos = h->mic_count = 0;
    }
    if (h->mic_pos == h->mic_count) {
        h->mic_pos = 0;
        h->mic_count = rl_audio_input_read(h->mic, rate, h->mic_pcm, sizeof h->mic_pcm / sizeof *h->mic_pcm);
    }
    return h->mic_pos < h->mic_count ? h->mic_pcm[h->mic_pos++] : 0;
}

static void close_microphone(void)
{
    if (H.mic) {
        rl_nds_dsi_set_mic_source(H.run.m, NULL, NULL);
        rl_audio_input_close(H.mic);
        H.mic = NULL;
    }
}

static void on_exit_code(uint32_t code)
{
    close_microphone();
    save_now();
    report();
    free_options();
    rl_finish_exit(code);
}

static const char *arg_value(int argc, char **argv, int *i)
{
    if (*i + 1 >= argc) {
        fprintf(stderr, "relift-nds: %s needs a value\n", argv[*i]);
        free_options();
        rl_finish_exit(2);
    }
    return argv[++*i];
}

/** @brief Reads the options of argv from index first on; returns 0, or 2 for an unknown one. */
static int options(int argc, char **argv, int first, uint64_t *max_ticks)
{
    for (int i = first; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--wifi-local")) {
            if (first != 1 || i + 1 >= argc || H.wifi_local) {
                fprintf(stderr, "relift-nds: --wifi-local is a command-line-only option and takes one endpoint pair.\n");
                return 2;
            }
            H.wifi_local = argv[++i];
            continue;
        }
        if (!strcmp(a, "--headless")) {
            H.headless = true;
            continue;
        }
        if (!strcmp(a, "--no-save")) {
            H.no_save = true;
            continue;
        }
        if (!strcmp(a, "--save")) {
            const char *save = arg_value(argc, argv, &i);
#if defined(_WIN32)
            if (first != 0) {
                if (!rl_file_save_cli_path(H.save, sizeof H.save, save))
                    return 2;
                continue;
            }
#endif
            snprintf(H.save, sizeof H.save, "%s", save);
            continue;
        }
        if (!strcmp(a, "--max-ticks")) {
            uint64_t n;
            char error[128];
            if (!rl_number_u64(a, arg_value(argc, argv, &i), 0, 0, UINT64_MAX, &n, error, sizeof error)) {
                fprintf(stderr, "relift-nds: %s\n", error);
                return 2;
            }
            *max_ticks = n;
        } else if (!strcmp(a, "--peek")) {
            uint64_t n;
            char error[128];
            if (!rl_number_u64(a, arg_value(argc, argv, &i), 0, 0, UINT32_MAX, &n, error, sizeof error)) {
                fprintf(stderr, "relift-nds: %s\n", error);
                return 2;
            }
            uint32_t at = (uint32_t)n;
            if (!append_value(&H.peek, &H.peeks, &H.peek_capacity, at)) {
                fprintf(stderr, "relift-nds: cannot allocate --peek list\n");
                return 2;
            }
        } else if (!strcmp(a, "--stats"))
            H.stats = true;
        else if (!strcmp(a, "--console")) {
            const char *v = arg_value(argc, argv, &i);
            if (!v)
                return 2;
            if (rl_settings_set("console.mode", v) != RL_SETTING_OK) {
                fprintf(stderr, "relift-nds: invalid --console %s (expected auto, ds or dsi)\n", v);
                return 2;
            }
        } else if (!strcmp(a, "--frame-log"))
            H.frame_log = true;
        else if (!strcmp(a, "--until-debug"))
            H.stop_debug = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--frames")) {
            if (!frame_number(a, arg_value(argc, argv, &i), &H.stop_frames))
                return 2;
        }
        else if (!strcmp(a, "--png"))
            H.png = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--png-shown"))
            H.png_shown = true;
        else if (!strcmp(a, "--png-dir"))
            H.png_dir = arg_value(argc, argv, &i);
        else if (!strcmp(a, "--png-every")) {
            if (!frame_number(a, arg_value(argc, argv, &i), &H.png_every))
                return 2;
        }
        else if (!strcmp(a, "--png-frames")) {
            const char *v = arg_value(argc, argv, &i);
            do {
                if (*v < '0' || *v > '9') {
                    fprintf(stderr, "relift-nds: invalid --png-frames (expected comma-separated numbers 0..4294967295)\n");
                    return 2;
                }
                char *end;
                errno = 0;
                unsigned long n = strtoul(v, &end, 10);
                if (errno == ERANGE || n > UINT32_MAX || (*end && *end != ',')) {
                    fprintf(stderr, "relift-nds: invalid --png-frames (expected comma-separated numbers 0..4294967295)\n");
                    return 2;
                }
                if (!append_value(&H.png_frames, &H.png_frame_count, &H.png_frame_capacity, (uint32_t)n)) {
                    fprintf(stderr, "relift-nds: cannot allocate --png-frames list\n");
                    return 2;
                }
                if (!*end)
                    break;
                v = end + 1;
            } while (true);
        }
        else if (!strncmp(a, "--relift-", 9))
            i += strchr(a, '=') ? 0 : 1;
        else {
            fprintf(stderr, "relift-nds: unknown option %s\n", a);
            return 2;
        }
    }
    return 0;
}

static void on_window(void *user, rl_window *w, int event)
{
    (void)user;
    (void)w;
    if (event == RL_WINDOW_CLOSE)
        __atomic_store_n(&H.quit, true, __ATOMIC_RELEASE);
    else if (event == RL_WINDOW_BACKGROUND)
        __atomic_store_n(&H.save_requested, true, __ATOMIC_RELEASE);
}

/** @brief The run, on its own thread when a window backend runs the event loop on the caller's. */
static int run_body(void *arg)
{
    const rl_nds_program *p = arg;
    rl_frame_reset();
    rl_mods_reset();
    if (rl_mods_attach(p->mods, NULL, NULL, NULL) != 0)
        return 1;
    const rl_window_backend *b = rl_window_backend_current();
    if (b && b->present_rgb) {
        H.win = rl_window_open_rgb(b, p->title && *p->title ? p->title : "relift", RL_NDS_SCREEN_W * 2, RL_NDS_SCREEN_H * 4);
    }
    if (H.win) {
        static const uint32_t sizes[RL_SCREENS][2] = {{RL_NDS_SCREEN_W, RL_NDS_SCREEN_H}, {RL_NDS_SCREEN_W, RL_NDS_SCREEN_H}};
        rl_screens_declare(sizes, 1);
        H.out = rl_audio_open(RL_NDS_AUDIO_RATE, 2);
        if (H.out)
            rl_audio_pause(H.out, false);
    }
    if (H.win || H.png_every || H.png_frame_count || H.stop_frames || H.frame_log || rl_ports_script_wanted() ||
        getenv("RELIFT_INPUT_SCRIPT"))
        rl_nds_set_frame_hook(H.run.m, on_frame, NULL);
    if (rl_nds_is_dsi(H.run.m) && rl_setting_source_of("dsi.microphone") == RL_SOURCE_ENV &&
        rl_setting_bool("dsi.microphone")) {
        H.mic = rl_audio_input_open();
        if (H.mic)
            rl_nds_dsi_set_mic_source(H.run.m, microphone_sample, &H);
        else
            rl_log(RL_LOG_WARN, "nds", "microphone capture unavailable; using silence");
    }
    int r = rl_nds_run_start(&H.run);
    close_microphone();
    save_now();
    rl_audio_close(H.out);
    H.out = NULL;
    rl_screens_reset();
    if (H.win)
        b->close(H.win);
    H.win = NULL;
    return r;
}

int rl_nds_main(const rl_nds_program *p, int argc, char **argv)
{
    return rl_nds_main_with_slot1(p, argc, argv, NULL);
}

int rl_nds_main_with_slot1(const rl_nds_program *p, int argc, char **argv, int (*init)(rl_nds *m))
{
    memset(&H, 0, sizeof H);
    uint64_t max_ticks = 0;
    rl_nds_declare_settings();
    rl_touchpad_declare(rl_nds_touchpad());
    {
        char id[64];
        if (rl_nds_game_id(p->rom, p->rom_len, id, sizeof id))
            rl_settings_set_game(id);
    }
    rl_settings_args(argc, argv);
    if (options((int)p->arg_count, (char **)p->args, 0, &max_ticks) != 0 || options(argc, argv, 1, &max_ticks) != 0) {
        free_options();
        return 2;
    }
    if (H.png_dir && !H.png_every && !H.png_frame_count)
        H.png_every = 1;
    static const rl_guest_desc guest = {.name = "nds", .page_size = 0x1000, .address_bits = 32, .tick_hz = RL_NDS_TICK_HZ};
    if (rl_core_init(&guest, rl_arm32_cpu()) != 0) {
        free_options();
        return 1;
    }
    if (rl_nds_run_init(&H.run, p) != 0) {
        fprintf(stderr, "relift-nds: cannot start %s\n", p->title && *p->title ? p->title : "the cartridge");
        free_options();
        return 1;
    }
    if (rl_nds_is_dsi(H.run.m) && rl_setting_source_of("dsi.camera_image") == RL_SOURCE_ENV)
        rl_nds_dsi_camera_image(H.run.m, rl_setting_str("dsi.camera_image"));
    if (init && init(H.run.m) != 0) {
        fprintf(stderr, "relift-nds: Slot-1 initialization failed\n");
        rl_nds_run_free(&H.run);
        free_options();
        return 1;
    }
    H.run.max_ticks = max_ticks;
    rl_ports_declare(rl_nds_ports, rl_nds_ports_count);
    if (rl_touchpad_wanted())
        rl_ports_declare(rl_nds_ports_touchpad, rl_nds_ports_touchpad_count);
    rl_ports_bind_defaults();
    rl_nds_controls_find(&H.controls);
    if (H.stop_debug)
        rl_nds_set_debug_hook(H.run.m, on_debug, NULL);
    if (!start_clock(H.run.m)) {
        rl_nds_run_free(&H.run);
        free_options();
        return 2;
    }
    if (rl_nds_save_set(H.run.m, rl_setting_str("save.type")) != 0)
        rl_log(RL_LOG_WARN, "nds", "unknown save.type %s; the chip is chosen from the game's commands", rl_setting_str("save.type"));
    if (!H.no_save) {
        const char *name = p->title;
        if (!H.save[0] && p->save && *p->save)
            snprintf(H.save, sizeof H.save, "%s", p->save);
        else if (!H.save[0] && name && *name && !rl_nds_save_path(H.save, sizeof H.save, name))
            H.save[0] = 0;
        if (H.save[0] && rl_nds_save_read(H.run.m, H.save) < 0)
            rl_log(RL_LOG_WARN, "nds", "the save %s does not fit the backup chip; starting without it", H.save);
    } else {
        H.save[0] = 0;
    }
    if (!attach_storage(H.run.m)) {
        rl_nds_run_free(&H.run);
        free_options();
        return 2;
    }
    if (!wifi_start(&H)) {
        rl_nds_run_free(&H.run);
        free_options();
        return 2;
    }
    rl_nds_set_stop_hook(H.run.m, on_stop, NULL);
    if (H.save[0] || rl_nds_is_dsi(H.run.m)) {
        H.save_ev = (rl_event){.fire = save_tick};
        rl_sched_post(H.run.s, &H.save_ev, RL_NDS_FRAME_TICKS);
    }
    if (max_ticks && max_ticks != UINT64_MAX) {
        H.max_ev = (rl_event){.fire = max_tick};
        rl_sched_post(H.run.s, &H.max_ev, max_ticks + 1);
    }
    rl_nds_set_power_off_hook(H.run.m, power_off, NULL);
    rl_set_exit_hook(on_exit_code);
    if (H.headless)
        rl_settings_set("video", "headless");
    rl_window_set_events(on_window, NULL);
    rl_post_set_pixel_art(true);
    int r = rl_window_main(run_body, (void *)p);
    rl_post_set_pixel_art(false);
    rl_window_set_events(NULL, NULL);
    rl_set_exit_hook(NULL);
    report();
#if defined(__linux__) && !defined(__ANDROID__)
    if (H.wifi_local) {
        rl_sched_cancel(H.run.s, &H.wifi_event);
        rl_nds_dsi_wifi_set_link(H.run.m, NULL, NULL, NULL);
        wifi_close(&H);
    }
#endif
    rl_nds_run_free(&H.run);
    free_options();
    return r;
}