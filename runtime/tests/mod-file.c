#include "mod_save.h"
#ifdef TEST_JOURNAL
#include "save_journal.h"
#endif
#ifdef TEST_OVERLAP
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>
#endif
#include <assert.h>
#include <relift/mods.h>
#include <relift/settings.h>
#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(path) _mkdir(path)
#else
#include <unistd.h>
#define make_dir(path) mkdir(path, 0700)
#endif

#include "mod_file.h"
#include <relift/mod_file.h>
#ifdef TEST_ALLOC_FAILURE
static unsigned fail_alloc;
void *__real_calloc(size_t count, size_t bytes);
void *__wrap_calloc(size_t count, size_t bytes);
void *__wrap_calloc(size_t count, size_t bytes)
{
    if (fail_alloc && !--fail_alloc)
        return NULL;
    return __real_calloc(count, bytes);
}
static void check_allocations(const rl_mod_save_file *event)
{
    for (unsigned i = 1; i <= (event ? 3u : 2u); ++i) {
        rl_mod_file_scope *scope = NULL;
        fail_alloc = i;
        rl_mod_file_result rc = event ? rl_mod_file_scope_from_save(0, event, &scope)
                                      : rl_mod_file_scope_open(0, &scope);
        assert(!fail_alloc && !scope && rc == RL_MOD_FILE_IO);
    }
}
#endif
#ifdef TEST_READ_SWAP
static rl_mod_file_scope *replace_on_stat;
int __real_fstat(int fd, struct stat *st);
int __wrap_fstat(int fd, struct stat *st);
int __wrap_fstat(int fd, struct stat *st)
{
    if (replace_on_stat) {
        rl_mod_file_scope *scope = replace_on_stat;
        replace_on_stat = NULL;
        assert(rl_mod_file_write(scope, "side.bin", "new", 3) == RL_MOD_FILE_OK);
    }
    return __real_fstat(fd, st);
}
#endif
bool rl_mod_on(uint32_t i) { return i < 2; }
const char *rl_mod_file_key(uint32_t i) { return i == 0 ? "mod.first" : i == 1 ? "mod.second" : NULL; }
const char *rl_settings_game(void) { return "game"; }
#ifndef _WIN32
static const char *save_dir = "", *app_dir;
const char *rl_setting_str(const char *key) { assert(!strcmp(key, "save.dir")); return save_dir; }
const char *rl_settings_app(void) { return app_dir ? "game" : NULL; }
bool rl_settings_user_dir(char *out, size_t n, const char *app)
{
    assert(!strcmp(app, "game"));
    int len = app_dir ? snprintf(out, n, "%s", app_dir) : -1;
    return len > 0 && (size_t)len < n;
}
#endif
bool rl_file_save_path(char *out, size_t n, const char *rom, const char *suffix)
{
    (void)rom;
    (void)suffix;
#ifndef _WIN32
    if (*save_dir)
        return snprintf(out, n, "%s/mod-data", save_dir) > 0;
    if (app_dir)
        return snprintf(out, n, "%s/save/mod-data", app_dir) > 0;
#endif
    return snprintf(out, n, "save/mod-data") > 0;
}
#ifdef TEST_FORCE_NT_PLAIN
unsigned test_win32_ex, test_win32_plain, test_nt_ex, test_nt_plain;
#endif
#ifdef TEST_STAGE_VISIBILITY
static rl_mod_file_scope *observe_stage;
void test_observe_stage(void)
{
    if (!observe_stage)
        return;
    char old[3];
    size_t n;
    assert(rl_mod_file_read(observe_stage, "side.bin", old, sizeof old, &n) == RL_MOD_FILE_OK);
    assert(n == 1 && old[0] == 'a');
    observe_stage = NULL;
}
#endif
static void roundtrip(rl_mod_file_scope *s)
{
    char b[5];
    size_t n;
    assert(rl_mod_file_read(s, "side.bin", b, sizeof b, &n) == RL_MOD_FILE_NOT_FOUND);
    for (int i = 1; i <= 2; i++) {
#ifdef TEST_STAGE_VISIBILITY
        if (i == 2)
            observe_stage = s;
#endif
#ifdef TEST_FORCE_NT_PLAIN
        unsigned before = test_nt_plain;
#endif
        rl_mod_file_result rc = rl_mod_file_write(s, "side.bin", "abc", i);
#ifdef TEST_STAGE_VISIBILITY
        assert(!observe_stage && "the old sidecar must be read during the replacement write");
#endif
#ifdef TEST_FORCE_NT_PLAIN
        assert(test_nt_plain == before + 1 && "legacy NT rename must publish the sidecar");
        assert(test_win32_ex == test_nt_plain && test_win32_plain == test_nt_plain && test_nt_ex == test_nt_plain);
#endif
#ifdef RL_TEST_RENAME_TRACE
        fprintf(stderr, "publication=%s\n",rc==RL_MOD_FILE_OK?"flushed":rc==RL_MOD_FILE_COMMITTED_UNCERTAIN?"committed-uncertain":"failed");
#endif
        assert(rc == RL_MOD_FILE_OK || rc == RL_MOD_FILE_COMMITTED_UNCERTAIN);
        assert(rl_mod_file_read(s, "side.bin", b, 0, &n) == RL_MOD_FILE_TOO_SMALL && n == (size_t)i);
        assert(rl_mod_file_read(s, "side.bin", b, sizeof b, &n) == RL_MOD_FILE_OK && n == (size_t)i &&
               !memcmp(b, "abc", n));
    }
}
static void verify_sibling(const char *dir)
{
    DIR *d = opendir(dir);
    assert(d);
    int found = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strlen(e->d_name)!=64)
            continue;
        char path[512];
        snprintf(path, sizeof path, "%s/%s/side.bin", dir, e->d_name);
        FILE *f = fopen(path, "rb");
        if(!f) continue;
        assert(fgetc(f) == 'a' && fgetc(f) == 'b' && fgetc(f) == EOF);
        assert(!fclose(f));
        found++;
    }
    closedir(d);
    assert(found == 1 && "expected a namespaced sidecar beside the save");
}
#ifndef _WIN32
static void check_global_host_aliases(void)
{
    assert(!make_dir("alias-target"));
    assert(!symlink("alias-target", "alias-root"));
    save_dir = "alias-root/new/nested";
    assert(!make_dir("explicit-target"));
    assert(!symlink("explicit-target", "explicit-root"));
    rl_mod_file_scope *s = NULL;
    assert(rl_mod_file_scope_open(0, &s) == RL_MOD_FILE_OK);
    roundtrip(s);
    rl_mod_file_scope_close(s);
    assert(!access("alias-target/new/nested/mod-data", F_OK));
    assert(access("alias-target/new/nested/save", F_OK));

    save_dir = "explicit-root";
    assert(rl_mod_file_scope_open(0, &s) == RL_MOD_FILE_OK);
    roundtrip(s);
    rl_mod_file_scope_close(s);
    assert(!access("explicit-target/mod-data", F_OK));

    save_dir = "";
    app_dir = "alias-root";
    assert(!make_dir("outside"));
    assert(!symlink("../outside", "alias-target/save"));
    assert(rl_mod_file_scope_open(0, &s) == RL_MOD_FILE_UNAVAILABLE && !s);
    assert(access("outside/mod-data", F_OK));
    assert(!unlink("alias-target/save"));
    assert(!make_dir("alias-target/save"));
    assert(!symlink("../../outside", "alias-target/save/mod-data"));
    assert(rl_mod_file_scope_open(0, &s) == RL_MOD_FILE_UNAVAILABLE && !s);
    assert(!unlink("alias-target/save/mod-data"));
    assert(rl_mod_file_scope_open(0, &s) == RL_MOD_FILE_OK);
    roundtrip(s);
    rl_mod_file_scope_close(s);
    assert(!access("alias-target/save/mod-data", F_OK));
    app_dir = NULL;
}
#endif
#ifdef TEST_OVERLAP
enum overlap_state { IDLE, ARMED, PAUSED, RESUME, FINISHED };
static enum overlap_state overlap_state;
static pthread_mutex_t overlap_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t overlap_changed;
static int overlap_result;

