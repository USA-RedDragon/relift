/* Floating point through the C runtime, varargs with doubles, FP arguments. */
#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

static double sum_va(int n, ...)
{
    va_list ap;
    va_start(ap, n);
    double s = 0;
    for (int i = 0; i < n; i++)
        s += va_arg(ap, double);
    va_end(ap);
    return s;
}

static float mix(float a, double b, int c, float d, double e, float f)
{
    return (float)(a * b + c - d * e + f);
}

typedef double (*unary)(double);

int main(void)
{
    printf("%.17g %.17g\n", sum_va(4, 1.5, 2.25, -3.125, 1e-3), sqrt(2.0));
    printf("%.9g\n", mix(1.5f, 2.5, 3, 4.25f, 0.125, -7.5f));
    unary fns[] = { sin, cos, exp, log, tan, atan };
    for (int i = 0; i < 6; i++)
        printf("f%d %.15g\n", i, fns[i](0.75));
    printf("%.17g %.17g\n", strtod("3.14159265358979323846", NULL), strtod("1e-310", NULL));
    printf("%.6e %a\n", DBL_MAX / 3, 0.1);
    printf("%d %d %d\n", (int)floor(-2.5), (int)ceil(-2.5), (int)lround(2.5));
    float fl = 1.0f;
    for (int i = 0; i < 20; i++)
        fl = fl * 1.1f + 0.3f;
    printf("%.9g %g %g\n", fl, fmod(17.5, 4.25), pow(2.0, 0.5));
    return 0;
}
