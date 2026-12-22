/**
 * @file test_settings.c
 * @brief The Switch layer's settings: the save folder (setting, environment
 * and the per-user fallback), the graphics device key and key bindings.
 */
#include "gdbstub.h"
#include "hos_fs.h"
#include "services.h"
#include "t.h"

#include <relift/ports.h>
#include <relift/settings.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SETTINGS_SCRATCH()                                                          \
    T_SCOPED_DIR(scratch);                                                          \
    CHECK(t_scoped_dir_make(&scratch, "rl_sw_settings_sdmc_XXXXXX"));               \
    CHECK_EQ(setenv("RELIFT_SDMC", scratch.path, 1), 0)

static void clean(void)
{
    rl_settings_reset();
    unsetenv("RELIFT_SAVE");
    unsetenv("RELIFT_VK_DEVICE");
}

#ifdef RL_DEBUG_STUB
struct settings_log {
    bool saw_account_update, leaked_account, leaked_unparsed;
};

static void capture_settings_log(void *user, const char *tag, const char *msg)
{
    struct settings_log *log = user;
    log->saw_account_update |= !strcmp(tag, "settings") && strstr(msg, "user.name") != NULL;
    log->leaked_account |= strstr(msg, "TestAccount742") != NULL;
    log->leaked_unparsed |= strstr(msg, "TestUnparsed394") != NULL;
}

TEST(settings_logs_exclude_account_values_and_unparsed_input)
{
    clean();
    rl_switch_declare_settings();
    rl_ports_script_reset();
    char path[PATH_MAX];
    int fd = t_mkstemp(path, sizeof path, "settings-log-XXXXXX");
    CHECK(fd >= 0);
    const char contents[] = "user.name=TestAccount742\nTestUnparsed394\n";
    CHECK_EQ(write(fd, contents, sizeof contents - 1), sizeof contents - 1);
    close(fd);
    CHECK_EQ(setenv("RELIFT_SETTINGS_FOLLOW", path, 1), 0);
    struct settings_log log = { 0 };
    int old_level = rl_cfg()->log_level;
    rl_cfg()->log_level = RL_LOG_INFO;
    rl_log_tee(capture_settings_log, &log);
    rl_ports_script_frame(1);
    CHECK(!rl_ports_set_script("TestUnparsed394"));
    char *argv[] = { "x", "--relift-set", "TestUnparsed394", NULL };
    CHECK_EQ(rl_settings_args(3, argv), 0);
    rl_log_tee(NULL, NULL);
    rl_cfg()->log_level = old_level;
    CHECK(!strcmp(rl_setting_str("user.name"), "TestAccount742"));
    unsetenv("RELIFT_SETTINGS_FOLLOW");
    rl_ports_script_reset();
    unlink(path);
    clean();
    CHECK(log.saw_account_update);
    CHECK(!log.leaked_account);
    CHECK(!log.leaked_unparsed);
}
TEST(settings_logs_exclude_rejected_names_and_values)
{
    clean();
    rl_switch_declare_settings();
    rl_ports_script_reset();
    struct settings_log log = { 0 };
    int old_level = rl_cfg()->log_level;
    rl_cfg()->log_level = RL_LOG_INFO;
    rl_log_tee(capture_settings_log, &log);

    CHECK(rl_ports_set_script("1:set:TestAccount742==,1:set:text_entry.panel=TestUnparsed394"));
    rl_ports_script_frame(1);
    CHECK_EQ(rl_settings_set("TestAccount742", "="), RL_SETTING_UNKNOWN);
    CHECK_EQ(rl_settings_set("text_entry.panel", "TestUnparsed394"), RL_SETTING_INVALID);

    rl_log_tee(NULL, NULL);
    rl_cfg()->log_level = old_level;
    rl_ports_script_reset();
    clean();
    CHECK(!log.leaked_account);
    CHECK(!log.leaked_unparsed);
}
#endif


TEST(settings_dump_redacts_player_name)
{
    clean();
    rl_switch_declare_settings();
    CHECK_EQ(rl_settings_set("user.name", "PrivateName427"), RL_SETTING_OK);
    CHECK(!strcmp(rl_setting_str("user.name"), "PrivateName427"));
    char path[PATH_MAX];
    int fd = t_mkstemp(path, sizeof path, "settings-dump-XXXXXX");
    CHECK(fd >= 0);
    FILE *f = fdopen(fd, "w+");
    unlink(path);
    CHECK(f);
    rl_settings_dump(f);
    rewind(f);
    bool redacted = false, leaked = false;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        redacted |= strstr(line, "user.name = <redacted> (set)") != NULL;
        leaked |= strstr(line, "PrivateName427") != NULL;
    }
    fclose(f);
    CHECK(!leaked);
    CHECK(redacted);
    clean();
}

TEST(save_dir_defaults_then_flag_then_env)
{
    SETTINGS_SCRATCH();
    clean();
    rl_srv_install_fs();
    CHECK(!strcmp(rl_hos_fs_save_dir(), "./save"));
    rl_settings_reset();
    char *argv[] = { "x", "--relift-set", "save.dir=/tmp/rl_a/", NULL };
    rl_switch_declare_settings();
    CHECK_EQ(rl_settings_args(3, argv), 1);
    rl_srv_install_fs();
    CHECK(!strcmp(rl_hos_fs_save_dir(), "/tmp/rl_a"));
    setenv("RELIFT_SAVE", "/tmp/rl_b", 1);
    rl_srv_install_fs();
    CHECK(!strcmp(rl_hos_fs_save_dir(), "/tmp/rl_b"));
    clean();
}

TEST(save_dir_falls_back_to_the_user_folder_of_the_app)
{
    SETTINGS_SCRATCH();
    clean();
    setenv("HOME", "/home/someone", 1);
    unsetenv("XDG_DATA_HOME");
    rl_settings_set_app("mygame");
    rl_srv_install_fs();
    char want[300], udir[256];
    CHECK(rl_settings_user_dir(udir, sizeof udir, "mygame"));
    snprintf(want, sizeof want, "%s/save", udir);
    CHECK(!strcmp(rl_hos_fs_save_dir(), want));
    CHECK_EQ(rl_settings_set("save.dir", "/tmp/rl_c"), RL_SETTING_OK);
    rl_srv_install_fs();
    CHECK(!strcmp(rl_hos_fs_save_dir(), "/tmp/rl_c"));
    clean();
}

TEST(graphics_device_is_a_declared_string)
{
    SETTINGS_SCRATCH();
    clean();
    rl_switch_declare_settings();
    CHECK(!strcmp(rl_setting_str("vk.device"), ""));
    CHECK_EQ(rl_settings_set("vk.device", "lavapipe"), RL_SETTING_OK);
    CHECK(!strcmp(rl_setting_str("vk.device"), "lavapipe"));
    setenv("RELIFT_VK_DEVICE", "nvidia", 1);
    CHECK(!strcmp(rl_setting_str("vk.device"), "nvidia"));
    clean();
}

TEST(key_bindings_can_be_set_from_the_arguments)
{
    SETTINGS_SCRATCH();
    clean();
    rl_switch_declare_settings();
    rl_switch_declare_ports();
    char *argv[] = { "x", "--relift-set", "bind.p1.a=key:f", NULL };
    CHECK_EQ(rl_settings_args(3, argv), 1);
    CHECK(!strcmp(rl_setting_binding("bind.p1.a"), "key:f"));
    rl_ports_bind_defaults();
    clean();
}
