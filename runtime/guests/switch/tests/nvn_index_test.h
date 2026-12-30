/** Hooks linked only into switch_tests, not the runtime or Vulkan tests. */
#ifndef NVN_INDEX_TEST_H
#define NVN_INDEX_TEST_H
#include <stdint.h>

void nvn_test_restart_step(uint32_t *i, uint32_t *count, uint32_t *at);
void nvn_test_restart_destination(uint32_t type, uint32_t count, uint32_t *out);
void nvn_test_indirect_read(const uint8_t *word);
int nvn_test_dispatch_dims(uint32_t n, uint32_t slots, uint32_t *x, uint32_t *y);
struct replay;
struct nvn_pipe_key;
int nvn_test_vertex_stage(struct replay *r, struct nvn_pipe_key *k, uint32_t push[32], uint64_t indices, uint32_t mask);
#endif
