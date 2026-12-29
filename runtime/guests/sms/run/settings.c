#include "smsmain.h"

#include <relift/settings.h>

void sms_video_chip_game(const rl_sms_program *p)
{
    uint64_t hash = sms_rom_hash(p->rom, p->rom_len);
    char id[32];
    snprintf(id, sizeof id, "sms-chip-%016llx", (unsigned long long)hash);
    sms_video_chip_declare();
    rl_settings_set_game_only_id(id);
}

void sms_video_chip_declare(void)
{
    static const char *const ids[] = {"later", "original"};
    static const char *const labels[] = {"Later Master System", "Original Master System"};
    static const char *const help[] = {
        "315-5246 · Standard colors and sprite behavior.",
        "315-5124 · Brighter dark blues. Some games draw sprites and backgrounds differently.",
    };
    static const rl_setting_def chip = {
        .key = "sms.video_chip", .type = RL_SETTING_ENUM, .label = "Video chip", .page = "Graphics", .order = -100,
        .description = "Applies to this game. Takes effect next start.",
        .apply = RL_APPLY_START, .choices = ids, .nchoices = 2, .choice_labels = labels,
        .choice_help = help, .game_only = true,
    };
    rl_settings_declare_runtime();
    rl_settings_declare(&chip, 1);
}
