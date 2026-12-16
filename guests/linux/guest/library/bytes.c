#include <stdint.h>
#include <string.h>
#include <wchar.h>
#include <stdlib.h>
extern long parse_i(const char *, char **, int) __asm__("strtol");
extern unsigned long parse_u(const char *, char **, int) __asm__("strtoul");
extern unsigned long long parse_ull(const char *, char **, int) __asm__("strtoull");

uint64_t wide(uint64_t addr)
{
    wchar_t *p = (wchar_t *)(uintptr_t)addr;
    if (wcsncpy(p, L"ab", 4) != p || wcslen(p) != 2 || p[3])
        return 1;
    if (wcsncat(p, L"cd", 1) != p || wcscmp(p, L"abc"))
        return 5;
    wchar_t *dup = wcsdup(p);
    if (!dup || wmemcmp(dup, p, 4) || wmemset(p + 2, 0, 2) != p + 2 || wmemcmp(dup, p, 4) <= 0)
        return 6;
    free(dup);
    if (wcsncpy(p, L"cdef", 2) != p || p[0] != L'c' || p[1] != L'd' || p[2])
        return 2;
    if (wmemcpy(p + 2, p, 2) != p + 2 || wmemmove(p + 1, p, 3) != p + 1 || p[3] != L'c')
        return 3;
    return wmemchr(p, L'd', 4) == p + 2 ? 42 : 4;
}

uint64_t exercise(uint64_t addr)
{
    char *p = (char *)(uintptr_t)addr;
    char *end = NULL;
    if (parse_i(" -23!", &end, 10) != -23 || *end != '!')
        return 10;
    if (parse_u("0xff", NULL, 0) != 255 || parse_ull("18446744073709551616", NULL, 10) != UINT64_MAX)
        return 11;
    if (memset(p, 0, 16) != p || memcpy(p, "packed", 6) != p || memmove(p + 1, p, 7) != p + 1)
        return 1;
    if (memchr(p, 'c', 7) != p + 3 || memchr(p, 'q', 7) || memcmp(p, "ppacked", 7) || strlen(p) != 7)
        return 2;
    if (strcmp(p, "ppacked") || strncmp(p, "ppac", 4) || strncmp(p, "ppac", 5) <= 0)
        return 3;
    if (strcpy(p, "a") != p || strcat(p, "ba") != p || strchr(p, 'a') != p || strrchr(p, 'a') != p + 2)
        return 4;
    if (strstr(p, "ba") != p + 1 || strstr(p, "bb"))
        return 5;
    char *dup = strdup("ppacked");
    if (!dup || strncpy(p, dup, 12) != p || p[11] || strcmp(p, dup))
        return 6;
    free(dup);
    return 42;
}
#ifdef CHECKED
/* Known destination size, run-time lengths: a fortifying compiler (Ubuntu,
 * Debian) calls the __*_chk forms here. */
uint64_t checked(uint64_t text, uint64_t n)
{
    const char *s = (const char *)(uintptr_t)text;
    char buf[16];
    memset(buf, 'x', n);
    memcpy(buf, "0123456789abcdef", n);
    memmove(buf + 1, buf, n - 1);
    if (n > 15 || memcmp(buf, "0012345678", n < 10 ? n : 10))
        return 1;
    buf[n] = 0;
    if (strcpy(buf, s) != buf || strcat(buf, s) != buf || strlen(buf) != 2 * strlen(s))
        return 2;
    uint64_t room = n;
    __asm__("" : "+r"(room));
    if (strncpy(buf, s, room) != buf || strcmp(buf, s))
        return 3;
    return 42;
}
#endif
