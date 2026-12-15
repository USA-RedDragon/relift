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
/* A table in .text whose first byte decodes as far return, reached only
 * through an integer that equals its address: a static miss, not code. */
__attribute__((section(".text"), used)) static const unsigned char table[16] = {0xca, 0xfe, 0xca, 0xfe};
__declspec(dllexport) word table_rva(void) { return (word)table; }
int start(void *m, unsigned r, void *x) { return 1; }