#include "orbis.h"
#include "runner.h"
#include "save_journal.h"
#include <relift/settings.h>

#ifndef _WIN32
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

enum { RECORD = 0x404000, DESC = RECORD + 64, OUTPUT = RECORD + 128, BUFFER = RECORD + 192,
       PARAM = RECORD + 0x800, PARAM_SIZE = 1328, UNMAPPED = 0x504000 };
#define NOT_READY UINT32_C(0x809f0012)
static const char setup_name[] = "sceSaveDataSetupSaveDataMemory2";
static const char get_name[] = "sceSaveDataGetSaveDataMemory2";
static const char set_name[] = "sceSaveDataSetSaveDataMemory2";
static const char sync_name[] = "sceSaveDataSyncSaveDataMemory";
static const char event_name[] = "sceSaveDataGetEventResult";
static jmp_buf stopped;
static const char *want_name, *want_reason;
static bool matched;

static void capture_stop(const char *kind, const char *detail)
{
    matched = !strcmp(kind, "orbis-save-data") && strstr(detail, want_name) && strstr(detail, want_reason);
    if (!matched)
        fprintf(stderr, "expected %s: %s; received %s: %s\n", want_name, want_reason, kind, detail);
    longjmp(stopped, 1);
}

static uint64_t call(const char *name, uint64_t arg, uint64_t output)
{
    for (size_t i = 0; i < rl_orbis_hle_count; ++i) {
        const rl_orbis_hle *h = &rl_orbis_hle_table[i];
        if (!strcmp(name, h->name)) {
            if (h->profiles == RL_ORBIS_HLE_PS5 && h->library && !strcmp(h->library, "libSceSaveData_native"))
                return h->fn(&(rl_orbis_call){ .a = {arg, output} });
            fprintf(stderr, "wrong HLE profile or library: %s\n", name);
            return UINT64_MAX;
        }
    }
    fprintf(stderr, "missing HLE row: %s\n", name);
    return UINT64_MAX;
}

static void expect_stop(const char *name, uint64_t arg, uint64_t output, const char *reason)
{
    want_name = name;
    want_reason = reason;
    matched = false;
    rl_orbis_set_stop_hook(capture_stop);
    if (!setjmp(stopped))
        (void)call(name, arg, output);
    rl_orbis_set_stop_hook(NULL);
    CHECK(matched);
}

static void select_title(const char *title)
{
    rl_orbis_download_mount_configure(title, 0);
    CHECK_EQ(call("sceSaveDataInitialize3", 0, 0), 0);
}

static void start(const char *root, const char *title)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(RECORD, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
    rl_settings_declare_runtime();
    CHECK_EQ(rl_settings_set("save.dir", root), RL_SETTING_OK);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "unrelated,save-memory,other", 1), 0);
    select_title(title);
}

static void setup_record(uint32_t user, uint32_t slot, uint64_t length)
{
    unsigned char record[64] = {0};
    rl_st32(record, 4, user);
    rl_st64(record, 8, length);
    rl_st32(record, 40, slot);
    CHECK(rl_orbis_write(RECORD, record, sizeof record));
}

static uint64_t setup(uint32_t user, uint32_t slot)
{
    setup_record(user, slot, 16);
    const uint64_t untouched = UINT64_MAX;
    uint8_t result[8];
    if (!rl_orbis_write(OUTPUT, &untouched, sizeof untouched) || call(setup_name, RECORD, OUTPUT) ||
        !rl_orbis_read(OUTPUT, result, sizeof result))
        return UINT64_MAX;
    return rl_ld64(result, 0);
}

static void data_record(bool set, uint32_t user, uint32_t slot, uint64_t ptr, uint64_t length, uint64_t offset)
{
    uint8_t record[64] = {0}, desc[64] = {0};
    rl_st32(record, 0, user);
    rl_st64(record, 8, DESC);
    rl_st32(record, 32, set ? 1 : slot);
    if (set)
        rl_st32(record, 36, slot);
    rl_st64(desc, 0, ptr);
    rl_st64(desc, 8, length);
    rl_st64(desc, 16, offset);
    CHECK(rl_orbis_write(RECORD, record, sizeof record));
    CHECK(rl_orbis_write(DESC, desc, sizeof desc));
}

