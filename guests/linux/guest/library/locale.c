#define _GNU_SOURCE
#include <ctype.h>
#include <langinfo.h>
#include <locale.h>
#include <stdint.h>
#include <string.h>
#include <wctype.h>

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
    if (uselocale(old) != b)
        return 4;
    freelocale(b);
    freelocale(a);
    return 42;
}
