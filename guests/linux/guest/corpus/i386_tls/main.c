/* A second TLS descriptor through set_thread_area and %gs, and per-thread __thread data. */
#define _GNU_SOURCE
#include <asm/ldt.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

static __thread int counter = 7;
static __thread char tag[8] = "main";

static void *worker(void *arg)
{
    int id = (int)(intptr_t)arg;
    counter += id * 100;
    snprintf(tag, sizeof tag, "t%d", id);
    for (int i = 0; i < 3; i++)
        counter++;
    return (void *)(intptr_t)(counter * 1000 + (tag[0] == 't' && tag[1] == '0' + id ? 1 : 0));
}

int main(void)
{
    uint32_t block[4] = { 0x11111111u, 0x22222222u, 0, 0 };
    struct user_desc d;
    memset(&d, 0, sizeof d);
    d.entry_number = -1;
    d.base_addr = (unsigned long)block;
    d.limit = 0xfffff;
    d.seg_32bit = 1;
    d.limit_in_pages = 1;
    d.useable = 1;
    long r = syscall(SYS_set_thread_area, &d);
    printf("set_thread_area: %ld entry in range %d\n", r, d.entry_number >= 6 && d.entry_number <= 14);
    unsigned short old, sel = (unsigned short)(d.entry_number * 8 + 3);
    uint32_t a, b;
    __asm__ volatile("movw %%gs, %0" : "=r"(old));
    __asm__ volatile("movw %0, %%gs\n\tmovl %%gs:0, %1\n\tmovl %%gs:4, %2\n\tmovl $0x33445566, %%gs:8\n\tmovw %3, %%gs"
                     : "+r"(sel), "=&r"(a), "=&r"(b)
                     : "r"(old)
                     : "memory");
    printf("gs:0 %08x gs:4 %08x block[2] %08x\n", a, b, block[2]);
    struct user_desc g;
    memset(&g, 0, sizeof g);
    g.entry_number = d.entry_number;
    r = syscall(SYS_get_thread_area, &g);
    printf("get_thread_area: %ld base matches %d\n", r, g.base_addr == (unsigned long)block);
    pthread_t t[3];
    for (long i = 0; i < 3; i++)
        pthread_create(&t[i], NULL, worker, (void *)(i + 1));
    long total = 0;
    for (int i = 0; i < 3; i++) {
        void *rv;
        pthread_join(t[i], &rv);
        printf("worker %d returned %ld\n", i + 1, (long)rv);
        total += (long)rv;
    }
    printf("main: counter %d tag %s total %ld\n", counter, tag, total);
    return 0;
}
