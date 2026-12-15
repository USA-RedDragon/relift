#define _GNU_SOURCE
#include <ctype.h>
#include <langinfo.h>
#include <locale.h>
#include <stdint.h>
#include <string.h>
#include <wctype.h>
#include <wchar.h>
#include <stdio.h>
#include <stdlib.h>

uint64_t exercise(uint64_t bad)
{
    locale_t a = newlocale(LC_ALL_MASK, bad ? "unavailable" : "C", NULL);
    if (!a)
        return 1;
    locale_t b = duplocale(a), old = uselocale(b);
    if (!b || old != LC_GLOBAL_LOCALE || uselocale(NULL) != b || !isupper_l('Z', b) || isdigit_l('Z', b) ||
        b->__ctype_tolower['A'] != 'a' || b->__ctype_toupper['b'] != 'B')
        return 2;
    if (strcmp(nl_langinfo_l(RADIXCHAR, b), ".") || strcmp(nl_langinfo_l(THOUSEP, b), "") ||
        !iswctype_l('a', wctype_l("alpha", b), b) || towupper_l('z', b) != 'Z' || towlower_l('D', b) != 'd')
        return 3;
    if (wctob(L'A') != 'A' || wctob(128) != EOF || btowc('z') != L'z' || btowc(200) != WEOF || MB_CUR_MAX != 1)
        return 5;
    const wchar_t *w = L"abc";
    char text[8];
    wchar_t buffer[8];
    if (wcsrtombs(NULL, &w, 0, NULL) != 3 || !w || wcsrtombs(text, &w, 2, NULL) != 2 || *w != L'c')
        return 6;
    if (wcsrtombs(text + 2, &w, 6, NULL) != 1 || w || strcmp(text, "abc"))
        return 7;
    const char *s = text;
    if (mbsrtowcs(buffer, &s, 8, NULL) != 3 || s || buffer[1] != L'b' || buffer[3])
        return 8;
    if (mbstowcs(buffer, "X", 8) != 1 || buffer[0] != L'X' || buffer[1])
        return 9;
    w = L"xyz";
    if (wcsnrtombs(NULL, &w, 2, 0, NULL) != 2 || *w != 'x' || wcsnrtombs(text, &w, 1, 8, NULL) != 1 || *w != 'y')
        return 11;
    s = "xyz";
    if (mbsnrtowcs(buffer, &s, 2, 8, NULL) != 2 || *s != 'z' || buffer[1] != 'y')
        return 12;
    w = L"\u0100";
    if (wcsrtombs(text, &w, 8, NULL) != (size_t)-1 || !w)
        return 10;
    if (uselocale(old) != b)
        return 4;
    freelocale(b);
    freelocale(a);
    return 42;
}
