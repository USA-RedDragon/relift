#ifndef RELIFT_WINCE_RUN_H
#define RELIFT_WINCE_RUN_H

#include <relift/arm32/abi.h>

RL_RUNTIME_API int rl_wince_import(rl_ctx *c, uint8_t *mem, uint32_t id);
RL_RUNTIME_API int rl_wince_import_tail(rl_ctx *c, uint8_t *mem, uint32_t id);
RL_RUNTIME_API int rl_wince_cond_fail(rl_ctx *c, uint8_t *mem, uint64_t next);
RL_RUNTIME_API uint64_t rl_wince_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size);
RL_RUNTIME_API void rl_wince_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value);
RL_RUNTIME_API void rl_wince_cp_write(rl_ctx *c, uint32_t cp, uint32_t opc1, uint32_t crn, uint32_t crm, uint32_t opc2, uint32_t value);
RL_RUNTIME_API uint32_t rl_wince_cp_read(rl_ctx *c, uint32_t cp, uint32_t opc1, uint32_t crn, uint32_t crm, uint32_t opc2);
RL_RUNTIME_API void rl_wince_cp_write64(rl_ctx *c, uint32_t cp, uint32_t opc1, uint32_t crm, uint64_t value);
RL_RUNTIME_API uint64_t rl_wince_cp_read64(rl_ctx *c, uint32_t cp, uint32_t opc1, uint32_t crm);
RL_RUNTIME_API int rl_wince_undefined(rl_ctx *c, uint8_t *mem);
RL_RUNTIME_API void rl_wince_cp_load(rl_ctx *c, uint32_t cp, uint32_t crd, uint32_t d, uint32_t addr, uint32_t word);
RL_RUNTIME_API uint32_t rl_wince_cp_store(rl_ctx *c, uint32_t cp, uint32_t crd, uint32_t d, uint32_t addr);
RL_RUNTIME_API void rl_wince_undef_site(rl_ctx *c, uint32_t pc, uint32_t insn);
RL_RUNTIME_API uint32_t rl_wince_fpexc_read(rl_ctx *c);
RL_RUNTIME_API void rl_wince_fpexc_write(rl_ctx *c, uint32_t value, unsigned cond);
RL_RUNTIME_API uint32_t rl_wince_fsqrt32(uint32_t a);
RL_RUNTIME_API uint64_t rl_wince_fsqrt64(uint64_t a);
RL_RUNTIME_API int rl_wince_vfp_vector(rl_ctx *c, uint8_t *mem, uint64_t pc, uint32_t insn);

#endif