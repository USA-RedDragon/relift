/*
 * What SIDT and RDTSCP give an x86_64 process on the Mac (under Rosetta): libsystem_malloc reads its CPU number from
 * the IDT limit's low 12 bits (xnu keeps one IDT limit per CPU), and RDTSCP's TSC_AUX carries the same number. For the
 * x86_64 macOS layer's answer:
 *
 *     clang -arch x86_64 -O1 -o cpunum cpunum.c && ./cpunum
 */
#include <stdint.h>
#include <stdio.h>

int main(void)
{
    struct __attribute__((packed)) {
        uint16_t limit;
        uint64_t base;
    } d;
    for (int i = 0; i < 4; i++) {
        __asm__ volatile("sidt %0" : "=m"(d));
        unsigned lo, aux, hi;
        __asm__ volatile("rdtscp" : "=a"(lo), "=c"(aux), "=d"(hi));
        printf("sidt limit 0x%04x base 0x%016llx  rdtscp aux 0x%x\n", d.limit, (unsigned long long)d.base, aux);
    }
    return 0;
}
