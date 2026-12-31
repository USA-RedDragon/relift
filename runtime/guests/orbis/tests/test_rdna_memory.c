#include "runner.h"

#if defined(__linux__) && defined(__x86_64__) && !defined(__ANDROID__)
#include "orbis_int.h"
#include "rdna_memory.h"
#include "vkdev.h"
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <time.h>

static const uint64_t program = UINT64_C(0x200010000), color = UINT64_C(0x200020000);
static const uint32_t code[] = { 17, 29, 31, 43 }, fragment[] = { 53, 59, 61, 71 };
static const uint32_t payload = 73, later = 101;
static uint32_t initial[65], observed[65];
static uint64_t io, ticket;
static rl_orbis_pm4 *pm, *other;
static rl_rdna_request request;
static atomic_bool cancelled, start, done;
static atomic_int contention;
static unsigned calls;
static pthread_mutex_t *vm_lock;
static _Thread_local bool learn, probe;

enum interference { CLEAN, READER, WRITER, INPUT, REMAP, ALIAS, QUEUE, CANCEL, LOSS, FAULT, TIMEOUT, REENTER };
static enum interference action;

/** @brief mem.c compares the actual writer; the test binary wraps external references. */
bool __real_rl_orbis_agc_write(uint64_t addr, const void *src, size_t n);
void rl_rdna_test_mutex(pthread_mutex_t *lock);

void rl_rdna_test_mutex(pthread_mutex_t *lock)
{
    if (learn) {
        vm_lock = lock;
        learn = false;
    }
    if (probe && vm_lock == lock) {
        probe = false;
        int rc = pthread_mutex_trylock(lock);
        if (!rc)
            pthread_mutex_unlock(lock);
        atomic_store(&contention, rc == EBUSY ? 1 : -1);
    }
}

static bool map(uint64_t addr, uint64_t offset, uint32_t rights)
{
    return rl_orbis_write(io, &addr, sizeof addr) &&
           !rl_orbis_direct_map2_inferred(io, RL_ORBIS_PAGE, rights, RL_ORBIS_MAP_FIXED, offset, RL_ORBIS_PAGE);
}

static bool bind_pc(uint32_t reg, uint64_t pc)
{
    uint32_t pair[] = { (uint32_t)(pc >> 8), (uint32_t)(pc >> 40) };
    return rl_orbis_pm4_set(pm, RL_PM4_SH, reg, pair, 2);
}

static bool setup(bool warm)
{
    rl_orbis_set_bits(34);
    if (rl_orbis_init_ps5_space(NULL, false, 0))
        return false;
    io = rl_orbis_kernel_alloc(RL_ORBIS_PAGE);
    pm = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    other = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, (rl_orbis_pm4_callbacks){ 0 });
    if (!io || !pm || !other || !bind_pc(0x2cc8, program) || !bind_pc(0x2c08, program + 256))
        return false;
    pm->read = other->read = rl_orbis_agc_read;
    pm->write = __real_rl_orbis_agc_write;
    other->write = rl_orbis_agc_write;
    other->acb = true;
    uint32_t packet[] = { 0xc0033700u, 0x00100200u, (uint32_t)color, (uint32_t)(color >> 32), later };
    for (unsigned i = 0; i < 2; ++i) {
        uint64_t offset = (i + 1) * 65536;
        if (rl_orbis_direct_allocate(offset, offset + 65536, 65536, 65536, 12, io) ||
            !map(i ? color : program, offset, 0x30))
            return false;
    }
    memset(initial, 0x5a, sizeof initial);
    if (!rl_orbis_agc_write(program, code, sizeof code) || !rl_orbis_agc_write(program + 256, fragment, sizeof fragment) ||
        !rl_orbis_agc_write(program + 512, &payload, 4) || !rl_orbis_agc_write(program + 768, packet, sizeof packet) ||
        !rl_orbis_agc_write(color, initial, sizeof initial))
        return false;
    if (warm) {
        uint32_t old = initial[0];
        initial[0] ^= 1;
        if (rl_orbis_draw_publish(color, (const uint8_t *)&old, (const uint8_t *)initial, 4, false))
            return false;
    }
    request = (rl_rdna_request){ .pm4 = pm, .es = { code, sizeof code }, .ps = { fragment, sizeof fragment },
        .count = 1, .inputs = { { program + 512, 4 } }, .cancelled = &cancelled,
        .color = { .image = { color, 64, 1, 256, 4, 0, 0, 1 }, .format = RL_ORBIS_RGBA8, .write_mask = 15 } };
    learn = true;
    return rl_orbis_agc_read(color, observed, sizeof observed) && vm_lock && !memcmp(initial, observed, sizeof initial);
}

static bool intact(void)
{
    return rl_orbis_agc_read(color, observed, sizeof observed) && !memcmp(initial, observed, sizeof initial);
}

