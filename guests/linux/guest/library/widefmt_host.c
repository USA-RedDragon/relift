#include "widefmt.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
extern uint64_t format_words(uint64_t, uint64_t, uint64_t);

int main(void)
{
    widefmt_config cfg = {.size = sizeof cfg, .version = WIDEFMT_ABI};
    widefmt_instance *instance = NULL;
    assert(!widefmt_open(&cfg, &instance));
    uint64_t addr, result;
    wchar_t expected[128];
    assert(!widefmt_guest_alloc(instance, sizeof expected, &addr));
    wchar_t *got = widefmt_guest_ptr(instance, addr, sizeof expected);
    assert(got);
    for (int which = 0; which <= 2; ++which) {
        for (int cap = 0; cap <= 96; ++cap) {
            memset(expected, 0x55, sizeof expected);
            memset(got, 0x55, sizeof expected);
            uint64_t native = format_words((uintptr_t)expected, cap, which);
            assert(!widefmt_call_format_words(instance, addr, cap, which, &result));
            assert(native == result);
            if ((int64_t)native >= 0)
                assert(!memcmp(got, expected, (native + 1) * sizeof *got));
            assert(!memcmp(got + cap, expected + cap, sizeof expected - cap * sizeof *got));
        }
    }
    assert(widefmt_call_format_words(instance, addr, 64, 3, &result) == WIDEFMT_MEMORY);
    assert(widefmt_call_format_words(instance, addr, 64, 4, &result) == WIDEFMT_IMPORT);
    assert(!widefmt_close(instance));
    puts("SysV wide formatting: native lengths, values, truncation and refusal OK");
}
