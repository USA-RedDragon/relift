/* The SPU end-to-end program: integer work a compiler turns into the
   classes the model has so far (loads and stores of words, halfwords and
   bytes inside quadwords, the immediates, add, subtract, multiply, logic,
   shifts and rotates, compares and branches, calls and recursion).

   Built for the SPU by build.sh and for the host by the same build.sh,
   which prints the host's results as the expected output: the same C
   compiled twice, since no SPU hardware is at hand. No floating point,
   no division (libgcc's), no type punning: both builds give the same
   words. */

#include <stdint.h>

#define N 32

/* The results, at a fixed local store address on the SPU (build.sh). */
#ifdef __SPU__
__attribute__((section(".out")))
#endif
volatile uint32_t out[N];

static uint32_t mix(uint32_t x, uint32_t y)
{
    x ^= y << 7;
    x += (x >> 3) | (y << 29);
    return x * 0x9E3779B1u + (y >> 11);
}

__attribute__((noinline)) static uint32_t fib(uint32_t n)
{
    return n < 2 ? n : fib(n - 1) + fib(n - 2);
}

__attribute__((noinline)) static int32_t sum_bytes(const int8_t *p, int n)
{
    int32_t s = 0;
    for (int i = 0; i < n; i++)
        s += p[i];
    return s;
}

__attribute__((noinline)) static uint32_t popcount(uint32_t x)
{
    uint32_t c = 0;
    while (x) {
        x &= x - 1;
        c++;
    }
    return c;
}

__attribute__((noinline)) static uint32_t rotl(uint32_t x, uint32_t s)
{
    s &= 31;
    return s ? (x << s) | (x >> (32 - s)) : x;
}

static int8_t bytes[37];
static uint16_t halves[19];
static uint32_t words[13];

int main(void)
{
    uint32_t h = 0x12345678u;
    for (int i = 0; i < 37; i++) {
        h = mix(h, (uint32_t)i);
        bytes[i] = (int8_t)(h >> 13);
    }
    for (int i = 0; i < 19; i++) {
        h = mix(h, (uint32_t)i * 3u);
        halves[i] = (uint16_t)(h >> 7);
    }
    for (int i = 0; i < 13; i++)
        words[i] = mix((uint32_t)i, h);

    out[0] = h;
    out[1] = (uint32_t)sum_bytes(bytes, 37);
    out[2] = (uint32_t)sum_bytes(bytes + 5, 11);
    uint32_t hs = 0;
    for (int i = 0; i < 19; i++)
        hs = hs * 31u + halves[i];
    out[3] = hs;
    uint32_t mx = 0, mn = 0xFFFFFFFFu;
    int32_t smx = INT32_MIN;
    for (int i = 0; i < 13; i++) {
        if (words[i] > mx) mx = words[i];
        if (words[i] < mn) mn = words[i];
        if ((int32_t)words[i] > smx) smx = (int32_t)words[i];
    }
    out[4] = mx;
    out[5] = mn;
    out[6] = (uint32_t)smx;
    out[7] = fib(17);
    out[8] = popcount(h) + 100u * popcount(~h);
    out[9] = rotl(h, 5) ^ rotl(h, 27) ^ rotl(h, (uint32_t)bytes[3]);
    out[10] = (uint32_t)((int32_t)h >> 9);
    out[11] = (uint32_t)(int16_t)halves[4] * (uint32_t)(int16_t)halves[9];
    out[12] = (uint32_t)((uint64_t)words[2] * words[7] >> 32);
    out[13] = (uint32_t)((uint64_t)words[2] * words[7]);
    uint64_t d = ((uint64_t)words[3] << 32) | words[4];
    d += ((uint64_t)words[5] << 32) | words[6];
    out[14] = (uint32_t)(d >> 32);
    out[15] = (uint32_t)d;
    d -= (uint64_t)words[8] << 17;
    out[16] = (uint32_t)(d >> 32);
    out[17] = (uint32_t)d;
    /* A switch the compiler may turn into a jump table (an indirect
       branch). */
    uint32_t sw = 0;
    for (int i = 0; i < 37; i++) {
        switch ((uint8_t)bytes[i] % 7u) {
        case 0: sw += 3; break;
        case 1: sw ^= 0x55u; break;
        case 2: sw = rotl(sw, 3); break;
        case 3: sw -= (uint32_t)i; break;
        case 4: sw |= 1u << (i & 31); break;
        case 5: sw = ~sw; break;
        default: sw += (uint32_t)bytes[i]; break;
        }
    }
    out[18] = sw;
    uint8_t ub[16];
    for (int i = 0; i < 16; i++)
        ub[i] = (uint8_t)bytes[i + 9];
    uint32_t packed = 0;
    for (int i = 0; i < 16; i += 4)
        packed ^= (uint32_t)ub[i] << 24 | (uint32_t)ub[i + 1] << 16 | (uint32_t)ub[i + 2] << 8 | ub[i + 3];
    out[19] = packed;
    out[20] = 0xC0FFEE00u | (uint32_t)(sum_bytes(bytes, 3) & 0xFF);
    return 0;
}
