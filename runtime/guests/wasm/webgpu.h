#ifndef RELIFT_WASM_WEBGPU_H
#define RELIFT_WASM_WEBGPU_H

#include "value.h"

int rlw_gpu_read_pixel(rlw_realm *r, rlw_val device, rlw_val texture, uint8_t pixel[4]);
rlw_val rlw_gpu_new(rlw_realm *r);
void *rlw_gpu_bytes(rlw_realm *r, rlw_val bytes, size_t *size);

#endif
