#!/bin/sh
# Linux syscall-order probe and cross-compiled Win32 import check.
set -eu
ulimit -c 0
cd "$(dirname "$0")/.."
work=$(mktemp -d "${TMPDIR:-$PWD}/filesave-durability.XXXXXX")
trap 'rm -rf -- "$work"' EXIT HUP INT TERM
export TMPDIR=$work ZIG_LOCAL_CACHE_DIR=$work/zig-local ZIG_GLOBAL_CACHE_DIR=$work/zig-global
cat > "$work/windows-probe.c" <<'EOF'
#include "core.h"
#include <relift/settings.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

const char *rl_setting_str(const char *key) { (void)key; return ""; }
const char *rl_settings_app(void) { return "probe"; }
bool rl_settings_user_dir(char *out, size_t size, const char *app)
{
    (void)out; (void)size; (void)app;
    return false;
}
bool rl_settings_dir_for(char *out, size_t size, rl_dir_os os, const char *app, const char *home,
                         const char *xdg_data, const char *appdata)
{
    (void)home; (void)xdg_data;
    if (os != RL_DIR_WINDOWS || !appdata || strcmp(appdata, "C:\\App-\xf0\x9f\x8e\xae"))
        return false;
    int n = snprintf(out, size, "%s\\%s", appdata, app);
    return n >= 0 && (size_t)n < size;
}

int main(void)
{
    char resolved[256];
    if (_wputenv_s(L"APPDATA", L"C:\\App-\U0001f3ae") ||
        !rl_file_save_path(resolved, sizeof resolved, "cart.gb", ".sav") ||
        strcmp(resolved, "C:\\App-\xf0\x9f\x8e\xae\\probe/save/cart.sav"))
        return 3;
    char converted[256];
    char native[256];
    if (!WideCharToMultiByte(CP_ACP, 0, L"cart-\u00e9.sav", -1, native, sizeof native, NULL, NULL) ||
        !rl_file_save_cli_path(converted, sizeof converted, native) || strcmp(converted, "cart-\xc3\xa9.sav"))
        return 4;
    const char *path = "data-\xf0\x9f\x8e\xae/cart-\xc3\xa9.sav";
    if (rl_file_save_write_exclusive(path, "old!", 4) != RL_FILE_SAVE_COMMITTED ||
        rl_file_save_write(path, "save", 4) != RL_FILE_SAVE_COMMITTED ||
        rl_file_save_write_exclusive(path, "nope", 4) != RL_FILE_SAVE_FAILED)
        return 1;
    FILE *f = rl_file_save_open(path);
    char data[4];
    if (!f || fread(data, 1, sizeof data, f) != sizeof data || fgetc(f) != EOF || fclose(f) != 0)
        return 2;
    return memcmp(data, "save", 4) != 0;
}
EOF
fail=0
case "$("${ZIG:-zig}" version)" in
    0.17.1) ;;
    *) printf '%s\n' 'This probe requires Zig 0.17.1' >&2; exit 1 ;;
esac
for target in x86_64-windows-gnu aarch64-windows-gnu; do
    "${ZIG:-zig}" cc -target "$target" -std=c11 -DRL_STATIC_RUNTIME -Icore -Icore/include \
        -c core/filesave.c -o "$work/$target.o"
    "${ZIG:-zig}" cc -target "$target" -std=c11 -DRL_STATIC_RUNTIME -Icore -Icore/include \
        "$work/windows-probe.c" "$work/$target.o" -o "$work/$target.exe"
    "${OBJDUMP:-llvm-objdump}" -p "$work/$target.exe" > "$work/$target.imports"
    for symbol in MoveFileExW FlushFileBuffers GetFullPathNameW GetFileAttributesW MultiByteToWideChar WideCharToMultiByte _wfopen _wopen _wremove _wmkdir; do
        printf '%s: ' "$target"
        if ! grep -E "[[:space:]]$symbol$" "$work/$target.imports"; then
            printf '%s: missing import %s\n' "$target" "$symbol" >&2
            fail=1
        fi
    done
    if grep -E '[[:space:]](MoveFileExA|fopen|remove|_mkdir)$' "$work/$target.imports"; then
        printf '%s: found narrow file operation\n' "$target" >&2
        fail=1
    fi
done
for mac in 0 1; do
mkdir "$work/posix-$mac"
${CC:-cc} -std=c11 -D_POSIX_C_SOURCE=200809L -DPROBE_FULLFSYNC=$mac \
    $(if [ "$mac" = 1 ]; then printf '%s' '-DF_FULLFSYNC=0x1234'; fi) -Icore -Icore/include \
    -ffunction-sections -fdata-sections -Wl,--gc-sections,--wrap=fsync,--wrap=rename,--wrap=fcntl,--wrap=link,--wrap=syscall \
    -o "$work/durability" -x c - core/filesave.c <<'EOF'