static void write_payload(uint32_t user, uint32_t slot, uint8_t value)
{
    data_record(true, user, slot, BUFFER, 1, 7);
    CHECK(rl_orbis_write(BUFFER, &value, 1));
    CHECK_EQ(call(set_name, RECORD, 0), 0);
}

static void check_payload(uint32_t user, uint32_t slot, uint8_t value)
{
    data_record(false, user, slot, BUFFER + 1, 3, 6);
    uint8_t bytes[] = {0xa5, 0xa5, 0xa5, 0xa5, 0xa5};
    CHECK(rl_orbis_write(BUFFER, bytes, sizeof bytes));
    CHECK_EQ(call(get_name, RECORD, 0), 0);
    CHECK(rl_orbis_read(BUFFER, bytes, sizeof bytes));
    const uint8_t expected[] = {0xa5, 0, value, 0, 0xa5};
    CHECK(!memcmp(bytes, expected, sizeof bytes));
}

TEST(orbis_save_memory_setup_write_and_reopen_isolate_user_slot_title)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-memoryXXXXXX"));
    char *root = realpath(dir.path, NULL);
    CHECK(root);
    start(root, "TEST00001");
    data_record(false, 1, 2, BUFFER, 3, 6);
    CHECK_EQ(call(get_name, RECORD, 0), NOT_READY);
    const uint8_t guard[3] = {1, 2, 3};
    CHECK(rl_orbis_write(BUFFER, guard, sizeof guard));
    CHECK_EQ(call(get_name, RECORD, 0), NOT_READY);
    uint8_t actual[3];
    CHECK(rl_orbis_read(BUFFER, actual, sizeof actual));
    CHECK(!memcmp(actual, guard, sizeof actual));
    CHECK_EQ(setup(1, 2), 0);
    check_payload(1, 2, 0);
    write_payload(1, 2, 0x47);
    CHECK_EQ(setup(1, 3), 0);
    write_payload(1, 3, 0x65);
    CHECK_EQ(setup(2, 2), 0);
    write_payload(2, 2, 0x83);
    uint8_t sync[40] = {0};
    rl_st32(sync, 0, 1);
    rl_st32(sync, 4, 2);
    CHECK(rl_orbis_write(RECORD, sync, sizeof sync));
    expect_stop(sync_name, RECORD, 0, "nonzero sync slot event");
    select_title("TEST00002");
    data_record(false, 1, 2, BUFFER, 3, 6);
    CHECK_EQ(call(get_name, RECORD, 0), NOT_READY);
    CHECK_EQ(setup(1, 2), 0);
    write_payload(1, 2, 0x81);
    select_title("TEST00001");
    CHECK_EQ(setup(1, 2), 16);
    check_payload(1, 2, 0x47);
    check_payload(1, 3, 0x65);
    check_payload(2, 2, 0x83);
    free(root);
}

TEST(orbis_save_memory_recovers_before_and_after_commit)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-memoryXXXXXX"));
    char *root = realpath(dir.path, NULL);
    CHECK(root);
    start(root, "TEST00001");
    CHECK_EQ(setup(1, 0), 0);
    write_payload(1, 0, 0x57);
    const int phases[] = {-1, 1, 2, 4};
    for (size_t i = 0; i < sizeof phases / sizeof phases[0]; ++i) {
        pid_t pid = fork();
        CHECK(pid >= 0);
        uint8_t value = (uint8_t)(0x69 + i);
        if (!pid) {
            data_record(true, 1, 0, BUFFER, 1, 7);
            if (!rl_orbis_write(BUFFER, &value, 1))
                _exit(2);
            rl_save_set_fault(phases[i]);
            expect_stop(set_name, RECORD, 0, "host save commit failed");
            _exit(matched ? 0 : 1);
        }
        int status;
        CHECK_EQ(waitpid(pid, &status, 0), pid);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        select_title("TEST00001");
        CHECK_EQ(setup(1, 0), 16);
        check_payload(1, 0, phases[i] >= 2 ? value : 0x57);
    }
    free(root);
}

