struct win_exception {
    uint64_t record, target, landing, value;
    int unwinding;
};

typedef struct {
    uint64_t pc, base, row, frame, handler, data;
} win_frame;

enum { WIN_CONTEXT_SIZE = 1232, WIN_EXCEPTION_SIZE = 152, WIN_EXCEPTION_AREA = 2816 };

static int win_stack(rl_ctx *c, uint64_t a, size_t n)
{
    uint64_t lo = c->thread->stack;
    return contains(lo, lo + STACK, a, n);
}

static int win_code(const rl_ctx *c, uint64_t pc)
{
    for (size_t i = 0; i < COUNT(segments); ++i)
        if (segments[i].executable && contains(segments[i].lo, segments[i].hi, pc, 1))
            return rl_find(c, pc) != NULL;
    return 0;
}

static int win_nonvolatile(unsigned reg)
{
    return reg == 3 || reg == 5 || reg == 6 || reg == 7 || reg >= 12;
}

static int win_step(rl_ctx *c, uint8_t *mem, rl_ctx *walk, win_frame *f, uint64_t scratch, unsigned flags)
{
    uint64_t sp = walk->r[4], base = pe_image_at(walk->pc);
    if (!base || !win_stack(c, sp, 8)) return 0;
    *f = (win_frame){.pc = walk->pc, .base = base, .frame = sp};
    c->r[1] = walk->pc;
    c->r[2] = scratch;
    svc_kernel32_RtlLookupFunctionEntry(c, mem);
    if (c->pend.kind != RL_PEND_NONE) return 0;
    f->row = c->r[0];
    if (f->row) {
        uint64_t u = base + rl_ld32(mem, f->row + 8);
        if (pe_image_at(u) != base || !embed_access(c, u, 4, 0, 1)) return 0;
        unsigned version = mem[u] & 7, kind = mem[u] >> 3, n = mem[u + 2];
        if (version != 1 || (kind & ~3u) || walk->pc - base - rl_ld32(mem, f->row) < mem[u + 1]) return 0;
        uint64_t codes = u + 4, tail = codes + 2 * ((n + 1) & ~1u);
        size_t size = tail - u + (kind ? 4 : 0);
        if (pe_image_at(u + size - 1) != base || !embed_access(c, u, size, 0, 1)) return 0;
        unsigned fp = mem[u + 3] & 15;
        if (fp) {
            unsigned off = mem[u + 3] & 0xf0;
            if (!win_nonvolatile(fp) || walk->r[fp] < off) return 0;
            f->frame = walk->r[fp] - off;
        }
        if (!win_stack(c, f->frame, 8)) return 0;
        for (unsigned i = 0; i < n;) {
            unsigned op = mem[codes + 2 * i + 1], reg = op >> 4;
            ++i;
            op &= 15;
            if (op == 0) {
                if (!win_nonvolatile(reg) || !win_stack(c, sp, 8)) return 0;
                walk->r[reg] = rl_ld64(mem, sp);
                sp += 8;
            } else if (op == 2) {
                sp += 8 * (reg + 1);
            } else if (op == 3) {
                if (!fp || reg) return 0;
                sp = f->frame;
            } else if (op == 1 || op == 4 || op == 5 || op == 8 || op == 9) {
                unsigned wide = op == 5 || op == 9 || (op == 1 && reg == 1);
                if (i + 1 + wide > n || (op == 1 && reg > 1)) return 0;
                uint64_t at = codes + 2 * i;
                uint64_t off = wide ? rl_ld32(mem, at) : (uint64_t)rl_ld16(mem, at) * (op == 8 ? 16 : 8);
                i += 1 + wide;
                if (op == 1) sp += off;
                else if (op == 4 || op == 5) {
                    if (!win_nonvolatile(reg) || !win_stack(c, sp + off, 8)) return 0;
                    walk->r[reg] = rl_ld64(mem, sp + off);
                } else {
                    if (reg < 6 || !win_stack(c, sp + off, 16)) return 0;
                    memcpy(&walk->xmm[reg], mem + sp + off, 16);
                }
            } else return 0;
            if (!win_stack(c, sp, 8)) return 0;
        }
        if (kind & flags) {
            f->handler = base + rl_ld32(mem, tail);
            f->data = tail + 4;
            if (pe_image_at(f->handler) != base || !win_code(c, f->handler)) return 0;
        }
    }
    if (!win_stack(c, sp, 8) || sp < walk->r[4]) return 0;
    walk->pc = rl_ld64(mem, sp);
    walk->r[4] = sp + 8;
    return 1;
}

static void win_context(uint8_t *mem, uint64_t g, const rl_ctx *s)
{
    memset(mem + g, 0, WIN_CONTEXT_SIZE);
    rl_st32(mem, g + 48, 0x10000b);
    rl_st32(mem, g + 52, s->mxcsr);
    rl_st32(mem, g + 68, rl_x64_rflags(s));
    memcpy(mem + g + 120, s->r, sizeof s->r);
    rl_st64(mem, g + 248, s->pc);
    memcpy(mem + g + 416, s->xmm, sizeof s->xmm);
}