static void wait_for_overlap(enum overlap_state expected, const char *message)
{
    struct timespec deadline;
    assert(!clock_gettime(CLOCK_MONOTONIC, &deadline));
    deadline.tv_sec += 5;
    while (overlap_state != expected && overlap_state != FINISHED) {
        int rc = pthread_cond_timedwait(&overlap_changed, &overlap_lock, &deadline);
        if (rc == ETIMEDOUT)
            break;
        assert(!rc);
    }
    if (overlap_state != expected) {
        fprintf(stderr, "mod-file overlap: %s (state %d, journal result %d)\n", message, overlap_state, overlap_result);
        exit(EXIT_FAILURE);
    }
}

static void advance_overlap(enum overlap_state next)
{
    overlap_state = next;
    assert(!pthread_cond_broadcast(&overlap_changed));
}

int __real_renameat(int source, const char *from, int target, const char *to);
int __wrap_renameat(int source, const char *from, int target, const char *to);
int __wrap_renameat(int source, const char *from, int target, const char *to)
{
    int result = __real_renameat(source, from, target, to);
    if (!result && !strcmp(from, "journal") && !strcmp(to, ".journal.old")) {
        assert(!pthread_mutex_lock(&overlap_lock));
        if (overlap_state == ARMED) {
            advance_overlap(PAUSED);
            wait_for_overlap(RESUME, "sidecar writer did not finish while publication was paused");
        }
        assert(!pthread_mutex_unlock(&overlap_lock));
    }
    return result;
}

