#ifndef RELIFT_NVN_TEST_DRAW_H
#define RELIFT_NVN_TEST_DRAW_H

#include "nvn_vk.h"

void nvn_test_read_handle(uint32_t handle, uint32_t out[2]);
bool nvn_test_draw_color(replay *r, vimg *v, const float color[4], const VkViewport *viewport);

#endif
