/* Thread-specific values: each thread has its own slot set (OSSetThreadSpecific
 * / OSGetThreadSpecific), starting at zero. wut's toolchain cannot emit
 * `__thread` variables (elf2rpl refuses the TPREL/DTPREL relocations), so
 * this is the thread-local storage a wut program can use. */
#include <coreinit/core.h>
#include <coreinit/debug.h>
#include <coreinit/thread.h>
#include <stdint.h>

static OSThread g_thread[3];
static uint8_t g_stack[3][0x4000] __attribute__((aligned(16)));

static int worker(int n, void *argv)
{
    OSReport("worker %d start: %d %d\n", n, (int)(intptr_t)OSGetThreadSpecific(0), (int)(intptr_t)OSGetThreadSpecific(3));
    OSSetThreadSpecific(0, (void *)(intptr_t)(100 + n));
    OSSetThreadSpecific(3, (void *)(intptr_t)(200 + n));
    OSYieldThread();
    OSReport("worker %d end: %d %d\n", n, (int)(intptr_t)OSGetThreadSpecific(0), (int)(intptr_t)OSGetThreadSpecific(3));
    return 0;
}

int main(void)
{
    OSSetThreadSpecific(0, (void *)(intptr_t)7);
    for (int c = 0; c < 3; c++) {
        OSCreateThread(&g_thread[c], worker, c, NULL, g_stack[c] + 0x4000, 0x4000, 10, (OSThreadAttributes)(1 << c));
        OSResumeThread(&g_thread[c]);
        OSJoinThread(&g_thread[c], NULL);
    }
    OSReport("main: %d %d\n", (int)(intptr_t)OSGetThreadSpecific(0), (int)(intptr_t)OSGetThreadSpecific(3));
    return 0;
}
