/* An owned PE32+ DLL, with no CRT and no host runtime entry. */
typedef unsigned long long word;
static word state;
static volatile unsigned char zero[80u << 20];
static word *volatile relocated = &state;
int start(void *module, unsigned reason, void *reserved)
{
    if (reason == 1)
        *relocated = 37;
    return module && !reserved && !zero[sizeof zero - 1];
}
__declspec(dllexport) word mix(word a, double b, word c, float d, word e)
{
    union { double f; word u; } x = { b };
    union { float f; unsigned u; } y = { d };
    return *relocated + a + (x.u >> 52) + 3 * c + (y.u >> 23) + 7 * e;
}
__declspec(dllexport) word peek(word a) { return *(volatile word *)a; }
__declspec(dllexport) word wide(word a, word b, word c, word d, word e, word f,
                                word g, word h, word i, double j, float k, word l)
{
    union { double f; word u; } x = { j };
    union { float f; unsigned u; } y = { k };
    return a + e + h + 3 * i + (x.u >> 52) + (y.u >> 23) + 7 * l;
}
int _fltused;
__declspec(dllimport) word observe(word *, word, word, word, word);
__declspec(dllimport) word later(word);
void *__delayLoadHelper2(void *d, void *slot) { __builtin_trap(); }
__declspec(dllexport) __declspec(noinline) word ask(word x) {
    word local = x;
    return later(observe(&local, 2, 3, 4, 5)) + local;
}
static word (*volatile ask_ptr)(word) = ask;
__declspec(dllexport) word indirect(word x) { return ask_ptr(x); }
__declspec(dllexport) word direct(word x) { return ask(x) + 1; }
__declspec(dllexport) word tail(word x) { return ask(x); }