static void *commit_thread(void *arg)
{
    int rc = rl_save_commit(arg);
    assert(!pthread_mutex_lock(&overlap_lock));
    overlap_result = rc;
    advance_overlap(FINISHED);
    assert(!pthread_mutex_unlock(&overlap_lock));
    return NULL;
}

static void expect_save_bytes(const char *path, const char *text)
{
    char data[16];
    FILE *file = fopen(path, "rb");
    assert(file);
    size_t n = fread(data, 1, sizeof data, file);
    assert(n == strlen(text) && !memcmp(data, text, n));
    assert(!fclose(file));
}
#endif
#ifdef RL_TEST_SPARSE
#include <winioctl.h>
unsigned char *large_base;
size_t large_total;
static void large_read(rl_mod_file_scope *scope)
{
    WIN32_FIND_DATAA entry;
    HANDLE d = FindFirstFileA("save/mod-data/*", &entry);
    assert(d != INVALID_HANDLE_VALUE);
    while (strlen(entry.cFileName) != 64)
        assert(FindNextFileA(d, &entry));
    FindClose(d);
    char path[512];
    snprintf(path, sizeof path, "save/mod-data/%s/global/large", entry.cFileName);
    HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    assert(file != INVALID_HANDLE_VALUE);
    DWORD done;
    assert(DeviceIoControl(file, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &done, NULL));
    LARGE_INTEGER offset = {.QuadPart = (LONGLONG)MAXDWORD + 1};
    assert(SetFilePointerEx(file, offset, NULL, FILE_BEGIN));
    assert(WriteFile(file, "z", 1, &done, NULL) && done == 1);
    assert(CloseHandle(file));
    size_t n;
    assert(rl_mod_file_read(scope, "large", NULL, 0, &n) == RL_MOD_FILE_TOO_SMALL && n == (size_t)MAXDWORD + 2);
    large_base = VirtualAlloc(NULL, n, MEM_RESERVE, PAGE_READWRITE);
    assert(large_base);
    assert(rl_mod_file_read(scope, "large", large_base, n, &n) == RL_MOD_FILE_OK);
    assert(large_total == (size_t)MAXDWORD + 2);
    fprintf(stderr, "sparse read: %zu bytes\n", large_total);
    assert(VirtualFree(large_base, 0, MEM_RELEASE));
    large_base = NULL;
    assert(DeleteFileA(path));
}
#endif
#ifdef RL_TEST_SPARSE_WRITE
const unsigned char *write_base;
size_t write_total;
unsigned write_calls;
int write_stall;
static void large_write(rl_mod_file_scope *scope)
{
    size_t length = (size_t)MAXDWORD + 2;
    void *reserved = VirtualAlloc(NULL, length, MEM_RESERVE, PAGE_NOACCESS);
    assert(reserved);
    write_base = reserved;
    rl_mod_file_result rc = rl_mod_file_write(scope, "write-large", reserved, length);
    assert(rc == RL_MOD_FILE_OK || rc == RL_MOD_FILE_COMMITTED_UNCERTAIN);
    assert(write_total == length && write_calls > 256);
    size_t n;
    assert(rl_mod_file_read(scope, "write-large", NULL, 0, &n) == RL_MOD_FILE_TOO_SMALL && n == length);
    fprintf(stderr, "sparse write: %zu logical bytes, %u wrapped calls\n", n, write_calls);
    write_calls = 0;
    write_total = 0;
    write_stall = 1;
    assert(rl_mod_file_write(scope, "write-large", reserved, length) == RL_MOD_FILE_IO);
    assert(write_calls == 2);
    assert(rl_mod_file_read(scope, "write-large", NULL, 0, &n) == RL_MOD_FILE_TOO_SMALL && n == length);
    write_base = NULL;
    assert(VirtualFree(reserved, 0, MEM_RELEASE));
}
#endif
int main(void)
{
    rl_mod_file_scope *s = NULL;
#ifndef _WIN32
    check_global_host_aliases();
#endif
#ifdef TEST_ALLOC_FAILURE
    check_allocations(NULL);
#endif
    assert(rl_mod_file_scope_open(0, &s) == RL_MOD_FILE_OK);
#ifdef RL_TEST_SPARSE_WRITE
    large_write(s);
#endif
#ifdef RL_TEST_SPARSE
    large_read(s);
#endif
#ifdef _WIN32
    rl_mod_file_result short_result = rl_mod_file_write(s, "x", "1", 1);
    fprintf(stderr, "one-character rename result=%d\n", (int)short_result);
    assert(short_result == RL_MOD_FILE_OK || short_result == RL_MOD_FILE_COMMITTED_UNCERTAIN);
    char x;
    size_t x_bytes;
    assert(rl_mod_file_read(s, "x", &x, 1, &x_bytes) == RL_MOD_FILE_OK && x_bytes == 1 && x == '1');
#endif
    roundtrip(s);
#ifdef TEST_READ_SWAP
    char old[3];
    size_t length;
    replace_on_stat = s;
    assert(rl_mod_file_read(s, "side.bin", old, sizeof old, &length) == RL_MOD_FILE_OK);
    assert(!replace_on_stat && length == 2 && !memcmp(old,"ab",2));
    assert(rl_mod_file_read(s, "side.bin", old, sizeof old, &length) == RL_MOD_FILE_OK);
    assert(length == 3 && !memcmp(old,"new",3));
#endif
    rl_mod_file_scope_close(s);
    assert(rl_mod_file_scope_open(1, &s) == RL_MOD_FILE_OK);
    roundtrip(s);
    rl_mod_file_scope_close(s);
    rl_mod_save_file ev;
    assert(!make_dir("profile"));
    assert(!make_dir("profile/slot"));
    FILE *save = fopen("profile/slot/a", "wb");
    assert(save && fputs("game", save) >= 0 && !fclose(save));
    assert(rl_save_event_init(&ev, (uint64_t[2]){1, 2}, "profile/slot", "a"));

    assert(rl_mod_file_scope_from_save(0, &ev, &s) == RL_MOD_FILE_UNAVAILABLE && !s);
    rl_save_event_committed(&ev, rl_save_parent_open("profile/slot", "a"));
#ifdef TEST_ALLOC_FAILURE
    check_allocations(&ev);
#endif
#ifndef TEST_STABLE_PARENT
    assert(!rename("profile", "published"));
    assert(!make_dir("profile"));
#endif
    assert(rl_mod_file_scope_from_save(0, &ev, &s) == RL_MOD_FILE_OK);
    roundtrip(s);
#ifdef TEST_STABLE_PARENT
    verify_sibling("profile/.relift-mods");
#else
    verify_sibling("published/.relift-mods");
#endif
    assert(rl_mod_file_write(s, "../bad", NULL, 0) == RL_MOD_FILE_INVALID);
    assert(rl_mod_file_write(s, "C:bad", NULL, 0) == RL_MOD_FILE_INVALID);
    rl_mod_file_scope *other = NULL;
    assert(rl_mod_file_scope_from_save(1, &ev, &other) == RL_MOD_FILE_OK);
    char buf[4];
    size_t n = 0;
    assert(rl_mod_file_read(other, "side.bin", buf, sizeof buf, &n) == RL_MOD_FILE_NOT_FOUND);
    rl_mod_file_scope_close(other);
    rl_mod_save_file forged = ev;
    forged.user_id[0]++;
    assert(rl_mod_file_scope_from_save(0, &forged, &other) == RL_MOD_FILE_UNAVAILABLE && !other);
    for (int i = 0; i < 40; i++) {
        forged.generation = rl_save_event_generation();
        rl_save_event_committed(&forged, NULL);
    }
    assert(rl_mod_file_scope_from_save(0, &ev, &other) == RL_MOD_FILE_UNAVAILABLE && !other);
    assert(rl_mod_file_read(s, "side.bin", buf, sizeof buf, &n) == RL_MOD_FILE_OK && n == 2 && !memcmp(buf, "ab", 2));
    rl_mod_file_scope_close(s);
    assert(!rl_save_parent_open("profile", "../outside"));
    assert(!rl_save_parent_open("missing/slot", "child"));
#ifndef _WIN32
    assert(!symlink("published", "link"));
    assert(!rl_save_parent_open("link/slot", "a"));
#endif
    ev.path[0] = 'X';
    assert(rl_mod_file_scope_from_save(0, &ev, &s) == RL_MOD_FILE_UNAVAILABLE && !s);

#ifdef TEST_JOURNAL
    rl_save_mount *mount = NULL;
    assert(!rl_save_open("profile/journal", RL_SAVE_JOURNALED, &mount));
    char game[512];
    snprintf(game, sizeof game, "%s/main", rl_save_root(mount));
    FILE *f = fopen(game, "wb");
    assert(f && fputs("save1", f) >= 0 && !fclose(f));
    assert(!rl_save_commit(mount));
    assert(rl_save_event_init(&ev, (uint64_t[2]){1, 2}, "profile/journal", "main"));
    ev.generation = rl_save_event_generation();
    rl_save_event_committed(&ev, rl_save_parent_open("profile/journal", "main"));
    assert(rl_mod_file_scope_from_save(0, &ev, &s) == RL_MOD_FILE_OK);
#ifdef TEST_OVERLAP
    f = fopen(game, "wb");
    assert(f && fputs("save2", f) >= 0 && !fclose(f));
    pthread_condattr_t clock;
    assert(!pthread_condattr_init(&clock));
    assert(!pthread_condattr_setclock(&clock, CLOCK_MONOTONIC));
    assert(!pthread_cond_init(&overlap_changed, &clock));
    assert(!pthread_condattr_destroy(&clock));
    overlap_state = ARMED;
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, commit_thread, mount));
    assert(!pthread_mutex_lock(&overlap_lock));
    wait_for_overlap(PAUSED, "journal did not reach the renameat publication gate");
    assert(!pthread_mutex_unlock(&overlap_lock));
    expect_save_bytes("profile/.journal.old/main", "save1");
    expect_save_bytes("profile/.journal.new/main", "save2");
    assert(access("profile/journal", F_OK) == -1 && errno == ENOENT);