static bool named(const char *why, const char *expected)
{
    return why && !strcmp(why, expected);
}

static void *interfere(void *arg)
{
    time_t end = time(NULL) + 5;
    while (!atomic_load(&start) && time(NULL) < end)
        sched_yield();
    if (!atomic_load(&start))
        return arg;
    if (rl_rdna_memory_issue())
        return arg;
    probe = true;
    bool ok = false;
    switch (action) {
    case READER: ok = rl_orbis_agc_read(color, observed, sizeof observed); break;
    case WRITER: ok = rl_orbis_agc_write(color, &later, 4); break;
    case INPUT: ok = rl_orbis_agc_write(program + 512, &later, 4); break;
    case REMAP: ok = !rl_orbis_munmap(color, RL_ORBIS_PAGE) && map(color, 131072, 0x30); break;
    case ALIAS: ok = map(color + 65536, 131072, 3); break;
    case QUEUE: ok = rl_orbis_pm4_run(other, program + 768, 5); break;
    case CANCEL: atomic_store(&cancelled, true); ok = true; break;
    case LOSS: ok = rl_vkdev_result(RLVK_ERROR_DEVICE_LOST) == RLVK_ERROR_DEVICE_LOST; break;
    default: break;
    }
    atomic_store(&done, true);
    return ok ? NULL : arg;
}

static const char *run_private(void *arg, const rl_rdna_private *job)
{
    ++calls;
    if (arg != &calls || job->count != 1 || job->inputs[0].bytes != 4 || job->bytes != 256 ||
        memcmp(job->inputs[0].data, &payload, 4) || memcmp(job->seed, initial, 256))
        return "bad private copy";
    uint32_t result;
    memcpy(&result, job->inputs[0].data, 4);
    if (action == REENTER)
        return rl_orbis_agc_read(color, observed, 4) ? "unguarded read" : "unexpected refusal";
    if (action != CLEAN && action != FAULT && action != TIMEOUT) {
        atomic_store(&start, true);
        time_t end = time(NULL) + 5;
        while (!atomic_load(&contention) && !atomic_load(&done) && time(NULL) < end)
            sched_yield();
        if (action != CANCEL && action != LOSS && (atomic_load(&contention) != 1 || atomic_load(&done)))
            return "interference not blocked";
        if ((action == CANCEL || action == LOSS) && !atomic_load(&done))
            return "lifecycle timeout";
    }
    memcpy(job->pixels, job->seed, job->bytes);
    memcpy(job->pixels, &result, 4);
    memcpy(job->pixels + 252, fragment, 4);
    if (action == TIMEOUT)
        return "raster fence timeout";
    return action == FAULT ? "raster fault" : NULL;
}

static const char *draw(void)
{
    ticket = rl_rdna_memory_issue();
    return rl_rdna_memory_draw(ticket, &request, run_private, &calls);
}

static void changed(void)
{
    initial[0] = payload;
    initial[63] = fragment[0];
}

static void exercise(enum interference op)
{
    CHECK(setup(true));
    action = op;
    pthread_t thread;
    CHECK_EQ(pthread_create(&thread, NULL, interfere, &calls), 0);
    const char *why = draw();
    void *error;
    CHECK_EQ(pthread_join(thread, &error), 0);
    CHECK(!error && calls == 1);
    if (op == CANCEL || op == LOSS) {
        bool refused = named(why, op == CANCEL ? "RDNA cancelled" : "RDNA device lost") && intact();
        CHECK(refused);
    } else {
        bool blocked = !why && atomic_load(&contention) == 1;
        CHECK(blocked);
        changed();
        if (op == READER)
            CHECK(!memcmp(initial, observed, sizeof initial));
        if (op == WRITER || op == QUEUE)
            initial[0] = later;
        CHECK(intact());
        if (op == INPUT) {
            uint32_t value;
            CHECK(rl_orbis_agc_read(program + 512, &value, 4) && value == later);
        }
        if (op == ALIAS)
            CHECK(named(draw(), "RDNA CPU mapping") && calls == 1);
    }
}

TEST(orbis_rdna_memory_reader) { exercise(READER); }
TEST(orbis_rdna_memory_writer) { exercise(WRITER); }
TEST(orbis_rdna_memory_input) { exercise(INPUT); }
TEST(orbis_rdna_memory_remap) { exercise(REMAP); }
TEST(orbis_rdna_memory_alias) { exercise(ALIAS); }
TEST(orbis_rdna_memory_queue) { exercise(QUEUE); }
TEST(orbis_rdna_memory_cancel) { exercise(CANCEL); }
TEST(orbis_rdna_memory_loss) { exercise(LOSS); }

