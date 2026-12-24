/**
 * @file hello.c
 * @brief relift's PSP hello fixture (MIT, part of relift): registers an exit
 * callback, prints a greeting and the first Fibonacci numbers through
 * sceIoWrite on the firmware's stdout, and exits with status 7.
 */
#include <pspiofilemgr.h>
#include <pspkernel.h>
#include <pspstdio.h>

PSP_MODULE_INFO("relift_hello", 0, 1, 0);

int sceKernelExitGameWithStatus(int status);

static int exit_callback(int arg1, int arg2, void *common)
{
    (void)arg1;
    (void)arg2;
    (void)common;
    sceKernelExitGame();
    return 0;
}

static unsigned put_dec(char *out, unsigned v)
{
    char tmp[10];
    unsigned n = 0, k = 0;
    do {
        tmp[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v);
    while (n)
        out[k++] = tmp[--n];
    return k;
}

static unsigned fib(unsigned n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

int module_start(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    int cb = sceKernelCreateCallback("Exit Callback", exit_callback, NULL);
    sceKernelRegisterExitCallback(cb);
    SceUID out = sceKernelStdout();
    static const char hello[] = "Hello from relift on the PSP\n";
    sceIoWrite(out, hello, sizeof hello - 1);
    char line[64];
    for (unsigned i = 0; i <= 10; i++) {
        static const char head[] = "fib(";
        unsigned k = 0;
        for (unsigned j = 0; j < sizeof head - 1; j++)
            line[k++] = head[j];
        k += put_dec(line + k, i);
        line[k++] = ')';
        line[k++] = ' ';
        line[k++] = '=';
        line[k++] = ' ';
        k += put_dec(line + k, fib(i));
        line[k++] = '\n';
        sceIoWrite(out, line, k);
    }
    sceKernelExitGameWithStatus(7);
    return 0;
}
