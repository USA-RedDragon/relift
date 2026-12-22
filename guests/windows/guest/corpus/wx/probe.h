#include <windows.h>

static int probe(void);
void entry(void) { ExitProcess(probe()); }

static void print(const char *s, DWORD n)
{
    DWORD written;
    if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &written, NULL) || written != n)
        ExitProcess(8);
}

static void scan(void *p, const char *access)
{
    char line[] = "scan 0000000000000000 rw-\n";
    for (int i = 0; i < 16; i++)
        line[20 - i] = "0123456789abcdef"[((ULONG_PTR)p >> (4 * i)) & 15];
    for (int i = 0; i < 3; i++)
        line[22 + i] = access[i];
    print(line, sizeof line - 1);
    char c;
    DWORD n;
    if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), &c, 1, &n, NULL) || n != 1 || c != 'y')
        ExitProcess(9);
}

#define REFUSE(p, name) do { \
    print(name ": ready\n", sizeof(name ": ready\n") - 1); \
    return ((int (*)(void))(p))(); \
} while (0)
