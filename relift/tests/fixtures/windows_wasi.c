#include <stdio.h>
#include <wasi/api.h>

int main(void) {
    unsigned char byte;
    if (__wasi_random_get(&byte, sizeof byte) != 0) return 1;
    if (puts("Windows WASI bridge ready") == EOF) return 2;
    return 23;
}