static void param_pointer(bool include_data)
{
    uint8_t ptr[8];
    rl_st64(ptr, 0, PARAM);
    CHECK(rl_orbis_write(RECORD + 16, ptr, sizeof ptr));
    if (!include_data) {
        memset(ptr, 0, sizeof ptr);
        CHECK(rl_orbis_write(RECORD + 8, ptr, sizeof ptr));
        CHECK(rl_orbis_write(RECORD + 32, ptr, 4));
    }
}

TEST(orbis_save_memory_never_upgrades_payload_only_slots)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-legacyXXXXXX"));
    char *root = realpath(dir.path, NULL);
    CHECK(root);
    start(root, "TEST00001");
    CHECK_EQ(setup(1, 0), 0);
    write_payload(1, 0, 0x48);
    char options[4096];
    CHECK(snprintf(options, sizeof options, "%s/ps5-TEST00001/save-memory/u00000001-s00000000/options.bin", root) < (int)sizeof options);
    CHECK_EQ(unlink(options), 0);
    CHECK_EQ(setup(1, 0), 16);
    CHECK(access(options, F_OK) != 0);
    setup_record(1, 0, 16);
    uint8_t flags = 1;
    CHECK(rl_orbis_write(RECORD, &flags, 1));
    expect_stop(setup_name, RECORD, OUTPUT, "legacy save options");
    CHECK(access(options, F_OK) != 0);
    check_payload(1, 0, 0x48);
    free(root);
}

TEST(orbis_save_memory_initial_param_is_create_only)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-initialXXXXXX"));
    char *root = realpath(dir.path, NULL);
    CHECK(root);
    start(root, "TEST00001");
    setup_record(1, 0, 16);
    uint8_t flags = 1, ptr[8], initial[PARAM_SIZE] = "First title", readback[PARAM_SIZE];
    rl_st64(ptr, 0, PARAM);
    rl_st64(initial, 1288, UINT64_MAX);
    CHECK(rl_orbis_write(RECORD, &flags, 1));
    CHECK(rl_orbis_write(RECORD + 24, ptr, sizeof ptr));
    CHECK(rl_orbis_write(PARAM, initial, sizeof initial));
    want_name = setup_name;
    want_reason = "setup param";
    rl_orbis_set_stop_hook(capture_stop);
    volatile bool accepted = false;
    if (!setjmp(stopped))
        accepted = call(setup_name, RECORD, OUTPUT) == 0;
    rl_orbis_set_stop_hook(NULL);
    CHECK(accepted);
    uint8_t size[8];
    CHECK(rl_orbis_read(OUTPUT, size, sizeof size));
    CHECK_EQ(rl_ld64(size, 0), 0);
    select_title("TEST00001");
    CHECK(rl_orbis_write(PARAM, "Later title", 12));
    CHECK_EQ(call(setup_name, RECORD, OUTPUT), 0);
    CHECK(rl_orbis_read(OUTPUT, size, sizeof size));
    CHECK_EQ(rl_ld64(size, 0), 16);
    data_record(false, 1, 0, BUFFER, 1, 0);
    param_pointer(false);
    CHECK_EQ(call(get_name, RECORD, 0), 0);
    CHECK(rl_orbis_read(PARAM, readback, sizeof readback));
    rl_st64(initial, 1288, 0);
    CHECK(!memcmp(initial, readback, sizeof initial));
    setup_record(1, 1, 16);
    CHECK(rl_orbis_write(RECORD, &flags, 1));
    CHECK(rl_orbis_write(RECORD + 24, ptr, sizeof ptr));
    memset(initial, 'x', 128);
    CHECK(rl_orbis_write(PARAM, initial, sizeof initial));
    expect_stop(setup_name, RECORD, OUTPUT, "invalid setup param");
    CHECK_EQ(setup(1, 1), 0);
    free(root);
}

#ifdef __linux__
#include <errno.h>
#include <limits.h>
#include <sys/stat.h>

static _Thread_local unsigned crash_after;
static _Thread_local bool fail_parent_sync;
static _Thread_local const char *fail_stage_sync;
static _Thread_local struct stat parent_stat;

void orbis_test_save_mutation(void);
void orbis_test_save_mutation(void)
{
    if (crash_after && !--crash_after)
        _exit(77);
}

