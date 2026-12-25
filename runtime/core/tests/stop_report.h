#ifndef RELIFT_TEST_STOP_REPORT_H
#define RELIFT_TEST_STOP_REPORT_H

#include "runner.h"
#include <dirent.h>
#include <signal.h>
#include <stdlib.h>
#if !defined(_WIN32)
#include <sys/wait.h>
#endif
#include <unistd.h>

#define check_stop_report(trigger, kind, summary) check_report_child(trigger, kind, summary, false)

/** @brief The child of check_report_child: arg is the trigger's offset from t_child and the report directory. */
static int report_child(const char *arg)
{
    char *end;
    long long off = strtoll(arg, &end, 10);
    void (*trigger)(void) = (void (*)(void))((intptr_t)&t_child + (intptr_t)off);
    rl_report_set_dir("");
    if (setenv("RELIFT_REPORT_DIR", end + 1, 1))
        return 2;
    trigger();
    return 3;
}

static void check_report_child(void (*trigger)(void), const char *kind, const char *summary, bool check_abort)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "relift-stop-XXXXXX"));
    char arg[PATH_MAX + 32];
    snprintf(arg, sizeof arg, "%lld %s", (long long)((intptr_t)trigger - (intptr_t)&t_child), dir.path);
    int status = t_child(report_child, arg, NULL, 0);
    CHECK(status != -1);
    if (check_abort) {
        CHECK(WIFSIGNALED(status));
        CHECK_EQ(WTERMSIG(status), SIGABRT);
    } else {
        CHECK(WIFEXITED(status));
        CHECK_EQ(WEXITSTATUS(status), RL_EXIT_SOFTWARE);
    }
    DIR *files = opendir(dir.path);
    CHECK(files != NULL);
    unsigned count = 0;
    struct dirent *entry;
    while ((entry = readdir(files))) {
        if (strncmp(entry->d_name, "relift-stop-", 12) || !strstr(entry->d_name, ".txt"))
            continue;
        char path[PATH_MAX + 256], header[256], text[4096];
        snprintf(path, sizeof path, "%s/%s", dir.path, entry->d_name);
        FILE *f = fopen(path, "rb");
        CHECK(f != NULL);
        text[fread(text, 1, sizeof text - 1, f)] = 0;
        fclose(f);
        snprintf(header, sizeof header, "relift stop report 1\nkind: %s\nsummary: ", kind);
        CHECK(!strncmp(text, header, strlen(header)));
        char *reason = text + strlen(header);
        reason[strcspn(reason, "\n")] = 0;
        CHECK(strstr(reason, summary) != NULL);
        count++;
    }
    closedir(files);
    CHECK_EQ(count, 1);
}

#endif