#include "core.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

static int step;
static bool reject_dir_sync;
static bool full_sync_attempted;
static bool reject_full_sync;
static bool created_dir_synced;
static bool testing_new_dir;
int __real_fsync(int fd);
int __real_rename(const char *from, const char *to);

#if PROBE_FULLFSYNC
int __wrap_fcntl(int fd, int command, ...)
{
    struct stat st;
    assert(command == F_FULLFSYNC && step == 0 && !full_sync_attempted);
    assert(fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 3);
    full_sync_attempted = true;
    if (reject_full_sync) {
        errno = EIO;
        return -1;
    }
    if (reject_dir_sync) {
        errno = ENOTSUP;
        return -1;
    }
    step = 1;
    return __real_fsync(fd);
}
#endif

int __wrap_fsync(int fd)
{
    struct stat st, intended;
    assert(fstat(fd, &st) == 0);
    if (testing_new_dir && S_ISDIR(st.st_mode) && step == 0) {
        assert(stat(".", &intended) == 0 && st.st_dev == intended.st_dev && st.st_ino == intended.st_ino);
        assert(stat("sub", &intended) == 0 && S_ISDIR(intended.st_mode));
        created_dir_synced = true;
        return __real_fsync(fd);
    }
    if (S_ISREG(st.st_mode)) {
        assert(step == 0 && st.st_size == 3);
        step = 1;
    } else {
        assert(S_ISDIR(st.st_mode) && step == 2);
        assert(stat("sub", &intended) == 0 && st.st_dev == intended.st_dev && st.st_ino == intended.st_ino);
        step = 3;
        if (reject_dir_sync) {
            errno = EIO;
            return -1;
        }
    }
    return __real_fsync(fd);
}

int __wrap_rename(const char *from, const char *to)
{
    assert(step == 1 && !strcmp(to, "sub/cart.sav"));
    step = 2;
    return __real_rename(from, to);
}

/* Force the fallback here; the standalone POSIX fixture tests native renameat2. */
long __wrap_syscall(long nr, ...)
{
    assert(nr == SYS_renameat2 && step == 1);
    errno = ENOSYS;
    return -1;
}

int __real_link(const char *from, const char *to);
int __wrap_link(const char *from, const char *to)
{
    assert(step == 1 && !strcmp(to, "sub/cart.sav"));
    step = 2;
    return __real_link(from, to);
}

int main(int argc, char **argv)
{
    assert(argc == 2 && chdir(argv[1]) == 0);
    assert(mkdir("sub", 0700) == 0);
    assert(rl_file_save_write("sub/cart.sav", "old", 3) == RL_FILE_SAVE_COMMITTED);
    if (PROBE_FULLFSYNC && !full_sync_attempted) {
        fputs("F_FULLFSYNC was not attempted before replacement\n", stderr);
        return 1;
    }
    if (step != 3) {
        fputs("parent directory was not synced after replacement\n", stderr);
        return 1;
    }
    step = 0;
    full_sync_attempted = false;
    reject_dir_sync = true;
    assert(rl_file_save_write("sub/cart.sav", "new", 3) == RL_FILE_SAVE_DURABILITY_UNKNOWN);
    assert(step == 3 && errno == EIO && full_sync_attempted == PROBE_FULLFSYNC);
    FILE *f = fopen("sub/cart.sav", "rb");
    char data[4] = {0};
    assert(f && fread(data, 1, sizeof data, f) == 3 && fclose(f) == 0);
    assert(!strcmp(data, "new"));
    assert(remove("sub/cart.sav") == 0 && rmdir("sub") == 0);
    step = 0;
    full_sync_attempted = reject_dir_sync = false;
    testing_new_dir = true;
    assert(rl_file_save_write_exclusive("sub/cart.sav", "new", 3) == RL_FILE_SAVE_COMMITTED);
    assert(full_sync_attempted == PROBE_FULLFSYNC);
    if (!created_dir_synced) {
        fputs("new directory entry was not synced\n", stderr);
        return 1;
    }
    assert(step == 3 && remove("sub/cart.sav") == 0);
#if PROBE_FULLFSYNC
    testing_new_dir = full_sync_attempted = false;
    reject_full_sync = true;
    step = 0;
    assert(rl_file_save_write_exclusive("sub/cart.sav", "new", 3) == RL_FILE_SAVE_FAILED);
    assert(step == 0 && full_sync_attempted && access("sub/cart.sav", F_OK) < 0 && errno == ENOENT);
#endif
    assert(rmdir("sub") == 0); /* Also checks cleanup if the stronger flush failed. */
}
EOF
"$work/durability" "$work/posix-$mac" || fail=1
done
exit "$fail"
