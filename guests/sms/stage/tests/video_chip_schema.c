#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <relift/settings.h>

void sms_video_chip_declare(void);

static unsigned runtime_calls, guest_calls;

void rl_settings_declare_runtime(void) { runtime_calls++; }
void rl_settings_set_game_only_id(const char *id) { (void)id; assert(0); }

int rl_settings_declare(const rl_setting_def *s, size_t n)
{
    assert(runtime_calls == 1 && n == 1);
    guest_calls++;
    assert(s->type == RL_SETTING_ENUM && s->apply == RL_APPLY_START);
    assert(s->audience == RL_AUDIENCE_PLAYER && s->game_only);
    assert(s->def_int >= 0 && (uint64_t)s->def_int < s->nchoices);
    printf("%s\n%s\n%s\n%s\n%" PRId32 "\n%s\n%" PRIu32 "\n", s->key, s->label,
           s->description, s->page, s->order, s->choices[s->def_int], s->nchoices);
    for (uint32_t i = 0; i < s->nchoices; i++) {
        printf("%s\n%s\n%s\n", s->choices[i], s->choice_labels[i], s->choice_help[i]);
    }
    return 1;
}

int main(void)
{
    sms_video_chip_declare();
    assert(guest_calls == 1);
    return 0;
}
