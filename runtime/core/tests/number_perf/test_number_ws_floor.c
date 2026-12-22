#include "ws_floor.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void)
{
    struct { const char *value; int status; const char *output; } cases[] = {
        { NULL, 0, "2500" }, { "0", 0, "0" }, { "off", 0, "0" },
        { "no", 0, "0" }, { "false", 0, "0" }, { "10", 0, "10" },
        { "5001", 0, "5001" }, { "18446744073709551615", 0, "18446744073709551615" },
        { "", 2, "RELIFT_WS_FLOOR_MB" }, { "-1", 2, "RELIFT_WS_FLOOR_MB" },
        { "1x", 2, "RELIFT_WS_FLOOR_MB" }, { "oops", 2, "RELIFT_WS_FLOOR_MB" },
        { "18446744073709551616", 2, "RELIFT_WS_FLOOR_MB" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        int fd[2]; if (pipe(fd)) return 1;
        pid_t pid = fork(); if (pid < 0) return 1;
        if (!pid) {
            close(fd[0]); dup2(fd[1], 1); dup2(fd[1], 2); close(fd[1]);
            printf("%llu", (unsigned long long)rl_ws_floor_mb(10000, cases[i].value));
            exit(0);
        }
        close(fd[1]); char out[512] = {0}; ssize_t n = read(fd[0], out, sizeof out - 1); close(fd[0]);
        int status; waitpid(pid, &status, 0);
        if (n < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != cases[i].status ||
            !strstr(out, cases[i].output) || (cases[i].status && !strstr(out, "0..18446744073709551615"))) {
            fprintf(stderr, "case %s: status=%d output=%s\n", cases[i].value ? cases[i].value : "unset", status, out);
            return 1;
        }
    }
    puts("working-set floor numeric environment: ok");
    return 0;
}
