/** Exercise the live mirror registry without a Vulkan device. */
#include "nvn_mirror.c"
#include <assert.h>

static pthread_barrier_t rendezvous;
static bool succeed;
static unsigned refused;
static mirror candidate = { .guest = 4096, .size = 4096 };

bool nvn_spec_guard(nvn_effect e)
{
    assert(e.kind == NVN_REJECT);
    ++refused;
    return true;
}

bool nvn_track_marks_on(void) { return false; }
bool nvn_track_add_marks(uint64_t addr, uint64_t size) { return nvn_track_add(addr, size); }

bool nvn_track_add(uint64_t addr, uint64_t size)
{
    assert(addr == candidate.guest && size == candidate.size);
    pthread_barrier_wait(&rendezvous);
    pthread_barrier_wait(&rendezvous);
    return succeed;
}

bool nvn_track_shadow_set(uint64_t addr, uint64_t size, nvn_track_shadow *s)
{
    assert(addr == candidate.guest && size == candidate.size && s == &candidate.sh);
    return true;
}

void rl_log(int level, const char *tag, const char *fmt, ...)
{
    (void)level;
    (void)tag;
    (void)fmt;
    abort();
}

static void *publish_one(void *arg)
{
    pthread_mutex_lock(&mi.lock);
    bool ok = mirror_track_locked(arg);
    pthread_mutex_unlock(&mi.lock);
    assert(ok == succeed);
    return NULL;
}

static void exercise(bool success)
{
    succeed = success;
    pthread_t publisher;
    assert(!pthread_create(&publisher, NULL, publish_one, &candidate));
    pthread_barrier_wait(&rendezvous);
    bool premature = nvn_mirror_any();
    nvn_mirror_written_marked();
    unsigned early = refused;
    pthread_barrier_wait(&rendezvous);
    nvn_mirror_written_marked();
    assert(!pthread_join(publisher, NULL));
    assert(!premature && !early);
    assert(nvn_mirror_any() == success);
    unsigned before = refused;
    nvn_mirror_written_marked();
    assert(refused == before + success);
    if (success)
        assert(mi.v[0] == &candidate && candidate.shadowed);
}

int main(void)
{
    assert(!pthread_barrier_init(&rendezvous, NULL, 2));
    pthread_once(&mi_once, mi_init);
    mirror *slots[1] = { NULL };
    mi.v = slots;
    mi.cap = 1;
    exercise(false);
    exercise(true);
    assert(!pthread_barrier_destroy(&rendezvous));
    return 0;
}
