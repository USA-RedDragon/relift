#include "orbis.h"
#include "runner.h"

#include <relift/settings.h>
#include <stdio.h>
#include <stdlib.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <setjmp.h>
#include <string.h>

static const uint64_t data = UINT64_C(0x404000);
static const uint64_t descriptor = UINT64_C(0x404100);
static const uint64_t buffer = UINT64_C(0x404200);
static jmp_buf stopped;
static const char *expected;
static bool named;

static const rl_orbis_hle *save_find(const char *name)
{
    for (size_t i = 0; i < rl_orbis_hle_count; ++i)
        if (!strcmp(name, rl_orbis_hle_table[i].name))
            return &rl_orbis_hle_table[i];
    return NULL;
}

static void catch_stop(const char *kind, const char *text)
{
    named = !strcmp(kind, "orbis-save-data") && strstr(text, expected) != NULL;
    if (!strcmp(expected, "sceSaveDataDirNameSearch"))
        named = named && ((strstr(text, "init=") && strstr(text, "counts=")) || strstr(text, "damaged or unreadable save directory metadata"));
    longjmp(stopped, 1);
}

static void check_stop(const rl_orbis_hle *h, rl_orbis_call k)
{
    expected = h->name;
    named = false;
    rl_orbis_set_stop_hook(catch_stop);
    if (!setjmp(stopped))
        (void)h->fn(&k);
    rl_orbis_set_stop_hook(NULL);
    CHECK(named);
}

static void prepare(void)
{
    CHECK_EQ(rl_orbis_init(NULL), 0);
    CHECK_EQ(rl_orbis_map_fixed(data, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE), 0);
}

TEST(orbis_save_refusals_setup_does_not_touch_measured_options)
{
    const rl_orbis_hle *h = save_find("sceSaveDataSetupSaveDataMemory2");
    CHECK(h != NULL);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(h->library && !strcmp(h->library, "libSceSaveData_native"));
    prepare();
    uint64_t options[8] = { UINT64_C(1) << 32, 0x200000 }, after[8];
    CHECK(rl_orbis_write(data, options, sizeof options));
    rl_orbis_call k = { .a = { data } };
    CHECK_EQ(h->fn(&k), UINT32_C(0x809f0001));
    check_stop(h, (rl_orbis_call){ .a = { data, buffer } });
    CHECK(rl_orbis_read(data, after, sizeof after));
    CHECK(!memcmp(options, after, sizeof options));
}

static void check_buffer_refusal(const rl_orbis_hle *h, bool set)
{
    prepare();
    const uint64_t fill = UINT64_C(0xcccccccccccccccc);
    const uint64_t options[8] = { (fill & ~UINT64_C(0xffffffff)) | 1, descriptor, 0, 0,
                                 (fill & ~UINT64_C(0xffffffff)) | set, fill, fill, fill };
    const uint64_t desc[4] = { buffer, set ? 0x10 : 0x400, 0, 0 };
    uint8_t payload[0x400], after_payload[0x400];
    memset(payload, 0xa5, sizeof payload);
    if (set)
        for (uint8_t i = 0; i < 0x10; ++i)
            payload[i] = i;
    CHECK(rl_orbis_write(data, options, sizeof options));
    CHECK(rl_orbis_write(descriptor, desc, sizeof desc));
    CHECK(rl_orbis_write(buffer, payload, desc[1]));
    rl_orbis_call k = { .a = { data } };
    CHECK_EQ(h->fn(&k), UINT32_C(0x809f0001));
    uint64_t after[8];
    CHECK(rl_orbis_read(data, after, sizeof options));
    CHECK(!memcmp(after, options, sizeof options));
    CHECK(rl_orbis_read(descriptor, after, sizeof desc));
    CHECK(!memcmp(after, desc, sizeof desc));
    CHECK(rl_orbis_read(buffer, after_payload, desc[1]));
    CHECK(!memcmp(after_payload, payload, desc[1]));
    check_stop(h, (rl_orbis_call){ .a = { descriptor } });
}

