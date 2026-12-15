#include <stdarg.h>
#include <stdint.h>
#include <wchar.h>

static int render(wchar_t *dst, size_t cap, const wchar_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vswprintf(dst, cap, fmt, ap);
    va_end(ap);
    return n;
}

uint64_t format_words(uint64_t address, uint64_t cap, uint64_t which)
{
    wchar_t *dst = (wchar_t *)(uintptr_t)address;
    if (which == 1)
        return render(dst, cap, L"%ls_%d_%d_%d.log", L"\u03b1", -2147483647 - 1, 0, 2026);
    if (which == 2)
        return render(dst, cap, L"%%:%08x:%u:%lld:%lc:%s", 0xabc, 4000000000u, -99999999999LL, L'Z', "text");
    if (which == 3)
        return render(dst, cap, L"%ls", (wchar_t *)(uintptr_t)1);
    if (which == 4)
        return render(dst, cap, L"%n", dst);
    return render(dst, cap, L"offline");
}
