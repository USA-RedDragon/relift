typedef unsigned long u64;
typedef unsigned int u32;
enum { fault = 14, inval = 22 };
#define SCE(error) (0x80020000u + (error))
#define SECOND 1000000000ul

struct stamp { long sec, frac; };
struct sample { struct stamp value; u64 guard; };

struct clock_api {
    u64 (*tsc)(void);
    u64 (*freq)(void);
    u64 (*counter)(void);
    u64 (*counter_freq)(void);
    int (*clock)(int, struct stamp *);
    int (*wall)(struct stamp *, void *);
    int (*sleep)(const struct stamp *, struct stamp *);
    int (*posix_sleep)(const struct stamp *, struct stamp *);
    volatile int *(*error)(void);
    long (*write)(int, const char *, u64);
    void (*exit)(int);
#ifdef PS5
    int (*res)(int, struct stamp *);
    int (*posix_clock)(int, struct stamp *);
    int (*posix_res)(int, struct stamp *);
    int (*posix_wall)(struct stamp *, void *);
#endif
};

static int valid(const struct sample *s, long precision)
{
    return s->value.sec >= 0 && s->value.frac >= 0 && s->value.frac < precision && s->guard == 0x8033u;
}

static u64 ticks(const struct sample *s)
{
    return (u64)s->value.sec * SECOND + (u64)s->value.frac;
}

static int clocks(const struct clock_api *api)
{
    struct sample stamp, remainder;
    struct stamp req = {0, 2000000};
    stamp.guard = remainder.guard = 0x8033u;
    if (api->freq() != SECOND || api->counter_freq() != SECOND) return 40;
    const u64 lo = api->tsc();
    const u64 count = api->counter();
    if (api->clock(4, &stamp.value) || !valid(&stamp, SECOND)) return 41;
    if (ticks(&stamp) < lo || ticks(&stamp) > api->tsc()) return 42;
    remainder.value.sec = remainder.value.frac = -1;
    if (api->sleep(&req, &remainder.value) || remainder.value.sec || remainder.value.frac || !valid(&remainder, SECOND)) return 43;
    if (api->counter() - count < 2000000 || api->tsc() - lo < 2000000) return 44;
    remainder.value.sec = remainder.value.frac = -1;
    if (api->posix_sleep(&req, &remainder.value) || remainder.value.sec || remainder.value.frac || !valid(&remainder, SECOND)) return 45;
    if (api->wall(&stamp.value, 0) || !valid(&stamp, 1000000) || !stamp.value.sec) return 46;
    if ((u32)api->clock(4, 0) != SCE(fault)) return 47;
    req.frac = SECOND;
    if ((u32)api->sleep(&req, 0) != SCE(inval) || api->posix_sleep(&req, 0) != -1 || *api->error() != inval) return 48;
    return 37;
}

#ifdef PS5
static int ps5_clocks(const struct clock_api *api)
{
    struct sample stamp;
    stamp.guard = 0x8033u;
    if (api->res(13, &stamp.value) || !valid(&stamp, SECOND) || stamp.value.sec != 1 || stamp.value.frac) return 60;
    if (api->posix_res(21, &stamp.value) || !valid(&stamp, SECOND) || stamp.value.sec || stamp.value.frac != 1000) return 61;
    if (api->posix_clock(21, &stamp.value) || !valid(&stamp, SECOND) || stamp.value.frac % 1000) return 62;
    if (api->posix_wall(&stamp.value, 0) || !valid(&stamp, 1000000) || !stamp.value.sec) return 63;
    if (api->posix_res(15, &stamp.value) != -1 || *api->error() != inval) return 64;
    return 37;
}
#endif

void time_main(u64 argc, const struct clock_api *api, const char *marker)
{
    int rc = 90;
    if (argc == 1) rc = clocks(api);
#ifdef PS5
    if (argc == 3) rc = ps5_clocks(api);
#endif
    if (argc == 2) {
        struct stamp stamp;
        if (api->write(1, marker, 4) != 4) api->exit(91);
        api->clock(0x7f, &stamp);
        rc = 92;
    }
    api->exit(rc);
}