SVC(svc_kernel32_RtlUnwindEx)
{
    struct win_exception *x = c->thread->exception;
    if (!x || x->unwinding || x->target || !win_stack(c, A(0), 8) || A(2) != x->record || !win_code(c, A(1))) {
        embed_fault(c, GUEST);
        return;
    }
    x->target = A(0);
    x->landing = A(1);
    x->value = A(3);
    c->pend.kind = RL_PEND_RETURN;
}

static int win_continue(rl_ctx *c, uint8_t *mem, const rl_ctx *start, uint64_t original)
{
    uint64_t pc = rl_ld64(mem, original + 248), sp = rl_ld64(mem, original + 152);
    int normal = pc == start->pc && sp == start->r[4];
    if (!win_stack(c, sp, 8) || (!normal && !win_code(c, pc))) return 0;
    *c = *start;
    memcpy(c->r, mem + original + 120, sizeof c->r);
    memcpy(c->xmm, mem + original + 416, sizeof c->xmm);
    if (normal) {
        c->r[4] -= 8;
        rl_st64(mem, c->r[4], pc);
    } else {
        c->pend.kind = RL_PEND_REDIRECT;
        c->pend.pc = pc;
    }
    return 1;
}

static int win_dispatch(rl_ctx *c, uint8_t *mem, struct win_exception *x, uint64_t area, uint32_t raised_flags)
{
    uint64_t original = area, context = area + WIN_CONTEXT_SIZE, dc = context + WIN_CONTEXT_SIZE;
    rl_ctx start = *c;
    start.pc = rl_ld64(mem, c->r[4]);
    start.r[4] += 8;
    win_context(mem, original, &start);
    c->r[4] = area;
    for (unsigned pass = 0; pass < 2; ++pass) {
        rl_ctx walk = start;
        x->unwinding = pass;
        for (unsigned depth = 0; depth < 128 && walk.pc != COOKIE; ++depth) {
            rl_ctx current = walk;
            win_frame f;
            if (!win_step(c, mem, &walk, &f, dc, pass ? 2 : 1)) return 0;
            int target = pass && f.frame == x->target;
            if (pass && f.frame > x->target) return 0;
            if (f.handler) {
                win_context(mem, context, &walk);
                memset(mem + dc, 0, 80);
                rl_st64(mem, dc, f.pc);
                rl_st64(mem, dc + 8, f.base);
                rl_st64(mem, dc + 16, f.row);
                rl_st64(mem, dc + 24, f.frame);
                rl_st64(mem, dc + 32, x->landing);
                rl_st64(mem, dc + 40, context);
                rl_st64(mem, dc + 48, f.handler);
                rl_st64(mem, dc + 56, f.data);
                rl_st32(mem, x->record + 4, raised_flags | (pass ? 2 | (target ? 32 : 0) : 0));
                c->r[8] = pass ? context : original;
                c->r[9] = dc;
                uint32_t result = guest_call(c, mem, f.handler, x->record, f.frame);
                if (c->pend.kind != RL_PEND_NONE) return 0;
                if (!pass && x->target) break;
                if (!pass && !result && !raised_flags) return win_continue(c, mem, &start, original);
                if (result != 1) return 0;
            }
            if (target) {
                if (!f.row || pe_image_at(x->landing) != f.base ||
                    x->landing - f.base < rl_ld32(mem, f.row) || x->landing - f.base >= rl_ld32(mem, f.row + 4)) return 0;
                *c = current;
                c->r[0] = x->value;
                c->pend.kind = RL_PEND_REDIRECT;
                c->pend.pc = x->landing;
                return 1;
            }
        }
        if (!x->target) return 0;
    }
    return 0;
}

SVC(svc_kernel32_RaiseException)
{
    uint64_t sp = c->r[4], area = (sp - WIN_EXCEPTION_AREA) & ~UINT64_C(15), record = area + 2560;
    if (c->thread->exception || !win_stack(c, sp, 8) || !win_stack(c, area, WIN_EXCEPTION_AREA)) {
        embed_fault(c, GUEST);
        return;
    }
    uint32_t code = A(0), flags = A(1) & 1, count = (uint32_t)A(2);
    if (count > 15) count = 15;
    if (!A(3)) count = 0;
    CHECK(A(3), 8 * count, 0);
    uint64_t args[15];
    if (count) memcpy(args, mem + A(3), 8 * count);
    memset(mem + record, 0, WIN_EXCEPTION_SIZE);
    rl_st32(mem, record, code);
    rl_st32(mem, record + 4, flags);
    rl_st64(mem, record + 16, rl_ld64(mem, sp));
    rl_st32(mem, record + 24, count);
    if (count) memcpy(mem + record + 32, args, 8 * count);
    struct win_exception x = {.record = record};
    c->thread->exception = &x;
    int handled = win_dispatch(c, mem, &x, area, flags);
    c->thread->exception = NULL;
    if (!handled && c->pend.kind == RL_PEND_NONE) embed_fault(c, GUEST);
}
