#include <stdio.h>

int main(int argc, char **argv)
{
    (void)argv;
    printf("hello from a Mac program, argc=%d\n", argc);
    fputs("to stderr\n", stderr);
    return 3;
}
