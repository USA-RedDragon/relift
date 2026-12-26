#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static uint8_t scratch[1 << 18];
static char lines[1 << 16];
static size_t used;

static int64_t sc_sys(uint32_t nr, const uint64_t a[6], uint64_t *r1)
{
#if defined(__x86_64__)
    uint64_t rax = 0x2000000u | nr, rdx = a[2];
    uint8_t carry;
    register uint64_t r10 __asm__("r10") = a[3];
    register uint64_t r8 __asm__("r8") = a[4];
    register uint64_t r9 __asm__("r9") = a[5];
    __asm__ volatile("syscall\n\tsetc %[c]"
                     : "+a"(rax), "+d"(rdx), [c] "=r"(carry), "+r"(r10), "+r"(r8), "+r"(r9)
                     : "D"(a[0]), "S"(a[1])
                     : "rcx", "r11", "memory", "cc");
    if (carry)
        return -(int64_t)rax;
    if (r1)
        *r1 = rdx;
    return (int64_t)rax;
#else
    register uint64_t x0 __asm__("x0") = a[0];
    register uint64_t x1 __asm__("x1") = a[1];
    register uint64_t x2 __asm__("x2") = a[2];
    register uint64_t x3 __asm__("x3") = a[3];
    register uint64_t x4 __asm__("x4") = a[4];
    register uint64_t x5 __asm__("x5") = a[5];
    register uint64_t x16 __asm__("x16") = nr;
    uint64_t carry;
    __asm__ volatile("svc #0x80\n\tcset %[c], cs"
                     : "+r"(x0), "+r"(x1), [c] "=r"(carry)
                     : "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x16)
                     : "memory", "cc");
    if (carry)
        return -(int64_t)x0;
    if (r1)
        *r1 = x1;
    return (int64_t)x0;
#endif
}

static uint64_t sc_at(size_t off) { return (uint64_t)(uintptr_t)(scratch + off); }
static void sc_put(size_t off, const void *p, size_t n) { memcpy(scratch + off, p, n); }
static void sc_get(void *p, size_t off, size_t n) { memcpy(p, scratch + off, n); }
static void sc_line(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    used += (size_t)vsnprintf(lines + used, sizeof lines - used, fmt, ap);
    va_end(ap);
    lines[used++] = '\n';
    lines[used] = 0;
}

static void sc_mkdir(const char *p) { mkdir(p, 0755); }
static void sc_symlink(const char *t, const char *p) { symlink(t, p); }

#include "../../guests/macos/tests/sys_a_cases.h"

static void emit(const char *name)
{
    printf("static const char sc_expect_%s[] =\n", name);
    const char *p = lines;
    while (*p) {
        const char *e = strchr(p, '\n');
        printf("    \"%.*s\\n\"\n", (int)(e - p), p);
        p = e + 1;
    }
    printf("    \"\";\n");
}

int main(int argc, char **argv)
{
    const char *root = argc > 1 ? argv[1] : ".";
    printf("/** @file sys_a_expect.h\n * @brief What sys_a_cases.h prints run natively on the Mac: runtime/tools/macos/sysa_oracle.c "
           "on an Apple M2, macOS 26.4.1 (25E253). Regenerate with that program; never edit by hand. */\n");
    for (size_t i = 0; i < sizeof sc_cases / sizeof sc_cases[0]; i++) {
        bool want = argc <= 2;
        for (int k = 2; k < argc; k++)
            want = want || strcmp(argv[k], sc_cases[i].name) == 0;
        if (!want)
            continue;
        char dir[1024];
        snprintf(dir, sizeof dir, "%s/sc-%s-XXXXXX", root, sc_cases[i].name);
        if (!mkdtemp(dir) || chdir(dir) != 0)
            return 1;
        umask(022);
        for (int fd = 3; fd < 10240; fd++)
            close(fd);
        used = 0;
        lines[0] = 0;
        memset(scratch, 0, sizeof scratch);
        sc_cases[i].fn();
        emit(sc_cases[i].name);
        fflush(stdout);
        if (chdir(root) != 0)
            return 1;
        char cmd[1100];
        snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
        if (system(cmd) != 0)
            return 1;
    }
    return 0;
}
