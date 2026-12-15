/* The two import tables form a cycle. Neither side accepts a synthetic
 * return address: it must name the other image and its .pdata row. */
typedef unsigned long long word;
__declspec(dllimport) int GetModuleHandleExW(unsigned, const void *, void **);
__declspec(dllimport) unsigned GetModuleFileNameW(void *, unsigned short *, unsigned);
__declspec(dllimport) void *GetModuleHandleW(const unsigned short *);
__declspec(dllimport) void *GetProcAddress(void *, const char *);
__declspec(dllimport) void *RtlPcToFileHeader(void *, void **);
__declspec(dllimport) unsigned *RtlLookupFunctionEntry(word, word *, void *);
void *_ReturnAddress(void);
#pragma intrinsic(_ReturnAddress)
static volatile unsigned marker = 41;
static volatile unsigned *volatile ref = &marker;
static void *own;
int start(void *h, unsigned reason, void *unused)
{
    if (reason == 1)
        own = h;
    return 1;
}
static int caller(void *pc, const unsigned short *expected)
{
    void *h = 0, *base = 0;
    word image = 0;
    unsigned short path[128];
    if (!own || !GetModuleHandleExW(6, pc, &h) || !h || h == own || *ref != 41 || ref != &marker)
        return 0;
    if (RtlPcToFileHeader(pc, &base) != h || base != h)
        return 0;
    unsigned *row = RtlLookupFunctionEntry((word)pc, &image, 0);
    if (!row || image != (word)h || (word)pc < image + row[0] || (word)pc >= image + row[1])
        return 0;
    unsigned n = GetModuleFileNameW(h, path, 128);
    if (!n || n >= 128)
        return 0;
    for (unsigned i = 0; i <= n; ++i)
        if (path[i] != expected[i])
            return 0;
    return 1;
}
#ifdef SECOND
__declspec(dllimport) word bounce(void);
__declspec(dllexport) word visit(void)
{
    if (!caller(_ReturnAddress(), L"C:\\relift\\first.dll"))
        return 10;
    return bounce() + 1;
}
#else
__declspec(dllimport) word visit(void);
__declspec(dllexport) word bounce(void)
{
    return caller(_ReturnAddress(), L"C:\\relift\\second.dll") ? 40 : 0;
}
__declspec(dllexport) word run(void)
{
    /* Name lookups agree with the placed addresses the IAT was bound to. */
    void *second = GetModuleHandleW(L"second.dll");
    if (!second || second == own || GetModuleHandleW(L"first.dll") != own
        || GetModuleHandleW(L"missing.dll") || GetProcAddress(second, "visit") != (void *)visit
        || GetProcAddress(own, "bounce") != (void *)bounce || GetProcAddress(own, "visit"))
        return 100;
    return visit() + 1;
}
#endif