int __real_fsync(int fd);
int __wrap_fsync(int fd);
int __wrap_fsync(int fd)
{
    struct stat item, stage;
    if (fail_stage_sync && !fstat(fd, &item) && S_ISDIR(item.st_mode) && !stat(fail_stage_sync, &stage) &&
        item.st_dev == stage.st_dev && item.st_ino == stage.st_ino) {
        errno = EIO;
        return -1;
    }
    if (fail_parent_sync && !fstat(fd, &item) && item.st_dev == parent_stat.st_dev && item.st_ino == parent_stat.st_ino) {
        errno = EIO;
        return -1;
    }
    int rc = __real_fsync(fd);
    if (!rc)
        orbis_test_save_mutation();
    return rc;
}

ssize_t __real_write(int fd, const void *bytes, size_t size);
ssize_t __wrap_write(int fd, const void *bytes, size_t size);
ssize_t __wrap_write(int fd, const void *bytes, size_t size)
{
    ssize_t rc = __real_write(fd, bytes, size);
    orbis_test_save_mutation();
    return rc;
}

size_t __real_fwrite(const void *bytes, size_t size, size_t n, FILE *stream);
size_t __wrap_fwrite(const void *bytes, size_t size, size_t n, FILE *stream);
size_t __wrap_fwrite(const void *bytes, size_t size, size_t n, FILE *stream)
{
    size_t rc = __real_fwrite(bytes, size, n, stream);
    orbis_test_save_mutation();
    return rc;
}

int __real_fputc(int c, FILE *stream);
int __wrap_fputc(int c, FILE *stream);
int __wrap_fputc(int c, FILE *stream)
{
    int rc = __real_fputc(c, stream);
    orbis_test_save_mutation();
    return rc;
}

int __real_fclose(FILE *stream);
int __wrap_fclose(FILE *stream);
int __wrap_fclose(FILE *stream)
{
    int rc = __real_fclose(stream);
    orbis_test_save_mutation();
    return rc;
}

int __real_mkdirat(int fd, const char *name, mode_t mode);
int __wrap_mkdirat(int fd, const char *name, mode_t mode);
int __wrap_mkdirat(int fd, const char *name, mode_t mode)
{
    int rc = __real_mkdirat(fd, name, mode);
    orbis_test_save_mutation();
    return rc;
}

int __real_renameat(int src, const char *before, int dst, const char *after);
int __wrap_renameat(int src, const char *before, int dst, const char *after);
int __wrap_renameat(int src, const char *before, int dst, const char *after)
{
    int rc = __real_renameat(src, before, dst, after);
    orbis_test_save_mutation();
    return rc;
}

int __real_unlinkat(int fd, const char *name, int flags);
int __wrap_unlinkat(int fd, const char *name, int flags);
int __wrap_unlinkat(int fd, const char *name, int flags)
{
    int rc = __real_unlinkat(fd, name, flags);
    orbis_test_save_mutation();
    return rc;
}

TEST(orbis_save_memory_requires_durable_parents)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-parentXXXXXX"));
    char *root = realpath(dir.path, NULL);
    CHECK(root);
    start(root, "TEST00001");
    CHECK_EQ(stat(root, &parent_stat), 0);
    setup_record(1, 0, 16);
    uint8_t guard = 0xa5, result;
    CHECK(rl_orbis_write(OUTPUT, &guard, 1));
    fail_parent_sync = true;
    expect_stop(setup_name, RECORD, OUTPUT, "host save root/title unavailable");
    fail_parent_sync = false;
    CHECK(rl_orbis_read(OUTPUT, &result, 1));
    CHECK_EQ(result, guard);
    CHECK_EQ(setup(1, 0), 0);
    write_payload(1, 0, 0x67);
    uint8_t sync[40] = {1};
    CHECK(rl_orbis_write(RECORD, sync, sizeof sync));
    fail_parent_sync = true;
    expect_stop(sync_name, RECORD, 0, "host save root/title unavailable");
    fail_parent_sync = false;
    CHECK_EQ(call(event_name, 0, PARAM), UINT32_C(0x809f0008));
    check_payload(1, 0, 0x67);
    free(root);
}

