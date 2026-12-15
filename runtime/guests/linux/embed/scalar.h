#include <math.h>
#include <errno.h>

/* Old glibc symbols differ in rounding and domain NaN signs. */
#if defined(__GLIBC__) && defined(__x86_64__)
extern double sysv_base_log2(double);
extern float sysv_base_expf(float);
extern float sysv_base_sqrtf(float);
__asm__(".symver sysv_base_log2,log2@GLIBC_2.2.5\n"
        ".symver sysv_base_expf,expf@GLIBC_2.2.5\n"
        ".symver sysv_base_sqrtf,sqrtf@GLIBC_2.2.5");
#else
#define sysv_base_log2 log2
#define sysv_base_expf expf
#define sysv_base_sqrtf sqrtf
#endif

static void sysv_math_done(rl_ctx *c, uint8_t *mem, int saved, uint64_t result)
{
    if (errno == EDOM || errno == ERANGE)
        rl_st32(mem, c->thread->tp + TLS_STRIDE - 4, errno == EDOM ? 33 : 34);
    errno = saved;
    c->xmm[0] = result;
}

static void sysv_unary64(rl_ctx *c, uint8_t *mem, double (*fn)(double))
{
    uint64_t bits = c->xmm[0];
    double x;
    memcpy(&x, &bits, sizeof x);
    int saved = errno;
    errno = 0;
    double result = fn(x);
    sysv_math_done(c, mem, saved, bits64(result));
}

static float sysv_float_arg(uint32_t bits)
{
    float x;
    memcpy(&x, &bits, sizeof x);
    return x;
}

static void sysv_unary32(rl_ctx *c, uint8_t *mem, float (*fn)(float))
{
    int saved = errno;
    errno = 0;
    float result = fn(sysv_float_arg(c->xmm[0]));
    sysv_math_done(c, mem, saved, bits32(result));
}

static void sysv_fminf(rl_ctx *c, uint8_t *mem)
{
    int saved = errno;
    errno = 0;
    float result = fminf(sysv_float_arg(c->xmm[0]), sysv_float_arg(c->xmm[1]));
    sysv_math_done(c, mem, saved, bits32(result));
}

static void sysv_log2(rl_ctx *c, uint8_t *mem) { sysv_unary64(c, mem, sysv_base_log2); }
static void sysv_sqrt(rl_ctx *c, uint8_t *mem) { sysv_unary64(c, mem, sqrt); }
static void sysv_sqrtf(rl_ctx *c, uint8_t *mem) { sysv_unary32(c, mem, sysv_base_sqrtf); }
static void sysv_expf(rl_ctx *c, uint8_t *mem) { sysv_unary32(c, mem, sysv_base_expf); }
static void sysv_roundf(rl_ctx *c, uint8_t *mem) { sysv_unary32(c, mem, roundf); }