TEST(orbis_save_refusals_get_does_not_synthesize_save_bytes)
{
    const rl_orbis_hle *h = save_find("sceSaveDataGetSaveDataMemory2");
    CHECK(h != NULL);
    rl_orbis_call k = { 0 };
    CHECK_EQ(h->fn(&k), UINT32_C(0x809f0001));
    check_buffer_refusal(h, false);
}

TEST(orbis_save_refusals_set_does_not_write_save_bytes)
{
    const rl_orbis_hle *h = save_find("sceSaveDataSetSaveDataMemory2");
    CHECK(h != NULL);
    check_buffer_refusal(h, true);
}

TEST(orbis_save_init3_accepts_null_repeatedly_without_a_save_root)
{
    const rl_orbis_hle *init = save_find("sceSaveDataInitialize3");
    const rl_orbis_hle *term = save_find("sceSaveDataTerminate");
    const rl_orbis_hle *get = save_find("sceSaveDataGetSaveDataMemory2");
    CHECK(init && term && get);
    CHECK_EQ(init->profiles, RL_ORBIS_HLE_PS5);
    CHECK(init->library && !strcmp(init->library, "libSceSaveData_native"));
    CHECK_EQ(init->nid, UINT64_C(0x4f2c2b14a0a82c66));
    rl_orbis_call k = { .a = { 0, UINT64_MAX, 1, 2, 3, 4 } };
    check_stop(init, (rl_orbis_call){ .a = { 1 } });
    CHECK_EQ(term->fn(&k), UINT32_C(0x809f0001));
    prepare();
    CHECK_EQ(init->fn(&k), 0);
    rl_orbis_call options = { .a = { data } };
    uint8_t bytes[64] = { 0 };
    CHECK(rl_orbis_write(data, bytes, sizeof bytes));
    CHECK_EQ(init->fn(&options), 0);
    bytes[63] = 1;
    CHECK(rl_orbis_write(data, bytes, sizeof bytes));
    check_stop(init, options);
    CHECK_EQ(init->fn(&k), 0);
    check_stop(get, (rl_orbis_call){ 0 });
    check_stop(term, k);
}

#ifndef _WIN32
static void search_success(const rl_orbis_hle *h, rl_orbis_call k)
{
    expected = h->name;
    rl_orbis_set_stop_hook(catch_stop);
    volatile bool success = false;
    if (!setjmp(stopped))
        success = h->fn(&k) == 0;
    rl_orbis_set_stop_hook(NULL);
    CHECK(success);
}

