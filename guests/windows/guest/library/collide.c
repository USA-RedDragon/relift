/* A plain integer immediate that equals, once the DLL sits at guest
 * 0x10000, the address of a byte inside an instruction. */
typedef unsigned long long word;
static word state = 3;
static word *volatile relocated = &state;
__declspec(dllexport) word mixed(word x)
{
    volatile unsigned code = IMM;
    word y = x * 0x12345678caull + 0x1122334455667788ull;
    return (y ^ code ^ (y >> 7)) + *relocated;
}
int start(void *m, unsigned r, void *x) { return 1; }