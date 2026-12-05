/**
 * @file sdl2_scenario.h
 * @brief One SDL2 workload, built natively for i386 (sdl2_native.c) and on
 * the host through the generated thunks (sdl2_harness.c), with SDL's dummy
 * video and audio drivers. Both print the same report.
 *
 * Every call happens in its own statement before the printf that reports
 * it: argument evaluation order differs between the two compilers.
 *
 * The includer defines gaddr, galloc, gp, sdl(name, slots, n) (a call with
 * 32-bit cdecl slots giving eax), sdl64 (giving edx:eax), sdlf (giving
 * st(0) as a double), guest_watch_fn (the guest address of a function
 * that calls guest_watch), guest_fopen (the guest C library's fopen) and
 * gfp_text (reads back a file it wrote).
 */
#include <stdio.h>
#include <string.h>

/** @brief i386 layouts and SDL constants the scenario uses. */
enum {
    SURF_format = 4,
    SURF_w = 8,
    SURF_h = 12,
    SURF_pitch = 16,
    SURF_pixels = 20,
    SURF_userdata = 24,
    SURF_clip_rect = 36,
    SURF_refcount = 56,
    FMT_format = 0,
    FMT_palette = 4,
    FMT_BitsPerPixel = 8,
    FMT_Rmask = 12,
    FMT_Amask = 24,
    PAL_ncolors = 0,
    PAL_colors = 4,
    UEV_code = 12,
    UEV_data1 = 16,
    UEV_data2 = 20,
    EVENT_SIZE = 56,
    HID_next = 44,
    SDL_INIT_VIDEO = 0x20,
    SDL_INIT_EVENTS = 0x4000,
    SDL_WINDOW_HIDDEN = 0x8,
    SDL_PIXELFORMAT_RGB565 = 0x15151002,
    SDL_USEREVENT = 0x8000,
};

#define SDL(name, ...)                                                                             \
    ({                                                                                             \
        const uint32_t s_[] = {0, __VA_ARGS__};                                                    \
        sdl(name, s_ + 1, sizeof s_ / 4 - 1);                                                      \
    })

static uint32_t rd(gaddr a, unsigned n)
{
    uint32_t v = 0;
    memcpy(&v, gp(a), n);
    return v;
}

static void wr(gaddr a, uint32_t v)
{
    memcpy(gp(a), &v, 4);
}

static gaddr gdata(const void *p, size_t n)
{
    gaddr a = galloc(n);
    memcpy(gp(a), p, n);
    return a;
}

static gaddr gstr(const char *s)
{
    return gdata(s, strlen(s) + 1);
}

static const char *cs(uint32_t a)
{
    return a ? (const char *)gp(a) : "(null)";
}

static uint32_t fnv(gaddr a, uint32_t n)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++)
        h = (h ^ gp(a)[i]) * 16777619u;
    return h;
}

static uint32_t fbits(float f)
{
    uint32_t v;
    memcpy(&v, &f, 4);
    return v;
}

static uint32_t watch_calls, watch_last_type, watch_last_code, watch_bad;
static gaddr watch_ud, pushed_data1;

/** @brief The guest's event watch: records what it saw and changes nothing. */
static uint32_t guest_watch(uint32_t userdata, uint32_t event)
{
    watch_calls++;
    watch_bad += userdata != watch_ud;
    watch_last_type = rd(event, 4);
    if (watch_last_type == SDL_USEREVENT) {
        watch_last_code = rd(event + UEV_code, 4);
        watch_bad += rd(event + UEV_data1, 4) != pushed_data1;
    }
    return 1;
}

static void surface_report(const char *what, gaddr s)
{
    gaddr fmt = rd(s + SURF_format, 4);
    uint32_t h = rd(s + SURF_h, 4), pitch = rd(s + SURF_pitch, 4);
    printf("%s: %ux%u pitch %u format %08x bpp %u masks %08x/%08x pixels %08x refcount %u\n", what,
           rd(s + SURF_w, 4), h, pitch, rd(fmt + FMT_format, 4), rd(fmt + FMT_BitsPerPixel, 1),
           rd(fmt + FMT_Rmask, 4), rd(fmt + FMT_Amask, 4), fnv(rd(s + SURF_pixels, 4), h * pitch),
           rd(s + SURF_refcount, 4));
}

