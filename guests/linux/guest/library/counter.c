/* No libc, entry point, or loader. */
typedef unsigned long word;
static volatile word counter;
extern word notify(word);
__attribute__((constructor)) static void start(void) { counter += 41; }
__attribute__((destructor)) static void stop(void) { notify(counter + 100); }
word reenter(word n)
{
    volatile word stack_value = n;
    word value = notify(n);
    return stack_value + value;
}
word add(word x, word y) { return x + y; }
word bump(word n) { return counter += n; }
word peek(word p) { return *(volatile word *)p; }
word poke(word p) { return *(volatile word *)p = 99; }
word first(unsigned char *data, word len) { return len ? ++*data : 0; }
