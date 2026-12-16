#include <pthread.h>
static int value;
static void *increment(void *p)
{
    value++;
    return p;
}
int main(void)
{
    pthread_t t;
    if (pthread_create(&t, 0, increment, 0))
        return 1;
    if (pthread_join(t, 0))
        return 2;
    return value == 1 ? 39 : 3;
}