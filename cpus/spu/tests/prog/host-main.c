/* The host side of build.sh: runs kat.c's main (renamed kat_main) and
   prints its results, one hex word per line. */
#include <stdint.h>
#include <stdio.h>

extern volatile uint32_t out[32];
int kat_main(void);

int main(void)
{
    kat_main();
    for (int i = 0; i < 21; i++)
        printf("%08x\n", out[i]);
    return 0;
}