TEST(orbis_save_search_lists_committed_names)
{
    const rl_orbis_hle *h = save_find("sceSaveDataDirNameSearch");
    const rl_orbis_hle *init = save_find("sceSaveDataInitialize3");
    CHECK(h && init);
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-listXXXXXX"));
    prepare();
    rl_settings_declare_runtime();
    char *root = realpath(dir.path, NULL);
    CHECK(root);
    CHECK_EQ(rl_settings_set("save.dir", root), RL_SETTING_OK);
    rl_orbis_download_mount_configure("TEST00001", 0);
    CHECK_EQ(init->fn(&(rl_orbis_call){0}), 0);
    char path[4096];
    const char *dirs[] = {"", "/savedata", "/savedata/1"};
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(snprintf(path, sizeof path, "%s/ps5-TEST00001%s", root, dirs[i]) < (int)sizeof path);
        CHECK_EQ(mkdir(path, 0700), 0);
    }
    uint8_t param[1328] = "Title";
    for (int i = 3; i > 0; --i) {
        CHECK(snprintf(path, sizeof path, "%s/ps5-TEST00001/savedata/1/slot%d", root, i) < (int)sizeof path - 20);
        CHECK_EQ(mkdir(path, 0700), 0);
        strcat(path, "/sce_sys");
        CHECK_EQ(mkdir(path, 0700), 0);
        strcat(path, "/param.bin");
        FILE *f = fopen(path, "wb");
        CHECK(f);
        CHECK_EQ(fwrite(param, 1, sizeof param, f), sizeof param);
        CHECK_EQ(fclose(f), 0);
    }
    free(root);
    uint8_t cond[64] = {1}, out[56] = {42}, got[56], names[65];
    memset(names, 0xa5, sizeof names);
    rl_st64(out, 8, buffer);
    rl_st32(out, 16, 2);
    CHECK(rl_orbis_write(buffer, names, sizeof names));
    CHECK(rl_orbis_write(data, cond, sizeof cond));
    CHECK(rl_orbis_write(descriptor, out, sizeof out));
    rl_orbis_call k = { .a = { data, descriptor } };
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
    check_stop(h, k);
    CHECK_EQ(setenv("RELIFT_ORBIS_ASSUME", h->name, 1), 0);
    search_success(h, k);
    CHECK(rl_orbis_read(descriptor, got, sizeof got));
    CHECK_EQ(rl_ld32(got, 0), 3);
    CHECK_EQ(rl_ld32(got, 20), 2);
    CHECK(rl_orbis_read(buffer, names, sizeof names));
    CHECK(!memcmp(names, "slot1", 6) && !memcmp(names + 32, "slot2", 6));
    CHECK_EQ(names[64], 0xa5);
    rl_st32(cond, 28, 1);
    CHECK(rl_orbis_write(data, cond, sizeof cond));
    search_success(h, k);
    CHECK(rl_orbis_read(buffer, names, sizeof names));
    CHECK(!memcmp(names, "slot3", 6) && !memcmp(names + 32, "slot2", 6));
    rl_st64(out, 8, 0);
    rl_st32(out, 16, 0);
    CHECK(rl_orbis_write(descriptor, out, sizeof out));
    search_success(h, k);
    CHECK(rl_orbis_read(descriptor, got, sizeof got));
    CHECK_EQ(rl_ld32(got, 0), 3);
    CHECK_EQ(rl_ld32(got, 20), 0);
    rl_st32(out, 16, 1);
    rl_st64(out, 8, descriptor + 8);
    CHECK(rl_orbis_write(descriptor, out, sizeof out));
    check_stop(h, k);
    rl_st64(out, 8, buffer);
    CHECK(rl_orbis_write(descriptor, out, sizeof out));
    CHECK_EQ(truncate(path, 1), 0);
    check_stop(h, k);
    CHECK(rl_orbis_read(descriptor, got, sizeof got));
    CHECK(!memcmp(got, out, sizeof out));
    CHECK_EQ(unlink(path), 0);
    CHECK_EQ(symlink("/dev/null", path), 0);
    check_stop(h, k);
    CHECK_EQ(unsetenv("RELIFT_ORBIS_ASSUME"), 0);
}