TEST(orbis_save_memory_stage_flush_failure_keeps_old_generation)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-stageXXXXXX"));
    char *root = realpath(dir.path, NULL);
    CHECK(root);
    start(root, "TEST00001");
    char stage[PATH_MAX];
    CHECK(snprintf(stage, sizeof stage, "%s/ps5-TEST00001/save-memory/.u00000001-s00000000.new", root) < (int)sizeof stage);
    free(root);
    CHECK_EQ(setup(1, 0), 0);
    write_payload(1, 0, 0x43);
    data_record(true, 1, 0, BUFFER, 1, 7);
    uint8_t next = 0x64;
    CHECK(rl_orbis_write(BUFFER, &next, 1));
    fail_stage_sync = stage;
    expect_stop(set_name, RECORD, 0, "host save commit failed");
    fail_stage_sync = NULL;
    check_payload(1, 0, 0x43);
    write_payload(1, 0, next);
    check_payload(1, 0, next);
}

static void crash_at_each_mutation(bool update)
{
    unsigned step;
    for (step = 1; step <= 128; ++step) {
        T_SCOPED_DIR(dir);
        CHECK(t_scoped_dir_make(&dir, "orbis-crashXXXXXX"));
        char *root = realpath(dir.path, NULL);
        CHECK(root);
        CHECK_EQ(rl_settings_set("save.dir", root), RL_SETTING_OK);
        free(root);
        setup_record(1, 0, 16);
        uint8_t flags = 1, next[PARAM_SIZE] = "Next", payload = 0x63;
        CHECK(rl_orbis_write(RECORD, &flags, 1));
        if (update) {
            CHECK_EQ(call(setup_name, RECORD, 0), 0);
            write_payload(1, 0, 0x41);
            data_record(true, 1, 0, BUFFER, 1, 7);
            param_pointer(true);
            CHECK(rl_orbis_write(PARAM, next, sizeof next));
            CHECK(rl_orbis_write(BUFFER, &payload, 1));
        }
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (!pid) {
            crash_after = step;
            uint64_t reply = call(update ? set_name : setup_name, RECORD, 0);
            _exit(reply ? 2 : 0);
        }
        int status;
        CHECK_EQ(waitpid(pid, &status, 0), pid);
        CHECK(WIFEXITED(status));
        bool completed = WEXITSTATUS(status) == 0;
        CHECK(completed || WEXITSTATUS(status) == 77);
        select_title("TEST00001");
        data_record(false, 1, 0, BUFFER, 1, 7);
        param_pointer(true);
        uint64_t result = call(get_name, RECORD, 0);
        if (!update && !completed && result == NOT_READY)
            continue;
        CHECK_EQ(result, 0);
        uint8_t got[PARAM_SIZE], byte;
        CHECK(rl_orbis_read(PARAM, got, sizeof got));
        CHECK(rl_orbis_read(BUFFER, &byte, 1));
        bool published = update && byte == payload;
        CHECK_EQ(byte, published ? payload : update ? 0x41 : 0);
        uint8_t initial[PARAM_SIZE] = "Saved Data";
        if (update)
            rl_st64(got, 1288, 0);
        CHECK(!memcmp(got, published ? next : initial, sizeof got));
        if (completed) {
            CHECK(!update || published);
            break;
        }
    }
    CHECK(step > 15 && step <= 128);
    fprintf(stderr, "save crash boundaries update=%d stops=%u\n", update, step - 1);
}

TEST(orbis_save_memory_crash_after_every_mutation)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-crash-startXXXXXX"));
    char *root = realpath(dir.path, NULL);
    CHECK(root);
    start(root, "TEST00001");
    free(root);
    crash_at_each_mutation(false);
    crash_at_each_mutation(true);
}
#endif

