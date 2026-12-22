#ifndef RELIFT_NVN_BEGIN_CHECK_H
#define RELIFT_NVN_BEGIN_CHECK_H

#include "nvn_vk.h"

int nvn_draw_test_dispatch_begin(replay *r, unsigned kind);
void nvn_flash_test_save_png(replay *r);
void nvn_diff_test_save(replay *r);

typedef enum nvn_begin_untile_case { BEGIN_UNTILE, BEGIN_PACKED, BEGIN_DEPTH_TWIN_UPLOAD } nvn_begin_untile_case;
bool nvn_untile_test_begin(nvn_begin_untile_case which);

typedef enum nvn_begin_vk_case {
    BEGIN_ASTC_GPU,
    BEGIN_ASTC_BC,
    BEGIN_CLEAR_MSAA,
    BEGIN_ALIAS_COPY,
    BEGIN_PRESENT_READBACK,
    BEGIN_PRESENT_SLOT,
} nvn_begin_vk_case;
void nvn_vk_test_begin_case(replay *r, vimg *v, nvn_begin_vk_case which);
bool nvn_vk_test_present_slot(replay *r, vimg *v, VkImage slot, uint64_t *after, bool *host);
int nvn_vk_test_begin_command(replay *r, const nvn_cmd *cmd);

#endif
