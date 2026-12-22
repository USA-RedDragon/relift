#include "runner.h"
#include <relift/audio.h>

#include <stdlib.h>
#include <sys/wait.h>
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
        int fds[2];
        CHECK_EQ(pipe(fds), 0);
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (pid == 0) {
            close(fds[0]);
            if (dup2(fds[1], STDERR_FILENO) < 0)
                _exit(99);
            close(fds[1]);
            if (cases[i].value)
                setenv("RELIFT_AUDIO_OPEN_MS", cases[i].value, 1);
            else
                unsetenv("RELIFT_AUDIO_OPEN_MS");
            rl_audio_set_backend(&number_audio_backend);
            rl_audio_out *out = rl_audio_open(48000, 2);
            if (!out)
                _exit(98);
            rl_audio_close(out);
            _exit(0);
        }
        close(fds[1]);
        char buf[1024];
        size_t used = 0;
        ssize_t n;
        while (used < sizeof buf - 1 && (n = read(fds[0], buf + used, sizeof buf - 1 - used)) > 0)
            used += (size_t)n;
        close(fds[0]);
        buf[used] = 0;
        int status;
        CHECK_EQ(waitpid(pid, &status, 0), pid);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != cases[i].status ||
            (cases[i].message && !strstr(buf, cases[i].message)) ||
            (!cases[i].status && strstr(buf, "invalid RELIFT_AUDIO_OPEN_MS"))) {
            fprintf(stderr, "value '%s': status %d, output: %s\n", cases[i].value ? cases[i].value : "<unset>", status, buf);
            CHECK(false);
        }
    }
}