TEST(orbis_save_memory_refuses_damaged_generation)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-memoryXXXXXX"));
    char *root = realpath(dir.path, NULL);
    CHECK(root);
    start(root, "TEST00001");
    setup_record(1, 0, 16);
    uint8_t flags = 1;
    CHECK(rl_orbis_write(RECORD, &flags, 1));
    CHECK_EQ(call(setup_name, RECORD, 0), 0);
    write_payload(1, 0, 0x59);
    char data[4096], param[4096];
    CHECK(snprintf(data, sizeof data, "%s/ps5-TEST00001/save-memory/u00000001-s00000000/memory.bin", root) < (int)sizeof data);
    CHECK(snprintf(param, sizeof param, "%s/ps5-TEST00001/save-memory/u00000001-s00000000/param.bin", root) < (int)sizeof param);
    CHECK_EQ(truncate(param, 1), 0);
    uint8_t sync[40] = {1};
    CHECK(rl_orbis_write(RECORD, sync, sizeof sync));
    expect_stop(sync_name, RECORD, 0, "host backing param invalid");
    CHECK_EQ(call(event_name, 0, PARAM), UINT32_C(0x809f0008));
    uint8_t guard = 0xa5, out;
    data_record(false, 1, 0, BUFFER, 1, 7);
    CHECK(rl_orbis_write(BUFFER, &guard, 1));
    expect_stop(get_name, RECORD, 0, "host backing param invalid");
    CHECK(rl_orbis_read(BUFFER, &out, 1));
    CHECK_EQ(out, guard);
    data_record(true, 1, 0, BUFFER, 1, 7);
    param_pointer(true);
    uint8_t replacement[PARAM_SIZE] = "Replacement";
    CHECK(rl_orbis_write(PARAM, replacement, sizeof replacement));
    expect_stop(set_name, RECORD, 0, "host backing param invalid");
    FILE *f = fopen(data, "rb");
    CHECK(f);
    CHECK_EQ(fseek(f, 7, SEEK_SET), 0);
    CHECK_EQ(fgetc(f), 0x59);
    CHECK_EQ(fclose(f), 0);
    setup_record(1, 0, 16);
    CHECK(rl_orbis_write(RECORD, &flags, 1));
    CHECK(rl_orbis_write(OUTPUT, &guard, 1));
    expect_stop(setup_name, RECORD, OUTPUT, "host backing param invalid");
    char options[4096];
    CHECK(snprintf(options, sizeof options, "%s/ps5-TEST00001/save-memory/u00000001-s00000000/options.bin", root) < (int)sizeof options);
    CHECK_EQ(unlink(options), 0);
    expect_stop(setup_name, RECORD, OUTPUT, "host backing param without SET_PARAM");
    CHECK_EQ(truncate(data, 0), 0);
    expect_stop(setup_name, RECORD, OUTPUT, "host backing size invalid");
    CHECK_EQ(unlink(data), 0);
    expect_stop(setup_name, RECORD, OUTPUT, "host backing data missing");
    CHECK(access(data, F_OK) != 0);
    CHECK(rl_orbis_read(OUTPUT, &out, 1));
    CHECK_EQ(out, guard);
    free(root);
}

