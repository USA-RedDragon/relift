#include "runner.h"
#include "wiiu.h"

TEST(wiiu_runtime_binds_ax_audio_callbacks)
{
    CHECK(rl_wiiu_coreinit_find("AXInit") != NULL);
    CHECK(rl_wiiu_coreinit_find("AXRegisterFrameCallback") != NULL);
    CHECK(rl_wiiu_coreinit_find("AXSetVoiceDeviceMix") != NULL);
}

TEST(wiiu_runtime_binds_journal_save_operations)
{
    CHECK(rl_wiiu_coreinit_find("SAVEOpenFile") != NULL);
    CHECK(rl_wiiu_coreinit_find("SAVEFlushQuota") != NULL);
    CHECK(rl_wiiu_coreinit_find("FSAWriteFile") != NULL);
}
