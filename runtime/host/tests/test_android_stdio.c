#include "../android_sdl3.c"

#include <errno.h>
#include <semaphore.h>
#include <sys/stat.h>

static const char *mode;
static int diag, input_fd;
static sem_t ready, seen, stopped;
static void *(*reader)(void *);
static void *reader_arg;
static unsigned finish_hooks;

#define REQUIRE(x) do { if (!(x)) { dprintf(diag, "%s: %s\n", mode, #x); _Exit(1); } } while (0)

static void *run_reader(void *arg)
{
    (void)arg;
    void *result = reader(reader_arg);
    sem_post(&stopped);
    return result;
}

int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
    if (!strcmp(mode, "thread"))
        return EAGAIN;
    reader = fn;
    reader_arg = arg;
    return __real_pthread_create(t, attr, run_reader, NULL);
}

int __real_dup2(int, int);
int __wrap_dup2(int from, int to)
{
    if (to == STDERR_FILENO && !strcmp(mode, "dup2")) {
        errno = EIO;
        return -1;
    }
    return __real_dup2(from, to);
}

ssize_t __real_read(int, void *, size_t);
ssize_t __wrap_read(int fd, void *buf, size_t size)
{
    if (input_fd < 0) {
        input_fd = fd;
        if (!strcmp(mode, "eof") || !strcmp(mode, "eio")) {
            REQUIRE(sem_wait(&ready) == 0);
            errno = EIO;
            return !strcmp(mode, "eof") ? 0 : -1;
        }
        if (!strcmp(mode, "eintr")) {
            errno = EINTR;
            return -1;
        }
    }
    return __real_read(fd, buf, size);
}

bool rl_at_runtime_finish(void (*fn)(void)) { (void)fn; finish_hooks++; return true; }
void rl_set_asset_loader(rl_asset_loader fn) { (void)fn; }
void rl_hostlib_on_gpu_driver_failed(void (*fn)(const char *)) { (void)fn; }
void rl_hostlib_on_gpu_driver_loaded(void (*fn)(const char *)) { (void)fn; }
void rl_hostlib_set_driver_choice(bool offered) { (void)offered; }
void rl_report_set_dir(const char *dir) { (void)dir; }

void *SDL_GetAndroidJNIEnv(void) { return NULL; }
void *SDL_GetAndroidActivity(void) { return NULL; }
const char *SDL_GetAndroidInternalStoragePath(void) { return NULL; }
void *SDL_LoadFile(const char *name, size_t *size) { (void)name; (void)size; return NULL; }
void SDL_free(void *mem) { free(mem); }
int __android_log_write(int prio, const char *tag, const char *text)
{
    (void)prio;
    (void)tag;
    if (!strcmp(text, "test line"))
        sem_post(&seen);
    return 0;
}

static bool unchanged(int fd, const struct stat *old)
{
    struct stat now;
    return fstat(fd, &now) == 0 && old->st_dev == now.st_dev && old->st_ino == now.st_ino;
}

static bool reached(sem_t *sem)
{
    struct timespec deadline;
    REQUIRE(clock_gettime(CLOCK_REALTIME, &deadline) == 0);
    deadline.tv_sec += 2;
    return sem_timedwait(sem, &deadline) == 0;
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    mode = argv[1];
    diag = dup(STDERR_FILENO);
    if (diag < 0)
        return 2;
    input_fd = -1;
    struct stat out, err;
    REQUIRE(fstat(STDOUT_FILENO, &out) == 0 && fstat(STDERR_FILENO, &err) == 0);
    REQUIRE(fcntl(STDERR_FILENO, F_SETFD, FD_CLOEXEC) == 0);
    REQUIRE(sem_init(&ready, 0, 0) == 0 && sem_init(&seen, 0, 0) == 0 && sem_init(&stopped, 0, 0) == 0);
    alarm(5);
    init_once();
    if (!strcmp(mode, "eintr") || !strcmp(mode, "normal")) {
        REQUIRE(finish_hooks == 1);
        REQUIRE(fputs("test line\n", stdout) >= 0);
        REQUIRE(reached(&seen));
    } else {
        bool exited = !strcmp(mode, "eio") || !strcmp(mode, "eof");
        if (exited) {
            REQUIRE(sem_post(&ready) == 0);
            REQUIRE(reached(&stopped));
        }
        REQUIRE(unchanged(STDOUT_FILENO, &out));
        REQUIRE(unchanged(STDERR_FILENO, &err));
        REQUIRE(fcntl(STDERR_FILENO, F_GETFD) == FD_CLOEXEC);
        REQUIRE(finish_hooks == (unsigned)exited);
        if (input_fd >= 0)
            REQUIRE(fcntl(input_fd, F_GETFD) == -1 && errno == EBADF);
    }
    dprintf(diag, "%s: pass\n", mode);
    return 0;
}
