/* Code written at run time: functions assembled into executable memory,
 * called, rewritten and called again, through mprotect, through a mapping
 * that is writable and executable at once, and through read(2) into code. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define RET 0xd65f03c0u

typedef int (*fn1)(int);
typedef int (*fn_cb)(int, int (*)(int));

static uint32_t add_w0(unsigned imm) { return 0x11000000u | (imm & 0xfffu) << 10; }

static void flush(void *p, size_t n) { __builtin___clear_cache((char *)p, (char *)p + n); }

static void put(uint32_t *at, const uint32_t *code, size_t n)
{
    memcpy(at, code, n * 4);
    flush(at, n * 4);
}

static int triple(int x) { return 3 * x; }

int main(void)
{
    long page = sysconf(_SC_PAGESIZE);
    uint32_t *a = mmap(NULL, (size_t)page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (a == MAP_FAILED)
        return 1;
    uint32_t add5[] = { add_w0(5), RET };
    put(a, add5, 2);
    mprotect(a, (size_t)page, PROT_READ | PROT_EXEC);
    printf("add5(10) = %d\n", ((fn1)(void *)a)(10));

    mprotect(a, (size_t)page, PROT_READ | PROT_WRITE);
    uint32_t add7[] = { add_w0(7), RET };
    put(a, add7, 2);
    mprotect(a, (size_t)page, PROT_READ | PROT_EXEC);
    printf("add7(10) = %d\n", ((fn1)(void *)a)(10));

    uint32_t *w = mmap(NULL, (size_t)page, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (w == MAP_FAILED)
        return 2;
    /* sum(n): w1 = 0; do { w1 += w0; } while (--w0); return w1 */
    uint32_t sum[] = { 0x52800001u, 0x0b000021u, 0x71000400u, 0x54ffffc1u, 0x2a0103e0u, RET };
    put(w, sum, 6);
    int total = 0;
    for (int i = 1; i <= 100; i++)
        total += ((fn1)(void *)w)(i);
    printf("sum of sums 1..100 = %d\n", total);
    for (unsigned k = 1; k <= 3; k++) {
        uint32_t addk[] = { add_w0(k * 100), RET };
        put(w + 64, addk, 2);
        printf("rewritten in place %u: %d\n", k, ((fn1)(void *)(w + 64))(1));
    }

    /* x16 = x1; br x16: a tail call from written code into lifted code. */
    uint32_t tail[] = { 0xaa0103f0u, 0xd61f0200u };
    put(w + 128, tail, 2);
    printf("tail(20, triple) = %d\n", ((fn_cb)(void *)(w + 128))(20, triple));

    const char *dir = getenv("TMPDIR");
    char path[256];
    snprintf(path, sizeof path, "%s/jit_code.bin", dir ? dir : ".");
    uint32_t add9[] = { add_w0(9), RET };
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || write(fd, add9, sizeof add9) != (ssize_t)sizeof add9)
        return 3;
    lseek(fd, 0, SEEK_SET);
    if (read(fd, w, sizeof add9) != (ssize_t)sizeof add9)
        return 4;
    close(fd);
    unlink(path);
    flush(w, sizeof add9);
    printf("read(2) code add9(1) = %d\n", ((fn1)(void *)w)(1));

    munmap(w, (size_t)page);
    munmap(a, (size_t)page);
    return 0;
}
