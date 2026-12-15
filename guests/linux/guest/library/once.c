#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <errno.h>

static pthread_once_t once = PTHREAD_ONCE_INIT;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t count;
static void init(void) { ++count; }

uint64_t exercise(uint64_t reset)
{
    if (pthread_once(&once, init) || pthread_mutex_lock(&lock))
        return 1;
    const char *p = getenv("TEST");
    if (!p || p[0] != 'A' || p[1] != 'B' || p[2] || getenv("TEST_OTHER") || getenv("PATH"))
        return 2;
    if (!pthread_self() || pthread_mutex_unlock(&lock))
        return 3;
    if (reset)
        errno = 12;
    return count * 100 + errno;
}
