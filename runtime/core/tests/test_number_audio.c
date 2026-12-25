#include "runner.h"
#include <relift/audio.h>

#include <stdlib.h>
#if !defined(_WIN32)
#include <sys/wait.h>
#endif
#include <time.h>
#include <unistd.h>

static rl_audio_out *number_audio_open(uint32_t rate, uint32_t channels)
{
    struct timespec delay = { .tv_nsec = 50000000 };
    nanosleep(&delay, NULL);
    return rl_audio_null_backend()->open(rate, channels);
}

static const rl_audio_backend number_audio_backend = {
    .name = "number-audio",
    .open = number_audio_open,
};

/** @brief Opens audio with RELIFT_AUDIO_OPEN_MS set to arg, or unset when arg is "\x01". */
static int audio_open_child(const char *arg)
{
    if (strcmp(arg, "\x01"))
        setenv("RELIFT_AUDIO_OPEN_MS", arg, 1);
    else
        unsetenv("RELIFT_AUDIO_OPEN_MS");
    rl_audio_set_backend(&number_audio_backend);
    rl_audio_out *out = rl_audio_open(48000, 2);
    if (!out)
        return 98;
    rl_audio_close(out);
    return 0;
}

TEST(number_audio_validates_open_timeout)
{
    static const struct {
        const char *value;
        int status;
        const char *message;
    } cases[] = {
        { "123x", 2, "invalid RELIFT_AUDIO_OPEN_MS (expected 0..4294967295)" },
        { "", 2, "invalid RELIFT_AUDIO_OPEN_MS (expected 0..4294967295)" },
        { "-1", 2, "invalid RELIFT_AUDIO_OPEN_MS (expected 0..4294967295)" },
        { "+1", 2, "invalid RELIFT_AUDIO_OPEN_MS (expected 0..4294967295)" },
        { " 1", 2, "invalid RELIFT_AUDIO_OPEN_MS (expected 0..4294967295)" },
        { "1 ", 2, "invalid RELIFT_AUDIO_OPEN_MS (expected 0..4294967295)" },
        { "0x10", 2, "invalid RELIFT_AUDIO_OPEN_MS (expected 0..4294967295)" },
        { "4294967296", 2, "invalid RELIFT_AUDIO_OPEN_MS (expected 0..4294967295)" },
        { "18446744073709551616", 2, "invalid RELIFT_AUDIO_OPEN_MS (expected 0..4294967295)" },
        { "0", 0, "within 0 ms" },
        { "1", 0, "within 1 ms" },
        { "4294967295", 0, NULL },
        { NULL, 0, NULL },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        if (T_EMPTY_ENV_UNSETS && cases[i].value && !*cases[i].value)
            continue;
        char buf[1024];
        int status = t_child(audio_open_child, cases[i].value ? cases[i].value : "\x01", buf, sizeof buf);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != cases[i].status ||
            (cases[i].message && !strstr(buf, cases[i].message)) ||
            (!cases[i].status && strstr(buf, "invalid RELIFT_AUDIO_OPEN_MS"))) {
            fprintf(stderr, "value '%s': status %d, output: %s\n", cases[i].value ? cases[i].value : "<unset>", status, buf);
            CHECK(false);
        }
    }
}
