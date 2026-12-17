/** Hooks linked only into switch_tests, not the runtime or Vulkan tests. */
#ifndef NVN_INDEX_TEST_H
#define NVN_INDEX_TEST_H
#include <stdint.h>

void nvn_test_restart_step(uint32_t *i, uint32_t *count, uint32_t *at);
void nvn_test_restart_destination(uint32_t type, uint32_t count, uint32_t *out);
#endif
