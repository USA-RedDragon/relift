/* The fifth test DOL: two libogc threads that take turns through two
 * semaphores, each printing its turn, so every line is a thread switch
 * (a voluntary one: LWP_SemWait blocks, LWP_SemPost wakes the other).
 * main waits for the second thread to end, prints a count and stops in
 * `b .`. Built by build.sh against libogc. */

#include <gccore.h>
#include <stdio.h>

#define TURNS 200

static sem_t ping, pong;
static lwp_t other;
static volatile u32 sum;

static void *pong_main(void *arg)
{
	int i;
	(void)arg;
	for (i = 0; i < TURNS; i++) {
		LWP_SemWait(pong);
		sum += 2;
		if (i % 50 == 0)
			printf("pong %d\n", i);
		LWP_SemPost(ping);
	}
	return NULL;
}

int main(void)
{
	int i;
	SYS_STDIO_Report(true);
	printf("relift gc ping-pong\n");
	LWP_SemInit(&ping, 0, 1);
	LWP_SemInit(&pong, 0, 1);
	LWP_CreateThread(&other, pong_main, NULL, NULL, 16 * 1024, 64);
	for (i = 0; i < TURNS; i++) {
		sum += 1;
		if (i % 50 == 0)
			printf("ping %d\n", i);
		LWP_SemPost(pong);
		LWP_SemWait(ping);
	}
	LWP_JoinThread(other, NULL);
	printf("sum %u\n", (unsigned)sum);
	printf("the end\n");
	for (;;)
		__asm__ volatile("b .");
}
