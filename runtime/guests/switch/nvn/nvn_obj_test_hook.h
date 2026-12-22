#ifndef RELIFT_NVN_OBJ_TEST_HOOK_H
#define RELIFT_NVN_OBJ_TEST_HOOK_H

/** @brief Called after finding an acquire candidate and before trying to take a reference. */
void nvn_obj_before_acquire_ref_for_test(void);
void nvn_obj_lookup_for_test(uint64_t addr, uint32_t kind);

#endif
