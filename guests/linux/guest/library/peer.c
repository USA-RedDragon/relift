#include <stdint.h>

typedef uint64_t word;
word blend(word a, word b, word c, word d, word e, word f, word g, word h)
{
    return a + 3*b + 5*c + 7*d + 11*e + 13*f + 17*g + 19*h;
}