TEST(orbis_save_memory_get_setup_get_and_transactional_param)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-memoryXXXXXX"));
    char *root = realpath(dir.path, NULL);
    CHECK(root);
    start(root, "TEST00001");
    data_record(false, 1, 0, BUFFER, 368, 0);
    CHECK_EQ(call(get_name, RECORD, 0), NOT_READY);
    setup_record(1, 0, 2097152);
    const uint8_t flags = 3;
    CHECK(rl_orbis_write(RECORD, &flags, 1));
    CHECK_EQ(call(setup_name, RECORD, 0), 0);
    data_record(false, 1, 0, BUFFER, 368, 0);
    CHECK_EQ(call(get_name, RECORD, 0), 0);
    uint8_t zero[368] = {0}, output[368];
    CHECK(rl_orbis_read(BUFFER, output, sizeof output));
    CHECK(!memcmp(zero, output, sizeof zero));

    uint8_t param[PARAM_SIZE] = "Authored title";
    rl_st32(param, 1280, 0x1234);
    rl_st64(param, 1288, UINT64_MAX);
    data_record(true, 1, 0, BUFFER, 1, 7);
    param_pointer(true);
    const uint8_t expected = 0x4f;
    CHECK(rl_orbis_write(BUFFER, &expected, 1));
    CHECK(rl_orbis_write(PARAM, param, sizeof param));
    CHECK_EQ(call(set_name, RECORD, 0), 0);
    data_record(false, 1, 0, BUFFER, 1, 7);
    param_pointer(true);
    CHECK_EQ(call(get_name, RECORD, 0), 0);
    CHECK(rl_orbis_read(PARAM, param, sizeof param));
    CHECK(!strcmp((const char *)param, "Authored title"));
    CHECK_EQ(rl_ld32(param, 1280), 0x1234);
    CHECK(rl_ld64(param, 1288) > 0 && rl_ld64(param, 1288) < INT64_MAX);

    data_record(true, 1, 0, BUFFER, 1, 7);
    param_pointer(false);
    param[0] = 'Y';
    CHECK(rl_orbis_write(PARAM, param, sizeof param));
    CHECK_EQ(call(set_name, RECORD, 0), 0);
    data_record(false, 1, 0, BUFFER, 1, 7);
    param_pointer(false);
    CHECK_EQ(call(get_name, RECORD, 0), 0);
    CHECK(rl_orbis_read(PARAM, param, sizeof param));
    CHECK_EQ(param[0], 'Y');
    check_payload(1, 0, expected);

    data_record(true, 1, 0, BUFFER, 1, 7);
    param_pointer(true);
    const uint8_t replacement = 0x56;
    CHECK(rl_orbis_write(BUFFER, &replacement, 1));
    param[0] = 'Z';
    CHECK(rl_orbis_write(PARAM, param, sizeof param));
    rl_save_set_fault(1);
    expect_stop(set_name, RECORD, 0, "host save commit failed");
    select_title("TEST00001");
    data_record(false, 1, 0, BUFFER, 1, 7);
    param_pointer(true);
    CHECK_EQ(call(get_name, RECORD, 0), 0);
    CHECK(rl_orbis_read(PARAM, param, sizeof param));
    CHECK_EQ(param[0], 'Y');
    check_payload(1, 0, expected);

    data_record(true, 1, 0, BUFFER, 1, 7);
    param_pointer(true);
    CHECK(rl_orbis_write(BUFFER, &replacement, 1));
    param[0] = 'Z';
    CHECK(rl_orbis_write(PARAM, param, sizeof param));
    rl_save_set_fault(2);
    expect_stop(set_name, RECORD, 0, "host save commit failed");
    select_title("TEST00001");
    data_record(false, 1, 0, BUFFER, 1, 7);
    param_pointer(true);
    CHECK_EQ(call(get_name, RECORD, 0), 0);
    CHECK(rl_orbis_read(PARAM, param, sizeof param));
    CHECK_EQ(param[0], 'Z');
    check_payload(1, 0, replacement);
    free(root);
}

TEST(orbis_save_memory_sync_event_only_after_ready_and_polled_once)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-memory-eventXXXXXX"));
    char *root = realpath(dir.path, NULL);
    CHECK(root);
    start(root, "TEST00001");
    uint8_t sync[40] = {0};
    rl_st32(sync, 0, 1);
    CHECK(rl_orbis_write(RECORD, sync, sizeof sync));
    CHECK_EQ(call(sync_name, RECORD, 0), NOT_READY);
    uint8_t guard[106], out[106], event[106] = {0};
    memset(guard, 0xa5, sizeof guard);
    CHECK(rl_orbis_write(PARAM, guard, sizeof guard));
    CHECK_EQ(call(event_name, 0, PARAM + 1), UINT32_C(0x809f0008));
    CHECK(rl_orbis_read(PARAM, out, sizeof out));
    CHECK(!memcmp(guard, out, sizeof out));
    CHECK_EQ(setup(1, 0), 0);
    write_payload(1, 0, 0x37);
    CHECK(rl_orbis_write(RECORD, sync, sizeof sync));
    CHECK_EQ(call(sync_name, RECORD, 0), 0);
    expect_stop(event_name, RECORD, PARAM + 1, "event filter");
    expect_stop(event_name, 0, UNMAPPED, "unmapped event output");
    CHECK_EQ(call(event_name, 0, PARAM + 1), 0);
    CHECK(rl_orbis_read(PARAM, out, sizeof out));
    event[0] = event[sizeof event - 1] = 0xa5;
    rl_st32(event, 1, 3);
    rl_st32(event, 9, 1);
    memcpy(event + 17, "TEST00001", sizeof "TEST00001");
    memcpy(event + 33, "sce_sdmemory", sizeof "sce_sdmemory");
    CHECK(!memcmp(event, out, sizeof out));
    CHECK_EQ(call(event_name, 0, PARAM + 1), UINT32_C(0x809f0008));
    check_payload(1, 0, 0x37);
    free(root);
}

