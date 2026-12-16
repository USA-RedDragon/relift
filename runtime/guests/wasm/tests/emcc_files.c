#include "emcc_file.h"
#include <stdlib.h>
int main(int argc, char **argv)
{
    if (getenv("PATH"))
        return 10;
    if (argc != 2)
        return 11;
    FILE *in = open_preopened(argv[1], 0);
    if (!in)
        return 12;
    unsigned long count = 0;
    int ch;
    while ((ch = fgetc(in)) != EOF)
        count += ch == '\n';
    if (ferror(in) || fclose(in))
        return 13;
    const char *out = getenv("OUTPUT");
    FILE *f = out ? open_preopened(out, 1) : stdout;
    if (!f)
        return 14;
    fprintf(f, "%lu %s\n", count, argv[1]);
    return fclose(f) ? 15 : 37;
}
