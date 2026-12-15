#include <math.h>
#include <stdint.h>
#include <errno.h>

extern double base_log2(double);
extern float base_expf(float);
extern float base_sqrtf(float);
__asm__(".symver base_sqrtf,sqrtf@GLIBC_2.2.5");
__asm__(".symver base_log2,log2@GLIBC_2.2.5\n.symver base_expf,expf@GLIBC_2.2.5");

uint64_t scalar(unsigned op, uint64_t bits, uint64_t other)
{
    union { double d; uint64_t u; } x = {.u=bits};
    union { float f; uint32_t u; } a = {.u=bits}, b = {.u=other};
    errno = 42;
    if (op == 0) x.d = base_log2(x.d);
    if (op == 1) x.d = sqrt(x.d);
    if (op == 2) a.f = base_expf(a.f);
    if (op == 3) a.f = base_sqrtf(a.f);
    if (op == 4) a.f = roundf(a.f);
    if (op == 5) a.f = fminf(a.f, b.f);
    return other == UINT64_MAX ? (unsigned)errno : op < 2 ? x.u : a.u;
}