static void scenario(void)
{
    printf("SDL_Init %d\n", (int)SDL("SDL_Init", SDL_INIT_VIDEO | SDL_INIT_EVENTS));
    gaddr ver = galloc(4);
    SDL("SDL_GetVersion", ver);
    printf("version %u.%u.%u\n", rd(ver, 1), rd(ver + 1, 1), rd(ver + 2, 1));
    printf("driver %s platform %s\n", cs(SDL("SDL_GetCurrentVideoDriver")), cs(SDL("SDL_GetPlatform")));
    printf("performance frequency %llu\n", (unsigned long long)sdl64("SDL_GetPerformanceFrequency", NULL, 0));
    const uint32_t two[] = {0, 0x40000000};
    (void)two;
    printf("window brightness without a window %.9g\n", sdlf("SDL_GetWindowBrightness", (const uint32_t[]){0}, 1));
    SDL("SDL_ClearError");
    printf("error [%s]\n", cs(SDL("SDL_GetError")));
    printf("load %x\n", SDL("SDL_LoadObject", gstr("relift-no-such-library.so")));
    printf("error [%s]\n", cs(SDL("SDL_GetError")));
    SDL("SDL_ClearError");
    printf("error [%s]\n", cs(SDL("SDL_GetError")));

    gaddr s = SDL("SDL_CreateRGBSurface", 0, 32, 16, 32, 0xff0000, 0xff00, 0xff, 0xff000000);
    surface_report("rgb surface", s);
    gaddr fmt = rd(s + SURF_format, 4);
    uint32_t red = SDL("SDL_MapRGB", fmt, 255, 0, 0);
    printf("mapped red %08x\n", red);
    const int32_t rect[] = {4, 2, 10, 6};
    printf("fill %d\n", (int)SDL("SDL_FillRect", s, gdata(rect, sizeof rect), red));
    surface_report("filled", s);
    gaddr px = rd(s + SURF_pixels, 4);
    for (uint32_t i = 0; i < 32; i++)
        wr(px + 4 * i, 0xff000000u | i * 0x010203u);
    wr(s + SURF_userdata, 0x1234);
    const int32_t clip[] = {1, 1, 20, 10};
    SDL("SDL_SetClipRect", s, gdata(clip, sizeof clip));
    printf("clip %d %d %d %d userdata %x\n", (int)rd(s + SURF_clip_rect, 4), (int)rd(s + SURF_clip_rect + 4, 4),
           (int)rd(s + SURF_clip_rect + 8, 4), (int)rd(s + SURF_clip_rect + 12, 4), rd(s + SURF_userdata, 4));
    gaddr c = SDL("SDL_ConvertSurfaceFormat", s, SDL_PIXELFORMAT_RGB565, 0);
    surface_report("converted to RGB565", c);

    gaddr p8 = SDL("SDL_CreateRGBSurface", 0, 8, 8, 8, 0, 0, 0, 0);
    gaddr pal = rd(rd(p8 + SURF_format, 4) + FMT_palette, 4);
    printf("palette colors %u\n", rd(pal + PAL_ncolors, 4));
    const uint8_t colors[] = {10, 20, 30, 255, 200, 100, 50, 255, 0, 255, 0, 255, 1, 2, 3, 4};
    SDL("SDL_SetPaletteColors", pal, gdata(colors, sizeof colors), 0, 4);
    printf("palette[1] %08x\n", rd(rd(pal + PAL_colors, 4) + 4, 4));
    gaddr p8px = rd(p8 + SURF_pixels, 4);
    for (uint32_t i = 0; i < 64; i++)
        gp(p8px)[i] = (uint8_t)(i % 4);
    const int32_t at[] = {20, 4, 0, 0};
    gaddr dr = gdata(at, sizeof at);
    printf("blit %d\n", (int)SDL("SDL_UpperBlit", p8, 0, s, dr));
    printf("blit rect %d %d %d %d\n", (int)rd(dr, 4), (int)rd(dr + 4, 4), (int)rd(dr + 8, 4), (int)rd(dr + 12, 4));
    surface_report("after blit", s);
    SDL("SDL_FreeSurface", p8);
    SDL("SDL_FreeSurface", c);

    watch_ud = gstr("watch");
    SDL("SDL_AddEventWatch", guest_watch_fn(), watch_ud);
    gaddr ev = galloc(EVENT_SIZE);
    wr(ev, SDL_USEREVENT);
    wr(ev + UEV_code, 77);
    pushed_data1 = gstr("payload");
    wr(ev + UEV_data1, pushed_data1);
    wr(ev + UEV_data2, 0);
    int pushed = (int)SDL("SDL_PushEvent", ev);
    printf("push %d watch calls %u type %x code %u bad %u\n", pushed, watch_calls, watch_last_type,
           watch_last_code, watch_bad);
    gaddr got = galloc(EVENT_SIZE);
    int n = 0;
    while (SDL("SDL_PollEvent", got)) {
        uint32_t t = rd(got, 4);
        if (t == SDL_USEREVENT)
            printf("polled user event code %u data1 %s data2 %x\n", rd(got + UEV_code, 4), cs(rd(got + UEV_data1, 4)),
                   rd(got + UEV_data2, 4));
        n++;
    }
    printf("polled %d events\n", n > 0);
    SDL("SDL_DelEventWatch", guest_watch_fn(), watch_ud);
    SDL("SDL_PushEvent", ev);
    printf("after removing the watch: calls %u\n", watch_calls);

    gaddr win = SDL("SDL_CreateWindow", gstr("relift thunks"), 0, 0, 64, 48, SDL_WINDOW_HIDDEN);
    gaddr w = galloc(4), h = galloc(4);
    SDL("SDL_GetWindowSize", win, w, h);
    printf("window %d %ux%u title %s\n", win != 0, rd(w, 4), rd(h, 4), cs(SDL("SDL_GetWindowTitle", win)));
    SDL("SDL_SetWindowTitle", win, gstr("renamed"));
    gaddr op = galloc(4);
    int setop = (int)SDL("SDL_SetWindowOpacity", win, fbits(0.25f));
    int getop = (int)SDL("SDL_GetWindowOpacity", win, op);
    printf("opacity set %d get %d value %08x brightness %.9g\n", setop, getop, rd(op, 4),
           sdlf("SDL_GetWindowBrightness", (const uint32_t[]){win}, 1));
    printf("title %s\n", cs(SDL("SDL_GetWindowTitle", win)));
    SDL("SDL_DestroyWindow", win);

    static const char text[] = "0123456789abcdef";
    gaddr rw = SDL("SDL_RWFromMem", gdata(text, sizeof text), sizeof text);
    printf("rw size %u\n", (uint32_t)sdl64("SDL_RWsize", (const uint32_t[]){rw}, 1));
    printf("seek %u\n", (uint32_t)sdl64("SDL_RWseek", (const uint32_t[]){rw, 5, 0, 0}, 4));
    gaddr buf = galloc(8);
    printf("read %u: %.4s\n", SDL("SDL_RWread", rw, buf, 1, 4), (const char *)gp(buf));
    printf("close %d\n", (int)SDL("SDL_RWclose", rw));
    /* The errno the library sets reaches the guest's errno: a failed open of a missing file sets ENOENT, and a call
     * that stores none leaves the guest's value. */
    *guest_errno() = 77;
    SDL("SDL_GetPlatform");
    printf("errno after a call that stores none %d\n", *guest_errno());
    gaddr missing = gdata("/relift-no-such-dir/missing.bin", 32);
    gaddr none = SDL("SDL_RWFromFile", missing, gdata("rb", 3));
    printf("RWFromFile of a missing file %u errno %d\n", none, *guest_errno());

    gaddr fmt1 = gstr("int %d %5d|%-5d|%+d %x %#o %lu %lld %hhd %hd %c %s %.3s %10.4f %e %g %.0f %% %p %zu end");
    const uint32_t fargs[] = {
        fmt1, (uint32_t)-42, 7, 7, 3, 0xbeef, 8, 4000000000u, 1, 2, 0x1ff, 0x12345, 'Z', gstr("str"),
        gstr("truncated"), 0x54442d18, 0x400921fb, 0, 0x3ff00000, 0xeb1c432d, 0x3f1a36e2, 0, 0x3ff80000,
        0x1234, 17,
    };
    printf("SetError %d\n", (int)sdl("SDL_SetError", fargs, sizeof fargs / 4));
    printf("formatted [%s]\n", cs(SDL("SDL_GetError")));
    gaddr strp = galloc(4);
    printf("asprintf %d\n", (int)SDL("SDL_asprintf", strp, gstr("<%s:%08X:%-3c>"), gstr("abc"), 0xcafe, 'q'));
    printf("asprintf text [%s]\n", cs(rd(strp, 4)));
    SDL("SDL_free", rd(strp, 4));
    gaddr vl = gdata((const uint32_t[]){gstr("from a va_list"), 99}, 8);
    printf("vasprintf %d\n", (int)SDL("SDL_vasprintf", strp, gstr("%s %d"), vl));
    printf("vasprintf text [%s]\n", cs(rd(strp, 4)));
    SDL("SDL_Log", gstr("log %d %s"), 5, gstr("five"));
    SDL("SDL_LogWarn", 1, gstr("warn %u"), 6);
    SDL("SDL_LogMessage", 0, 5, gstr("message %x"), 0xabc);
    SDL("SDL_LogMessageV", 0, 6, gstr("message v %s %d"), vl);

    gaddr locales = SDL("SDL_GetPreferredLocales");
    for (gaddr l = locales; l && rd(l, 4); l += 8)
        printf("locale %s %s\n", cs(rd(l, 4)), cs(rd(l + 4, 4)));
    SDL("SDL_free", locales);
    printf("touch finger %x\n", SDL("SDL_GetTouchFinger", 0, 0, 0));
    gaddr hid = SDL("SDL_hid_enumerate", 0, 0);
    int hids = 0;
    for (gaddr d = hid; d; d = rd(d + HID_next, 4))
        hids++;
    printf("hid devices %d\n", hids);
    SDL("SDL_hid_free_enumeration", hid);
    gaddr dflt = SDL("SDL_GetDefaultAssertionHandler");
    SDL("SDL_SetAssertionHandler", dflt, 0x77);
    gaddr ud = galloc(4);
    int same = SDL("SDL_GetAssertionHandler", ud) == dflt;
    printf("assertion handler round trip %d userdata %x\n", same, rd(ud, 4));
    printf("GL proc without a context %x\n", SDL("SDL_GL_GetProcAddress", gstr("glClear")));

    gaddr fp = guest_fopen(gstr(gfp_path()), gstr("w+b"));
    gaddr rwf = SDL("SDL_RWFromFP", fp, 1);
    printf("RWFromFP %d\n", rwf != 0);
    printf("write %u\n", SDL("SDL_RWwrite", rwf, gstr("through the guest stdio"), 1, 23));
    printf("size %u\n", (uint32_t)sdl64("SDL_RWsize", (const uint32_t[]){rwf}, 1));
    printf("seek %u\n", (uint32_t)sdl64("SDL_RWseek", (const uint32_t[]){rwf, 8, 0, 0}, 4));
    gaddr rb = galloc(16);
    printf("read %u: %.7s\n", SDL("SDL_RWread", rwf, rb, 1, 7), (const char *)gp(rb));
    int bad = (int)(int64_t)sdl64("SDL_RWseek", (const uint32_t[]){rwf, 0, 0, 9}, 4);
    printf("bad whence %d error [%s]\n", bad, cs(SDL("SDL_GetError")));
    printf("close %d\n", (int)SDL("SDL_RWclose", rwf));
    printf("file %s\n", gfp_text());

    SDL("SDL_FreeSurface", s);
    SDL("SDL_Quit");
    printf("done\n");
}
