/*
 * What an x86_64 process sees at start on an Apple-silicon Mac (under Rosetta), for the x86_64 macOS layer: the apple
 * strings, the commpage (0x7fffffe00000, 4 KiB, hex rows of 32 bytes), the main thread's stack bounds and gs base, and
 * the page, cache line and CPU count answers. Build and run on the Mac:
 *
 *     clang -arch x86_64 -O1 -o x86cap x86cap.c && ./x86cap > x86cap.txt
 */
#include <mach/mach.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv, char **envp, char **apple)
{
    (void)argc;
    (void)argv;
    (void)envp;
    for (int i = 0; apple[i]; i++) {
        const char *s = apple[i];
        /* Random per run; the layer makes its own. */
        if (!strncmp(s, "stack_guard=", 12) || !strncmp(s, "malloc_entropy=", 15) || !strncmp(s, "ptr_munge=", 10) ||
            !strncmp(s, "executable_cdhash=", 18) || !strncmp(s, "executable_boothash=", 20) ||
            !strncmp(s, "th_port=", 8) || !strncmp(s, "main_stack=", 11))
            printf("apple %.*s<varies>\n", (int)(strchr(s, '=') - s + 1), s);
        else
            printf("apple %s\n", s);
    }
    const volatile uint8_t *cp = (const volatile uint8_t *)0x7fffffe00000ull;
    for (int o = 0; o < 4096; o += 32) {
        int any = 0;
        for (int j = 0; j < 32; j++)
            any |= cp[o + j];
        if (!any)
            continue;
        printf("commpage %03x:", o);
        for (int j = 0; j < 32; j++)
            printf(" %02x", cp[o + j]);
        printf("\n");
    }
    pthread_t self = pthread_self();
    printf("stack addr %p size 0x%zx\n", pthread_get_stackaddr_np(self), pthread_get_stacksize_np(self));
    uint64_t gs;
    __asm__ volatile("movq %%gs:0, %0" : "=r"(gs));
    printf("gs:0 %p self %p\n", (void *)gs, (void *)self);
    printf("vm_page_size 0x%lx\n", (unsigned long)vm_page_size);
    printf("main %p\n", (void *)main);
    return 0;
}
