/* clone with a child stack and TLS: threads, a mutex, a condition variable, thread ids, futex wakeups. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>

enum { N = 6, ITER = 20000 };

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static long total;
static int ready, tids_distinct = 1;
static long tids[N];
static __thread long mine = 1;

static void *body(void *arg)
{
    long id = (long)(intptr_t)arg;
    mine = id * 1000;
    for (int i = 0; i < ITER; i++) {
        pthread_mutex_lock(&mu);
        total++;
        pthread_mutex_unlock(&mu);
    }
    tids[id] = syscall(SYS_gettid);
    pthread_mutex_lock(&mu);
    ready++;
    pthread_cond_broadcast(&cv);
    while (ready < N)
        pthread_cond_wait(&cv, &mu);
    pthread_mutex_unlock(&mu);
    return (void *)(intptr_t)(mine + id);
}

int main(void)
{
    pthread_t t[N];
    for (long i = 0; i < N; i++)
        pthread_create(&t[i], NULL, body, (void *)(intptr_t)i);
    long sum = 0;
    for (int i = 0; i < N; i++) {
        void *r;
        pthread_join(t[i], &r);
        sum += (long)r;
    }
    for (int i = 0; i < N; i++)
        for (int j = i + 1; j < N; j++)
            if (tids[i] == tids[j] || tids[i] == getpid())
                tids_distinct = 0;
    printf("total %ld sum %ld tids distinct %d main mine %ld\n", total, sum, tids_distinct, mine);
    return 0;
}
