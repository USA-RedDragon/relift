/** @file nvn_test_vm.h
 * @brief Small guest memory fixture for NVN tests that do not boot Horizon.
 */
#ifndef RELIFT_NVN_TEST_VM_H
#define RELIFT_NVN_TEST_VM_H

#include "hos.h"

/** @brief Back the test replay and the VM-relative guest writer with the same bytes. */
static inline void nvn_test_guest_memory(uint8_t *mem, size_t size)
{
    if (!hos.vm.host_page)
        hos.vm.host_page = 4096;
    rl_set_mem_base(mem);
    hos.vm.base = mem;
    hos.vm.size = size;
}

#endif
