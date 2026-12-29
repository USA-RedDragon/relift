#include "../../sys_aio.c"

#include <pthread.h>

const bool lx_arch_big = false;
uint32_t lx_g32(uint32_t v) { return v; }
uint64_t lx_g64(uint64_t v) { return v; }

static aio_ctx ctx;
static aio_poll req = { .fd = 20, .events = L_POLLIN, .resfd = -1 };
static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static bool joining, resume, waiting, submitted;
static unsigned starts, joins, closes;
static int64_t result;

int64_t hio_epoll_wait(int ep, hio_epoll_event *events, int max, int64_t ns, void *waker)
{
    (void)ep; (void)events; (void)max; (void)ns; (void)waker;
    return -L_EIO;
}

int64_t hio_epoll_create(void) { return 10; }
int64_t hio_epoll_ctl(int ep, int op, int fd, uint32_t events, uint64_t data)
{
    (void)events;
    return ep == 10 && op == 1 && fd == 20 && data ? 0 : -L_EINVAL;
}
int64_t hio_dup(int fd, int min) { (void)min; return fd; }
int64_t hio_close(int fd) { closes += fd == 10; return 0; }
int64_t hio_write(int fd, const void *p, uint64_t n) { (void)fd; (void)p; return n; }
void *hio_waker_new(void) { return &gate; }
void hio_waker_free(void *p) { (void)p; }
void hio_waker_kick(void *p) { (void)p; }
void hio_waker_clear(void *p) { (void)p; }
struct rl_thread *rl_thread_alloc(void) { return (struct rl_thread *)&ctx; }
void rl_thread_free(struct rl_thread *t) { (void)t; }
int hio_spawn_blocked(struct rl_thread *t, void (*body)(struct rl_thread *))
{
    (void)t; (void)body;
    starts++;
    return 0;
}

void rl_thread_join(struct rl_thread *t)
{
    (void)t;
    joins++;
    pthread_mutex_lock(&gate);
    joining = true;
    pthread_cond_broadcast(&changed);
    while (!resume)
        pthread_cond_wait(&changed, &gate);
    pthread_mutex_unlock(&gate);
}

void hio_shared_free(void *p, size_t n) { (void)p; (void)n; }
void rl_shm_destroy(rl_shm *p) { (void)p; }

int __real_pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *);
int __wrap_pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *);
int __wrap_pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex)
{
    if (cond == &drained.c) {
        pthread_mutex_lock(&gate);
        waiting = true;
        pthread_cond_broadcast(&changed);
        pthread_mutex_unlock(&gate);
    }
    return __real_pthread_cond_wait(cond, mutex);
}

static void *forking(void *unused)
{
    (void)unused;
    lx_aio_fork(RL_FORK_PREPARE);
    lx_aio_fork(RL_FORK_PARENT);
    return NULL;
}

static void *submit(void *unused)
{
    (void)unused;
    lx_mutex_lock(&aio_lock);
    result = arm_poll(&ctx, &req);
    lx_mutex_unlock(&aio_lock);
    pthread_mutex_lock(&gate);
    submitted = true;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&gate);
    return NULL;
}

int main(int argc, char **argv)
{
    if (prepare_poll() || argc != 2)
        return 70;
    poll_running = true;
    if (argv[1][0] == 'e') {
        resume = true;
        poll_worker_main(poll_worker);
        submit(NULL);
        if (result == -L_EAGAIN)
            return 81;
        return result || ctx.npoll != 1 || joins != 1 || closes != 1 || starts != 1 ? 71 : 0;
    }
    pthread_t fork_thread, submit_thread;
    if (pthread_create(&fork_thread, NULL, forking, NULL))
        return 72;
    pthread_mutex_lock(&gate);
    while (!joining)
        pthread_cond_wait(&changed, &gate);
    if (pthread_create(&submit_thread, NULL, submit, NULL))
        return 73;
    while (!waiting && !submitted)
        pthread_cond_wait(&changed, &gate);
    bool parked = waiting && !submitted;
    resume = true;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&gate);
    if (pthread_join(fork_thread, NULL) || pthread_join(submit_thread, NULL))
        return 74;
    if (result == -L_EAGAIN && !parked)
        return 82;
    return result || !parked || ctx.npoll != 1 || starts != 1 ? 75 : 0;
}
