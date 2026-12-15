/* Freestanding PE static TLS with an explicit callback table. */
typedef unsigned long long word;
typedef void (*notify)(void *,unsigned,void *);
__declspec(dllimport) word event(word);
#pragma section(".tls",read,write)
#pragma section(".tls$ZZZ",read,write)
__declspec(allocate(".tls")) char start_byte;
__declspec(allocate(".tls$ZZZ")) char end_byte;
unsigned _tls_index;
__declspec(thread) static volatile unsigned slots[16385] = {[16384] = 41};
#define count slots[16384]
__declspec(dllimport) unsigned TlsAlloc(void);
__declspec(dllimport) int TlsFree(unsigned);
__declspec(dllimport) word TlsGetValue(unsigned);
__declspec(dllimport) int TlsSetValue(unsigned, word);
__declspec(dllimport) unsigned FlsAlloc(void (*)(word));
__declspec(dllimport) int FlsFree(unsigned);
__declspec(dllimport) word FlsGetValue(unsigned);
__declspec(dllimport) int FlsSetValue(unsigned, word);
static void cleanup(word v) { event(30000 + v); }
static unsigned key, fiber;
static void callback(void *base, unsigned reason, void *reserved) {
    event(10000 + reason * 100 + count++);
}
static const notify table[] = {callback, 0};
const struct {
    void *start, *end, *index;
    const notify *callbacks;
    unsigned zeros, flags;
} _tls_used = { &start_byte, &end_byte, &_tls_index, table, 8, 0 };
static void *image;
__declspec(dllimport) void *GetProcAddress(void *, const char *);
__declspec(dllimport) __declspec(noreturn) void ExitThread(unsigned);
__declspec(dllexport) word finish(void) {
    word (*next)(void) = (word (*)(void))GetProcAddress(image, "tick");
    ExitThread(next && next() == 44 ? 17 : 99);
}
int start(void *base, unsigned reason, void *reserved) {
    if (reason == 1)
        key = TlsAlloc(), fiber = FlsAlloc(cleanup);
    if (reason == 0 && (!TlsFree(key) || !FlsFree(fiber)))
        return 0;
    if (reason == 1)
        image = base;
    return (int)event(20000 + reason * 100 + count++);
}
__declspec(dllexport) word tick(void) {
    if (FlsGetValue(fiber) != (count == 43 ? 0 : count - 1) || !FlsSetValue(fiber, count))
        return 0;
    word old = TlsGetValue(key);
    if (old != (count == 43 ? 0 : 0x100000000ULL + count - 1) || !TlsSetValue(key, 0x100000000ULL + count))
        return 0;
    return count++;
}
