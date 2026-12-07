/* The output side of the PS3 end-to-end program: the sample's printf goes
   to a buffer (-Dprintf=rl_printf), and main writes the buffer to
   /dev_hdd0/tmp/<name>.txt, so the console's run leaves a file to copy
   (the console's tty is not captured) and the host run produces the same
   bytes through the same syscalls. */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define OUT_MAX 16384

static char out[OUT_MAX];
static unsigned out_len;

int rl_printf(const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(out + out_len, OUT_MAX - out_len, fmt, ap);
    va_end(ap);
    if (n > 0)
        out_len += (unsigned)n < OUT_MAX - out_len ? (unsigned)n : OUT_MAX - out_len - 1;
    return n;
}

extern int sample_main(int argc, char **argv);

int main(int argc, char **argv)
{
    int r = sample_main(argc, argv);
    FILE *f = fopen(OUT_PATH, "wb");

    if (f) {
        fwrite(out, 1, out_len, f);
        fclose(f);
    }
    return r;
}
