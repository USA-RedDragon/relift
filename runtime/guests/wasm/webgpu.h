#ifndef RELIFT_WASM_WEBGPU_H
#define RELIFT_WASM_WEBGPU_H

#include "value.h"

rlw_val rlw_gpu_new(rlw_realm *r);
void *rlw_gpu_bytes(rlw_realm *r, rlw_val bytes, size_t *size);

#endif