TEST(orbis_save_memory_refuses_unmodeled_fields_before_io)
{
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-memoryXXXXXX"));
    char *root = realpath(dir.path, NULL);
    CHECK(root);
    start(root, "TEST00001");
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "save-memory-extra,[s]ave-memory,fn_00000000", 1), 0);
    setup_record(1, 0, 16);
    expect_stop(setup_name, RECORD, OUTPUT, "save memory setup ABI is not modeled");
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "save-memory", 1), 0);
    expect_stop(setup_name, UNMAPPED, OUTPUT, "unmapped request record");
    expect_stop(setup_name, RECORD, UNMAPPED, "unmapped setup existed size");
    const struct {unsigned offset; const char *reason;} setup_fields[] = {
        {0, "setup flags"}, {16, "setup icon size"}, {24, "setup param"}, {32, "setup icon"}, {63, "setup reserved bits"},
    };
    const uint8_t one = 1;
    for (size_t i = 0; i < sizeof setup_fields / sizeof setup_fields[0]; ++i) {
        setup_record(1, 0, 16);
        uint8_t value = setup_fields[i].offset == 0 ? 4 : 1;
        CHECK(rl_orbis_write(RECORD + setup_fields[i].offset, &value, 1));
        expect_stop(setup_name, RECORD, OUTPUT, setup_fields[i].reason);
    }
    setup_record(1, 0, 0);
    expect_stop(setup_name, RECORD, OUTPUT, "unsupported setup size");
    setup_record(UINT32_MAX, 0, 16);
    expect_stop(setup_name, RECORD, OUTPUT, "unsupported user ID");
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", "unrelated,save-memory,other", 1), 0);
    CHECK_EQ(setup(1, 0), 0);
    setup_record(1, 0, 17);
    expect_stop(setup_name, RECORD, OUTPUT, "setup resize");
    const struct {unsigned offset; uint8_t value; const char *reason;} transfer_fields[] = {
        {4, 1, "request padding"}, {16, 1, "unmapped set param"}, {24, 1, "request icon"},
        {32, 2, "set data count (scatter)"}, {63, 1, "request reserved bits"},
    };
    for (size_t i = 0; i < sizeof transfer_fields / sizeof transfer_fields[0]; ++i) {
        data_record(true, 1, 0, BUFFER, 1, 0);
        CHECK(rl_orbis_write(RECORD + transfer_fields[i].offset, &transfer_fields[i].value, 1));
        expect_stop(set_name, RECORD, 0, transfer_fields[i].reason);
    }
    data_record(false, 1, 0, BUFFER, 1, 0);
    CHECK(rl_orbis_write(DESC + 63, &one, 1));
    expect_stop(get_name, RECORD, 0, "data reserved bits");
    uint8_t invalid[8];
    rl_st64(invalid, 0, UNMAPPED);
    CHECK(rl_orbis_write(RECORD + 8, invalid, sizeof invalid));
    expect_stop(get_name, RECORD, 0, "unmapped data descriptor");
    data_record(false, 1, 0, BUFFER, 1, UINT64_MAX);
    expect_stop(get_name, RECORD, 0, "data offset/length overflow");
    data_record(false, 1, 0, BUFFER, 2, 15);
    expect_stop(get_name, RECORD, 0, "data offset/length exceeds setup size");
    data_record(true, 1, 0, UNMAPPED, 1, 0);
    expect_stop(set_name, RECORD, 0, "unmapped data buffer");
    data_record(false, 1, 0, UNMAPPED, 1, 0);
    expect_stop(get_name, RECORD, 0, "unmapped data buffer");
    uint8_t sync[40] = {0};
    rl_st32(sync, 0, 1);
    sync[8] = 1;
    CHECK(rl_orbis_write(RECORD, sync, sizeof sync));
    expect_stop(sync_name, RECORD, 0, "sync flags");
    sync[8] = 0;
    sync[39] = 1;
    CHECK(rl_orbis_write(RECORD, sync, sizeof sync));
    expect_stop(sync_name, RECORD, 0, "sync reserved bits");
    check_payload(1, 0, 0);
    free(root);
}
#endif