#endif
    roundtrip(s);
#ifdef TEST_OVERLAP
    assert(!pthread_mutex_lock(&overlap_lock));
    assert(overlap_state == PAUSED);
    advance_overlap(RESUME);
    wait_for_overlap(FINISHED, "journal did not finish after the sidecar write");
    assert(!pthread_mutex_unlock(&overlap_lock));
    assert(!pthread_join(thread, NULL));
    assert(!overlap_result);
    assert(!pthread_cond_destroy(&overlap_changed));
    expect_save_bytes("profile/journal/main", "save2");
    assert(access("profile/.journal.old", F_OK) == -1 && errno == ENOENT);
    assert(rl_mod_file_read(s, "side.bin", buf, sizeof buf, &n) == RL_MOD_FILE_OK && n == 2 &&
           !memcmp(buf, "ab", 2) && "sidecar must survive overlapping journal publication");
#endif
    rl_mod_file_scope_close(s);
    verify_sibling("profile/.relift-mods");
#ifndef TEST_OVERLAP
    f = fopen(game, "wb");
    assert(f && fputs("save2", f) >= 0 && !fclose(f));
#ifdef TEST_RECOVERY
    rl_save_set_fault(2);
    assert(rl_save_commit(mount) != 0);
    rl_save_close(mount);
    assert(!rl_save_open("profile/journal", RL_SAVE_JOURNALED, &mount));
#else
    assert(!rl_save_commit(mount));
#endif
#endif
    for (int iteration=0;iteration<8;iteration++) {
        assert(!rl_save_commit(mount));
        verify_sibling("profile/.relift-mods");
        ev.generation=rl_save_event_generation();
        rl_save_event_committed(&ev,rl_save_parent_open("profile/journal","main"));
        assert(rl_mod_file_scope_from_save(0,&ev,&s)==RL_MOD_FILE_OK);
        assert(rl_mod_file_read(s,"side.bin",buf,sizeof buf,&n)==RL_MOD_FILE_OK && n==2 && !memcmp(buf,"ab",2));
        rl_mod_file_scope_close(s);
    }
    rl_save_close(mount);
#endif
#ifdef TEST_STAGE_VISIBILITY
    puts("old sidecar remained visible during each staged replacement");
#endif
#ifdef TEST_FORCE_NT_PLAIN
    printf("legacy NT rename published %u times after all extended paths were rejected\n", test_nt_plain);
#endif
    puts("mod file roundtrip passed");
}