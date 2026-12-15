#include <stdint.h>

typedef uint64_t word;
extern word blend(word, word, word, word, word, word, word, word);
static word bias;
static volatile unsigned char arena[(129u << 20) + 1];

__attribute__((constructor)) static void start(void)
{
    bias = blend(1, 2, 3, 4, 5, 6, 7, 8);
}

word forward(word (*fn)(word,word,word,word,word,word,word,word,word,word,word,word))
{
    return fn(1,2,3,4,5,6,7,8,9,10,11,12);
}

word indirect(word (*fn)(word, word, word, word, word, word, word, word))
{
    return fn(1,2,3,4,5,6,7,8);
}

word wide(word a, word b, word c, word d, word e, word f, word g, word h,
          word i, word j, word k, word l)
{
    return a + f + 3*g + 5*h + 7*i + 11*j + 13*k + 17*l;
}

word compute(word a, word b, word c, word d, word e, word f, word g, word h)
{
    arena[sizeof arena - 1] = (unsigned char)a;
    return bias + blend(h, g, f, e, d, c, b, arena[sizeof arena - 1]);
}