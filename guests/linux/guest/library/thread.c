typedef unsigned long word;
extern word event(word);
static __thread volatile word local = 17;
static __thread volatile word extra;

__attribute__((constructor)) static void init(void)
{
    event(local + ++extra);
}
__attribute__((destructor)) static void fini(void) { event(99); }
word step(word n)
{
    local += n;
    return local + extra;
}
word fail(word n) { return event(n) + 1; }
