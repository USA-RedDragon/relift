/**
 * @file srv_am_error.c
 * @brief The error library applet (applet 0xe): nn::err::ShowError and its
 * variants. The application pushes the common arguments (0x20 bytes) and one
 * arguments storage whose first byte is the mode: 0 an error code (64-bit when
 * the byte at 6 is set, else a Result in a u32 at 16), 1 a system error with a
 * u64 code at 8, 2 an application error (u32 code at 8, texts after the
 * language code). A u64 error code is two u32: the category (shown as the
 * first group of digits, 2618 for the network library) and the number (the
 * second group). relift shows no dialog: it decodes the code, logs it as a
 * warning so a failure the game reports is never silent, and ends the applet
 * as dismissed (a success result, nothing in the out channel).
 */
#include "srv_am_priv.h"

#include "hos.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ERR_MODE_CODE = 0, ERR_MODE_SYSTEM = 1, ERR_MODE_APPLICATION = 2 };

static uint32_t rd32(const uint8_t *b, size_t o)
{
    uint32_t v;
    memcpy(&v, b + o, 4);
    return v;
}

static uint64_t rd64(const uint8_t *b, size_t o)
{
    uint64_t v;
    memcpy(&v, b + o, 8);
    return v;
}

void am_error_describe(const uint8_t *args, size_t size, char *out, size_t cap)
{
    if (size < 8) {
        snprintf(out, cap, "an arguments storage of %zu bytes", size);
        return;
    }
    switch (args[0]) {
    case ERR_MODE_CODE:
        if (size >= 0x10 && args[6]) {
            uint64_t c = rd64(args, 8);
            snprintf(out, cap, "error code %04u-%04u", (unsigned)(c & 0xffffffffu), (unsigned)(c >> 32));
        } else if (size >= 0x14) {
            uint32_t r = rd32(args, 0x10);
            snprintf(out, cap, "Result 0x%x (module %u, description %u)", r, r & 0x1ff, (r >> 9) & 0x1fff);
        } else {
            snprintf(out, cap, "an error code mode with %zu bytes", size);
        }
        break;
    case ERR_MODE_SYSTEM:
        if (size >= 0x10) {
            uint64_t c = rd64(args, 8);
            snprintf(out, cap, "system error code %04u-%04u", (unsigned)(c & 0xffffffffu), (unsigned)(c >> 32));
        } else {
            snprintf(out, cap, "a system error with %zu bytes", size);
        }
        break;
    case ERR_MODE_APPLICATION:
        snprintf(out, cap, "application error number %u", size >= 12 ? rd32(args, 8) : 0);
        break;
    default:
        snprintf(out, cap, "mode %u, %zu bytes", args[0], size);
        break;
    }
}

static void error_start(am_applet *a)
{
    for (rl_ipc_object *o; (o = am_applet_pop_in(a)) != NULL; rl_ipc_object_unref(o)) {
        uint64_t n = am_storage_size(o);
        if (n == 0x20)
            continue;
        if (n > 0x1020)
            n = 0x1020;
        uint8_t *b = malloc(n ? n : 1);
        if (b && am_storage_read(o, 0, b, n)) {
            char text[96];
            am_error_describe(b, n, text, sizeof text);
            rl_log(RL_LOG_WARN, "am", "the game showed an error: %s; it is dismissed (at %llu ms)", text,
                   (unsigned long long)(hos_clock_ns() / 1000000));
        }
        free(b);
    }
    am_applet_exit(a, KR_SUCCESS);
}

const am_applet_impl am_error_applet = {
    "error", error_start, NULL, NULL, NULL,
};
