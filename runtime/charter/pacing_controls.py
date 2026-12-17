"""Deadline-only controls for the runtime charter, with no audio queue reads."""

GB = "guests/gb/exact/gbmain.c"
GBA = "guests/gba/run/gbamain.c"
N64 = "guests/n64/run/n64main.c"
NDS = "guests/nds/run/ndsmain.c"
SMS = "guests/sms/run/smsmain.c"
GX2 = "guests/wiiu/gx2.c"
SHARED = "core/include/relift/pacing.h"
RUNNERS = (GB, GBA, N64, NDS, SMS, GX2)

# Verbatim throttle statements from 458bb50a81d8, before the extraction.
LEGACY = (
    ("legacy N64", N64, """        uint64_t t = now_ns();
        if (!H->next_ns || t > H->next_ns + 4 * span)
            H->next_ns = t;
        H->next_ns += span;
        if (H->next_ns > t)
            rl_sleep_ns(H->next_ns - t);"""),
    ("legacy GX2", GX2, """    uint64_t period = 1000000000ull / 60, now = now_ns();
    uint64_t next = g_t0 + ((now - g_t0) / period + 1) * period;
    struct timespec ts = {(time_t)((next - now) / 1000000000ull), (long)((next - now) % 1000000000ull)};
    nanosleep(&ts, NULL);"""),
)

SEEDS = (
    ("seed GB", GB, """    uint64_t t = now_ns();
    H->frame_due += FRAME_NS;
    if (H->frame_due > t) {
        uint64_t delay = H->frame_due - t;
        struct timespec d = {(time_t)(delay / 1000000000ull), (long)(delay % 1000000000ull)};
        nanosleep(&d, NULL);
    }"""),
    ("seed GBA", GBA, """    uint64_t tick = now_ns();
    H->next_ns = H->next_ns + FRAME_NS;
    if (tick < H->next_ns)
        rl_sleep_ns(H->next_ns - tick);"""),
    ("seed N64", N64, """    H->vi_due += span;
    uint64_t wall = now_ns();
    uint64_t wait_ns = H->vi_due > wall ? H->vi_due - wall : 0;
    if (wait_ns)
        rl_sleep_ns(wait_ns);"""),
    ("seed NDS", NDS, """    uint64_t now = rl_clock_ns();
    H.next_ns += FRAME_NS;
    if (now < H.next_ns)
        rl_sleep_ns(H.next_ns - now);"""),
    ("seed SMS", SMS, """    uint64_t now = rl_clock_ns();
    uint64_t deadline = now + FRAME_NS;
    uint64_t sample = rl_clock_ns();
    if (deadline > sample)
        rl_sleep_ns(deadline - sample);"""),
    ("seed GX2", GX2, """    uint64_t now = now_ns();
    uint64_t tick = g_t0 + ((now - g_t0) / vsync_period_ns + 1) * vsync_period_ns;
    uint64_t remaining = tick - now;
    struct timespec ts = {(time_t)(remaining / 1000000000ull), (long)(remaining % 1000000000ull)};
    nanosleep(&ts, NULL);"""),
)


def deadline_controls(check, read):
    problems = []
    for label, path, throttle in LEGACY + SEEDS:
        if not check(path, throttle):
            problems.append(f"negative control: {label} private frame deadline was not rejected")
    for path in (*RUNNERS, SHARED):
        if check(path, read(path)):
            problems.append(f"positive control: rejected shared pacing in {path}")
    # Reading a period grid for status, and an unrelated fixed sleep, are fine.
    status = LEGACY[1][2].split("    struct timespec", 1)[0]
    if check(GX2, status + "    record_status(next);\n    rl_sleep_ns(1000);\n"):
        problems.append("positive control: a status calculation with an unrelated sleep was rejected")
    return problems
