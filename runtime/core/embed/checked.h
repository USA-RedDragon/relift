/* Last mile of the checked emission profile, after the ISA ABI is included.
 * Evaluate each address once. Return directly from the lifted frame, never
 * from inside a helper with a guest-shaped result. */
#define rl_x64_load_if(m,b,a,n) rl_x64_load_if(m,b,(b)?CHECK_ADDR(a,n,0,1):0,n)
#define rl_x64_store_if(m,b,a,v,n) rl_x64_store_if(m,b,(b)?CHECK_ADDR(a,n,1,1):0,v,n)
int embed_access(rl_ctx *c, uint64_t addr, size_t size, int write, size_t align);
uint64_t embed_fault(rl_ctx *c, int status);
#define CHECK_ADDR(addr, n, w, align) \
    ({ uint64_t ea_ = (addr); \
       if (RL_UNLIKELY(!embed_access(c, ea_, (n), (w), (align)))) return RL_PENDING; \
       ea_; })
/* Do not merge our code into the executable runtime's diagnostic range. */
#undef RL_TEXT
#undef RL_TEXT_BOUNDS_DECLARE
#undef RL_TEXT_LO
#undef RL_TEXT_HI
#define RL_TEXT
#define RL_TEXT_BOUNDS_DECLARE()
#define RL_TEXT_LO NULL
#define RL_TEXT_HI NULL
#undef RL_ENTRY_GUARD
#define RL_ENTRY_GUARD(at, lo, hi) ((void)0)
#define rl_bad_resume(ctx,m,pc) return embed_fault((ctx), 4)
#define rl_ld8(m,a) rl_ld8(m,CHECK_ADDR(a,1,0,1))
#define rl_st8(m,a,v) rl_st8(m,CHECK_ADDR(a,1,1,1),v)
#define rl_ld16(m,a) rl_ld16(m,CHECK_ADDR(a,2,0,1))
#define rl_st16(m,a,v) rl_st16(m,CHECK_ADDR(a,2,1,1),v)
#define rl_ld32(m,a) rl_ld32(m,CHECK_ADDR(a,4,0,1))
#define rl_st32(m,a,v) rl_st32(m,CHECK_ADDR(a,4,1,1),v)
#define rl_ld64(m,a) rl_ld64(m,CHECK_ADDR(a,8,0,1))
#define rl_st64(m,a,v) rl_st64(m,CHECK_ADDR(a,8,1,1),v)
#define rl_ld128(m,a) rl_ld128(m,CHECK_ADDR(a,16,0,1))
#define rl_st128(m,a,v) rl_st128(m,CHECK_ADDR(a,16,1,1),v)
#define rl_ldar(m,a,n) rl_ldar(m,CHECK_ADDR(a,n,0,n),n)
#define rl_ldapr(m,a,n) rl_ldapr(m,CHECK_ADDR(a,n,0,n),n)
#define rl_stlr(m,a,n,v) rl_stlr(m,CHECK_ADDR(a,n,1,n),n,v)
#define rl_ldx(e,m,a,n,o) rl_ldx(e,m,CHECK_ADDR(a,n,0,n),n,o)
#define rl_stx(e,m,a,n,v,o) rl_stx(e,m,CHECK_ADDR(a,n,1,n),n,v,o)
#define rl_ldxp64(e,m,a,h,o) rl_ldxp64(e,m,CHECK_ADDR(a,16,0,16),h,o)
#define rl_stxp64(e,m,a,l,h,o) rl_stxp64(e,m,CHECK_ADDR(a,16,1,16),l,h,o)
#define rl_atomic(m,a,n,k,v,o) rl_atomic(m,CHECK_ADDR(a,n,1,n),n,k,v,o)
#define rl_atomic128(m,a,k,v,o) rl_atomic128(m,CHECK_ADDR(a,16,1,16),k,v,o)
#define rl_cas(m,a,n,e,v,o) rl_cas(m,CHECK_ADDR(a,n,1,n),n,e,v,o)
#define rl_cas128(m,a,e,v,o) rl_cas128(m,CHECK_ADDR(a,16,1,16),e,v,o)
#define rl_dc_zva(m,a) rl_dc_zva(m,CHECK_ADDR((a) & ~(uint64_t)(RL_DC_ZVA_BYTES-1),RL_DC_ZVA_BYTES,1,1))
#ifdef RL_X64_CODE_SHIFT
uint64_t embed_x64_str(rl_ctx *c, uint8_t *mem, uint32_t spec, uint64_t rsi, uint64_t rdi, uint64_t rcx, uint64_t rax,
                       uint64_t df);
#define rl_x64_str(m,spec,si,di,cx,ax,df) \
    ({ uint64_t n_ = embed_x64_str(c, m, spec, si, di, cx, ax, df); \
       if (RL_UNLIKELY(c->pend.kind != RL_PEND_NONE)) return RL_PENDING; \
       n_; })
#endif