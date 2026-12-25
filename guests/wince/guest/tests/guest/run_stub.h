#ifndef RELIFT_WINCE_RUN_H
#define RELIFT_WINCE_RUN_H

#include <relift/arm32/abi.h>

RL_RUNTIME_API int rl_wince_import(rl_ctx *c, uint8_t *mem, uint32_t id);
RL_RUNTIME_API int rl_wince_import_tail(rl_ctx *c, uint8_t *mem, uint32_t id);
RL_RUNTIME_API int rl_wince_cond_fail(rl_ctx *c, uint8_t *mem, uint64_t next);
RL_RUNTIME_API uint64_t rl_wince_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size);
RL_RUNTIME_API void rl_wince_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value);

#endif
