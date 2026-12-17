/**
 * @file test_settings.c
 * @brief The Switch layer's settings: the save folder (setting, environment
 * and the per-user fallback), the graphics device key and key bindings.
 */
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