TEST(orbis_rdna_memory_once)
{
    CHECK(setup(true));
    CHECK(!draw());
    changed();
    CHECK(intact());
    uint64_t copied = ticket;
    CHECK(rl_orbis_agc_write(color, &later, 4));
    initial[0] = later;
    const char *why = rl_rdna_memory_draw(copied, &request, run_private, &calls);
    bool closed = named(why, "RDNA spent") && calls == 1 && intact();
    CHECK(closed);
    action = FAULT;
    CHECK(named(draw(), "raster fault") && calls == 2 && intact());
    CHECK(named(rl_rdna_memory_draw(ticket, &request, run_private, &calls), "RDNA spent"));
    uint64_t next = rl_rdna_memory_issue();
    CHECK(next && !rl_rdna_memory_issue());
    CHECK(named(rl_rdna_memory_draw(copied, &request, run_private, &calls), "RDNA spent"));
    CHECK(named(rl_rdna_memory_draw(next, NULL, NULL, NULL), "RDNA request"));
}

static const char *empty(void *context, const rl_rdna_private *job)
{
    if (context || job->count || job->bytes != 256 || memcmp(job->seed, initial, job->bytes))
        return "bad empty draw";
    memcpy(job->pixels, job->seed, job->bytes);
    return NULL;
}

TEST(orbis_rdna_memory_empty)
{
    CHECK(setup(true));
    request.count = 0;
    ticket = rl_rdna_memory_issue();
    CHECK(ticket && !rl_rdna_memory_draw(ticket, &request, empty, NULL) && intact());
    atomic_store(&cancelled, true);
    CHECK(named(draw(), "RDNA cancelled") && !calls && intact());
}

TEST(orbis_rdna_memory_binding)
{
    CHECK(setup(true));
    request.count = 0;
    for (unsigned i = 0; i < 2; ++i) {
        CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "AgcRdna2Geometry", 1), 0);
        if (i)
            CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
        ticket = rl_rdna_memory_issue();
        CHECK(ticket && !rl_rdna_memory_issue());
        if (i)
            CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "AgcRdna2Geometry", 1), 0);
        else
            CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
        CHECK(!rl_rdna_memory_draw(ticket, &request, empty, NULL) && intact());
        CHECK(named(rl_rdna_memory_draw(ticket, &request, empty, NULL), "RDNA spent"));
    }
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
    request.count = 1;
    CHECK(rl_orbis_agc_write(program + sizeof code - 4, &later, 4));
    bool full = named(draw(), "RDNA ES code") && !calls && intact();
    CHECK(full);
    CHECK(rl_orbis_agc_write(program, code, sizeof code));
    CHECK(rl_orbis_agc_write(program + 256 + sizeof fragment - 4, &later, 4));
    CHECK(named(draw(), "RDNA PS code") && !calls && intact());
    CHECK(rl_orbis_agc_write(program + 256, fragment, sizeof fragment));
    unsigned high = 0x2cc9 - pm->profile->ranges[RL_PM4_SH].first;
    pm->written[RL_PM4_SH][high] = 0;
    CHECK(named(draw(), "RDNA program pair"));
    CHECK(bind_pc(0x2cc8, program));
    request.inputs[0].addr = color;
    CHECK(named(draw(), "RDNA overlap"));
    request.count = 0;
    request.color.image.storage_rows++;
    CHECK(named(draw(), "RDNA color"));
    CHECK(!calls && intact());
}

TEST(orbis_rdna_memory_mapping)
{
    CHECK(setup(true));
    CHECK(map(color + 65536, 65536, 0x30));
    CHECK(named(draw(), "RDNA alias") && !calls && intact());
    CHECK_EQ(rl_orbis_munmap(color + 65536, RL_ORBIS_PAGE), 0);
    CHECK(map(color + 65536, 65536, 3));
    CHECK(named(draw(), "RDNA CPU mapping") && !calls && intact());
}

TEST(orbis_rdna_memory_cold)
{
    CHECK(setup(false));
    CHECK(named(draw(), "RDNA cold color") && !calls && intact());
}

TEST(orbis_rdna_memory_timeout)
{
    CHECK(setup(true));
    action = TIMEOUT;
    bool untouched = named(draw(), "raster fence timeout") && calls == 1 && intact();
    CHECK(untouched);
    CHECK(named(rl_rdna_memory_draw(ticket, &request, run_private, &calls), "RDNA spent"));
}

#ifdef RL_ORBIS_RDNA_DEBUG
static int recurse(const char *arg)
{
    (void)arg;
    alarm(3);
    action = REENTER;
    return draw() ? 1 : 0;
}

TEST(orbis_rdna_memory_reentry)
{
    CHECK(setup(true));
    char error[512];
    int status = t_child(recurse, "", error, sizeof error);
    CHECK(status != -1 && WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    CHECK(strstr(error, "RDNA private guest access"));
}
#endif
#endif
