#!/bin/sh
# Linux fault injection: run the old GB Windows replacement branch against
# POSIX stdio and kill the writer at the replacement syscall boundary.
set -eu
cd "$(dirname "$0")/../../.."
work=$(mktemp -d "$PWD/save-crash.XXXXXX")
trap 'rm -rf -- "$work"' EXIT HUP INT TERM
export TMPDIR=$work
${CC:-cc} -std=c11 -D_POSIX_C_SOURCE=200809L -Icore -Icore/include -Iguests/gb \
    -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--wrap=rename \
    -o "$work/crash" -x c - core/filesave.c <<'EOF'
#include <assert.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include "gb_int.h"
/* Exercise the former Windows-only delete without requiring Win32 headers. */
#define _WIN32 1
#include "save.c"
#undef _WIN32

void gb_rtc_record(rl_gb *g, uint8_t *p) { (void)g; (void)p; }

int __wrap_rename(const char *from, const char *to)
{
    (void)to;
    FILE *f = fopen(from, "rb");
    assert(f && fgetc(f) == 'N' && fgetc(f) == EOF);
    fclose(f);
    kill(getpid(), SIGKILL);
    _exit(2);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    assert(chdir(argv[1]) == 0);
    FILE *f = fopen("cart.sav", "wb");
    assert(f && fputc('O', f) == 'O' && fclose(f) == 0);
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
        rl_gb g = {0};
        uint8_t ram = 'N';
        g.cart.battery = true;
        g.ram_len = 1;
        g.ram = &ram;
        rl_gb_save(&g, "cart.sav");
        _exit(3);
    }
    int status;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    f = fopen("cart.sav", "rb");
    if (!f || fgetc(f) != 'O' || fgetc(f) != EOF) {
        fputs("previous save lost before atomic replacement\n", stderr);
        return 1;
    }
    return fclose(f) != 0;
}
EOF
"$work/crash" "$work"
