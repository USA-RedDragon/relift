/* Threads on all three cores: creation with an affinity, join results, a
 * message-queue chain across the cores, a mutex-protected counter, suspend
 * and resume, priorities. Every line is ordered by the program itself, so
 * the log is the same on every run and every emulator. */
#include <coreinit/core.h>
#include <coreinit/debug.h>
#include <coreinit/messagequeue.h>
#include <coreinit/mutex.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <stdint.h>

#define STACK 0x4000
static OSThread g_thread[3];
static uint8_t g_stack[3][STACK] __attribute__((aligned(16)));
static OSMessageQueue g_q[4];
static OSMessage g_msg[4][4];
static OSMutex g_mutex;
static int g_counter;

static int report_core(int n, void *argv)
{
    OSReport("thread %d: core %d, priority %d, affinity %x\n", n, OSGetCoreId(),
             OSGetThreadPriority(OSGetCurrentThread()), OSGetThreadAffinity(OSGetCurrentThread()));
    return n * 10 + OSGetCoreId();
}

static int chain(int n, void *argv)
{
    OSMessage m;
    OSReceiveMessage(&g_q[n], &m, OS_MESSAGE_FLAGS_BLOCKING);
    OSReport("chain %d on core %d got %d\n", n, OSGetCoreId(), (int)m.args[0]);
    m.args[0] += 100;
    OSSendMessage(&g_q[n + 1], &m, OS_MESSAGE_FLAGS_BLOCKING);
    return 0;
}

static int count(int n, void *argv)
{
    for (int i = 0; i < 1000; i++) {
        OSLockMutex(&g_mutex);
        int v = g_counter;
        OSYieldThread();
        g_counter = v + 1;
        OSUnlockMutex(&g_mutex);
    }
    return 0;
}

static volatile int g_ran;
static int sleeper(int n, void *argv)
{
    g_ran = 1;
    return 7;
}

int main(void)
{
    OSReport("main: core %d of %d\n", OSGetCoreId(), OSGetCoreCount());
    for (int c = 0; c < 3; c++) {
        OSCreateThread(&g_thread[c], report_core, c, NULL, g_stack[c] + STACK, STACK, 10 + c,
                       (OSThreadAttributes)(1 << c));
        OSResumeThread(&g_thread[c]);
        int result = -1;
        BOOL joined = OSJoinThread(&g_thread[c], &result);
        OSReport("joined %d: %d result %d\n", c, joined, result);
    }

    for (int i = 0; i < 4; i++)
        OSInitMessageQueue(&g_q[i], g_msg[i], 4);
    for (int c = 0; c < 3; c++) {
        OSCreateThread(&g_thread[c], chain, c, NULL, g_stack[c] + STACK, STACK, 10,
                       (OSThreadAttributes)(1 << c));
        OSResumeThread(&g_thread[c]);
    }
    OSMessage m = {0};
    m.args[0] = 1;
    OSSendMessage(&g_q[0], &m, OS_MESSAGE_FLAGS_BLOCKING);
    OSReceiveMessage(&g_q[3], &m, OS_MESSAGE_FLAGS_BLOCKING);
    OSReport("chain result %d\n", (int)m.args[0]);
    for (int c = 0; c < 3; c++)
        OSJoinThread(&g_thread[c], NULL);

    OSInitMutex(&g_mutex);
    for (int c = 0; c < 3; c++) {
        OSCreateThread(&g_thread[c], count, c, NULL, g_stack[c] + STACK, STACK, 10,
                       (OSThreadAttributes)(1 << c));
        OSResumeThread(&g_thread[c]);
    }
    for (int c = 0; c < 3; c++)
        OSJoinThread(&g_thread[c], NULL);
    OSReport("counter %d\n", g_counter);

    OSCreateThread(&g_thread[0], sleeper, 0, NULL, g_stack[0] + STACK, STACK, 5,
                   (OSThreadAttributes)OS_THREAD_ATTRIB_AFFINITY_CPU2);
    OSReport("created: suspended %d, ran %d\n", OSIsThreadSuspended(&g_thread[0]), g_ran);
    OSSleepTicks(OSMillisecondsToTicks(20));
    OSReport("after sleep: suspended %d, ran %d\n", OSIsThreadSuspended(&g_thread[0]), g_ran);
    OSResumeThread(&g_thread[0]);
    int r = 0;
    OSJoinThread(&g_thread[0], &r);
    OSReport("resumed: ran %d, result %d\n", g_ran, r);
    OSSetThreadPriority(OSGetCurrentThread(), 12);
    OSReport("priority now %d\n", OSGetThreadPriority(OSGetCurrentThread()));
    return 0;
}
