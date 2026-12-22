#include "rlx.h"

uint32_t rlx_abi(void) { return RLX_ABI; }
const char *rlx_stamp(void) { return "offline fixture"; }
int rlx_device_key(const uint8_t *device, size_t device_len, uint8_t out[32]) { return -1; }
rlx *rlx_new(const char *programs, const uint8_t *device, size_t device_len, char *why, size_t why_len) {
    return NULL;
}
uint32_t rlx_programs(const rlx *x) { return 0; }
void rlx_free(rlx *x) {}
int rlx_program_key(const rlx *x, uint8_t *out) { return -1; }
rlx_lease *rlx_lease_acquire(const rlx *x, const char *dir) { return NULL; }
void rlx_lease_verify(const rlx_lease *lease) {}
void rlx_lease_release(rlx_lease *lease) {}
int rlx_named_kernel(const rlx *x, const char *name, rlx_kernel_bytes out, void *user, char *why, size_t why_len) {
    return -1;
}
int rlx_write_tables(const rlx *x, const char *dir, bool immutable, uint32_t threads, rlx_progress progress, void *user,
                     rlx_built *out, char *why, size_t why_len) { return -1; }
int rlx_write_one_math(const rlx *x, const uint8_t *code, size_t len, const uint8_t *control, size_t control_len,
                       const char *dir, bool native, char *why, size_t why_len) { return -1; }
