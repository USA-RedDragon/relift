#include "vkacct.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

uint64_t rl_clock_ns(void) { static uint64_t n; return ++n; }
void rl_log(int level, const char *tag, const char *fmt, ...)
{
    (void)level; (void)tag; (void)fmt;
}
static int reports;
static void sink(const char *line) { (void)line; reports++; }

int main(int argc, char **argv)
{
    if (argc > 1) {
        rl_vkacct_test_sink(sink);
        if (!rl_vkacct_on()) return 3;
        for (int i = 0; i < 3; ++i) rl_vkacct_tick(RL_VKACCT_FROM_GUEST);
        printf("%d", reports);
        return 0;
    }
    struct { const char *value; int status; const char *output; } cases[] = {
        { NULL, 0, "0" }, { "1", 0, "3" }, { "2", 0, "1" },
        { "4294967295", 0, "0" },
        { "", 2, "RELIFT_VK_CHURN_WINDOW" }, { "0", 2, "RELIFT_VK_CHURN_WINDOW" },
        { "-1", 2, "RELIFT_VK_CHURN_WINDOW" }, { "1x", 2, "RELIFT_VK_CHURN_WINDOW" },
        { "4294967296", 2, "RELIFT_VK_CHURN_WINDOW" },
        { "18446744073709551616", 2, "RELIFT_VK_CHURN_WINDOW" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        int fd[2]; if (pipe(fd)) return 1;
        pid_t pid = fork(); if (pid < 0) return 1;
        if (!pid) {
            close(fd[0]); dup2(fd[1], 1); dup2(fd[1], 2); close(fd[1]);
            setenv("RELIFT_VK_CHURN", "1", 1); setenv("RELIFT_VK_ACCT", "1", 1);
            if (cases[i].value) setenv("RELIFT_VK_CHURN_WINDOW", cases[i].value, 1);
            else unsetenv("RELIFT_VK_CHURN_WINDOW");
            execl(argv[0], argv[0], "child", (char *)NULL); _exit(127);
        }
        close(fd[1]); char out[512] = {0}; ssize_t n = read(fd[0], out, sizeof out - 1); close(fd[0]);
        int status; waitpid(pid, &status, 0);
        if (n < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != cases[i].status ||
            !strstr(out, cases[i].output) || (cases[i].status && !strstr(out, "1..4294967295"))) {
            fprintf(stderr, "case %s: status=%d output=%s\n", cases[i].value ? cases[i].value : "unset", status, out);
            return 1;
        }
    }
    puts("vk accounting numeric environment: ok");
    return 0;
}