TEST(orbis_save_search_reports_only_empty_local_storage)
{
    const rl_orbis_hle *h = save_find("sceSaveDataDirNameSearch");
    const rl_orbis_hle *init = save_find("sceSaveDataInitialize3");
    CHECK(h && init);
    CHECK_EQ(h->profiles, RL_ORBIS_HLE_PS5);
    CHECK(h->library && !strcmp(h->library, "libSceSaveData_native"));
    CHECK_EQ(h->nid, UINT64_C(0x7722219d7abfd123));
    T_SCOPED_DIR(dir);
    CHECK(t_scoped_dir_make(&dir, "orbis-searchXXXXXX"));
    prepare();
    rl_settings_declare_runtime();
    char *canonical = realpath(dir.path, NULL);
    CHECK(canonical != NULL);
    CHECK_EQ(rl_settings_set("save.dir", canonical), RL_SETTING_OK);
    free(canonical);
    uint64_t cond[8] = {1}, out[8] = {42, buffer, (UINT64_C(7) << 32) | 1, 0, 0, 0, 0, UINT64_MAX};
    uint64_t after[8], guard = UINT64_MAX;
    CHECK(rl_orbis_write(data, cond, sizeof cond));
    CHECK(rl_orbis_write(descriptor, out, sizeof out));
    CHECK(rl_orbis_write(buffer, &guard, sizeof guard));
    rl_orbis_call k = { .a = { data, descriptor } };
    rl_orbis_download_mount_configure("TEST00001", 0);
    check_stop(h, k);
    rl_orbis_download_mount_configure(NULL, 0);
    CHECK_EQ(init->fn(&(rl_orbis_call){0}), 0);
    check_stop(h, k);
    rl_orbis_download_mount_configure("TEST00001", 0);
    CHECK_EQ(h->fn(&k), 0);
    out[0] = 0;
    out[2] = 1;
    CHECK(rl_orbis_read(descriptor, after, sizeof after));
    CHECK(!memcmp(after, out, sizeof after));
    CHECK(rl_orbis_read(buffer, &guard, sizeof guard));
    CHECK_EQ(guard, UINT64_MAX);
    char title[1024], saves[1024], user[1024], slot[1024];
    snprintf(title, sizeof title, "%s/ps5-TEST00001", dir.path);
    snprintf(saves, sizeof saves, "%s/ps5-TEST00001/savedata", dir.path);
    snprintf(user, sizeof user, "%s/ps5-TEST00001/savedata/1", dir.path);
    snprintf(slot, sizeof slot, "%s/ps5-TEST00001/savedata/1/slot", dir.path);
    CHECK_EQ(mkdir(title, 0700), 0);
    CHECK_EQ(h->fn(&k), 0);
    CHECK_EQ(mkdir(saves, 0700), 0);
    CHECK_EQ(h->fn(&k), 0);
    CHECK_EQ(symlink(dir.path, user), 0);
    check_stop(h, k);
    CHECK_EQ(unlink(user), 0);
    CHECK_EQ(mkdir(user, 0700), 0);
    CHECK_EQ(h->fn(&k), 0);
    uint8_t pattern[32];
    memset(pattern, 'x', sizeof pattern);
    cond[2] = data + RL_ORBIS_PAGE;
    cond[3] = UINT64_C(1) << 32;
    CHECK(rl_orbis_write(data, cond, sizeof cond));
    check_stop(h, k);
    cond[2] -= sizeof pattern;
    CHECK(rl_orbis_write(data, cond, sizeof cond));
    CHECK(rl_orbis_write(cond[2], pattern, sizeof pattern));
    check_stop(h, k);
    pattern[31] = 0;
    CHECK(rl_orbis_write(cond[2], pattern, sizeof pattern));
    cond[2] += 30;
    CHECK(rl_orbis_write(data, cond, sizeof cond));
    check_stop(h, k);
    cond[2] -= 30;
    CHECK(rl_orbis_write(data, cond, sizeof cond));
    out[0] = 11;
    out[2] = (UINT64_C(3) << 32) | 1;
    out[3] = buffer + 64;
    CHECK(rl_orbis_write(descriptor, out, sizeof out));
    CHECK_EQ(h->fn(&k), 0);
    out[0] = 0;
    out[2] = 1;
    CHECK(rl_orbis_read(descriptor, after, sizeof after));
    CHECK(!memcmp(out, after, sizeof out));
    CHECK_EQ(rmdir(user), 0);
    CHECK_EQ(mkdir(user, 0700), 0);
    cond[3] = 4;
    CHECK(rl_orbis_write(data, cond, sizeof cond));
    check_stop(h, k);
    cond[3] = 0;
    cond[4] = 1;
    CHECK(rl_orbis_write(data, cond, sizeof cond));
    check_stop(h, k);
    cond[4] = 0;
    CHECK(rl_orbis_write(data, cond, sizeof cond));
    CHECK_EQ(mkdir(slot, 0700), 0);
    out[0] = 17;
    CHECK(rl_orbis_write(descriptor, out, sizeof out));
    check_stop(h, k);
    CHECK(rl_orbis_read(descriptor, after, sizeof after));
    CHECK(!memcmp(after, out, sizeof after));
    cond[2] = 0;
    CHECK(rl_orbis_write(data, cond, sizeof cond));
    check_stop(h, k);
    rl_orbis_download_mount_configure(NULL, 0);
}
#endif

TEST(orbis_save_refusals_terminate_requires_initialization)
{
    const rl_orbis_hle *h = save_find("sceSaveDataTerminate");
    CHECK(h != NULL);
    rl_orbis_call k = { 0 };
    CHECK_EQ(h->fn(&k), UINT32_C(0x809f0001));
}
