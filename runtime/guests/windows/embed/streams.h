/* MSVC x64 narrow streams. The guest constructs the derived string buffer,
 * installs its vtable and owns growth and disposal. Keep every pointer in
 * the inlined get/put paths in guest space, including the six indirections. */
static uint64_t ios_base_at(rl_ctx *c, uint8_t *mem, uint64_t stream)
{
    if (!embed_access(c, stream, 8, 0, 1)) return 0;
    uint64_t vb = rl_ld64(mem, stream);
    if (!embed_access(c, vb, 8, 0, 1)) return 0;
    uint64_t base = stream + (int32_t)rl_ld32(mem, vb + 4);
    return embed_access(c, base, 96, 1, 1) ? base : 0;
}

SVC(svc_msvcp_IoIosCtor)
{
    uint64_t p = A(0);
    CHECK(p, 96, 1);
    memset(mem + p, 0, 96);
    rl_st32(mem, p + 16, 4);
    RET(p);
}
SVC(svc_msvcp_IoStreamCtor)
{
    uint64_t s = A(0), buf = A(1), p = ios_base_at(c, mem, s);
    if (!p) return;
    if (A(2)) { embed_fault(c, IMPORT); return; }
    CHECK(s, 24, 1);
    rl_st64(mem, s + 8, 0);
    rl_st32(mem, p + 16, buf ? 0 : 4);
    rl_st32(mem, p + 24, 0x201);
    rl_st64(mem, p + 32, 6);
    rl_st64(mem, p + 72, buf);
    mem[p + 88] = ' ';
    RET(s);
}
SVC(svc_msvcp_IoStreamDtor)
{
    uint64_t s = A(0) - 32, p = ios_base_at(c, mem, s);
    if (p) rl_st64(mem, p + 72, 0);
}
SVC(svc_msvcp_IoIosDtor)
{
    uint64_t p = A(0);
    CHECK(p, 96, 1);
    if (rl_ld64(mem, p + 48) || rl_ld64(mem, p + 56)) { embed_fault(c, IMPORT); return; }
    memset(mem + p, 0, 96);
}
SVC(svc_msvcp_IoBufCtor)
{
    uint64_t b = A(0);
    CHECK(b, 104, 1);
    uint64_t lock = heap_zeroed(c, 8);
    if (!lock) { embed_fault(c, RESOURCE); return; }
    memset(mem + b, 0, 104);
    rl_st64(mem, b + 24, b + 8);
    rl_st64(mem, b + 32, b + 16);
    rl_st64(mem, b + 56, b + 40);
    rl_st64(mem, b + 64, b + 48);
    rl_st64(mem, b + 80, b + 72);
    rl_st64(mem, b + 88, b + 76);
    rl_st64(mem, b + 96, lock);
    RET(b);
}
SVC(svc_msvcp_IoBufDtor)
{
    uint64_t b = A(0);
    CHECK(b, 104, 1);
    uint64_t lock = rl_ld64(mem, b + 96);
    CHECK(lock, 8, 0);
    if (rl_ld64(mem, lock)) { embed_fault(c, BUSY); return; }
    heap_free(c, lock);
    rl_st64(mem, b + 96, 0);
}
static void buf_lock(rl_ctx *c, uint8_t *mem, int acquire)
{
    uint64_t b = A(0);
    CHECK(b, 104, 0);
    uint64_t lock = rl_ld64(mem, b + 96);
    CHECK(lock, 8, 1);
    unsigned owner = rl_ld32(mem, lock), n = rl_ld32(mem, lock + 4), self = svc_thread_id();
    if ((n && owner != self) || (!acquire && !n)) { embed_fault(c, BUSY); return; }
    n = acquire ? n + 1 : n - 1;
    rl_st32(mem, lock, n ? self : 0);
    rl_st32(mem, lock + 4, n);
}
SVC(svc_msvcp_IoBufLock) { buf_lock(c, mem, 1); }
SVC(svc_msvcp_IoBufUnlock) { buf_lock(c, mem, 0); }

static int stream_put(rl_ctx *c, uint8_t *mem, uint64_t b, int ch)
{
    if (!embed_access(c, b, 96, 0, 1)) return -1;
    uint64_t ptr = rl_ld64(mem, b + 64), count = rl_ld64(mem, b + 88);
    if (!embed_access(c, ptr, 8, 1, 1) || !embed_access(c, count, 4, 1, 1)) return -1;
    uint32_t n = rl_ld32(mem, count);
    if ((int32_t)n <= 0) {
        if (ch < 0) { embed_fault(c, GUEST); return -1; }
        uint64_t vt = rl_ld64(mem, b);
        if (!embed_access(c, vt, 32, 0, 1)) return -1;
        uint32_t r = guest_call(c, mem, rl_ld64(mem, vt + 24), b, ch);
        return r == UINT32_MAX || c->pend.kind != RL_PEND_NONE ? -1 : 0;
    }
    uint64_t p = rl_ld64(mem, ptr);
    if (!embed_access(c, p, 1, 1, 1)) return -1;
    rl_st32(mem, count, n - 1);
    rl_st64(mem, ptr, p + 1);
    if (ch < 0) RET(p);
    else mem[p] = (uint8_t)ch;
    return 0;
}
SVC(svc_msvcp_IoPninc) { stream_put(c, mem, A(0), -1); }
SVC(svc_msvcp_IoSputn)
{
    uint64_t b = A(0), src = A(1), n = A(2), i = 0;
    CHECK(src, n, 0);
    while (i < n && !stream_put(c, mem, b, mem[src + i])) ++i;
    RET(i);
}
SVC(svc_msvcp_IoSetstate)
{
    uint64_t p = A(0);
    CHECK(p, 96, 1);
    unsigned state = rl_ld32(mem, p + 16) | (unsigned)A(1);
    if (!rl_ld64(mem, p + 72)) state |= 4;
    rl_st32(mem, p + 16, state);
    if (state & rl_ld32(mem, p + 20)) embed_fault(c, GUEST);
}
SVC(svc_msvcp_IoUncaught) { RET(c->pend.kind != RL_PEND_NONE); }
SVC(svc_msvcp_IoOsfx)
{
    uint64_t p = ios_base_at(c, mem, A(0));
    if (!p || rl_ld32(mem, p + 16) || !(rl_ld32(mem, p + 24) & 2)) return;
    uint64_t b = rl_ld64(mem, p + 72);
    CHECK(b, 8, 0);
    uint64_t vt = rl_ld64(mem, b);
    CHECK(vt, 112, 0);
    if ((int32_t)guest_call(c, mem, rl_ld64(mem, vt + 104), b, 0) == -1) rl_st32(mem, p + 16, 4);
}
SVC(svc_msvcp_IoPrecision)
{
    uint64_t p = A(0);
    CHECK(p, 16, 1);
    rl_st64(mem, p, service_gate("msvcp!IoApplyPrecision"));
    rl_st64(mem, p + 8, A(1));
    RET(p);
}
SVC(svc_msvcp_IoApplyPrecision)
{
    uint64_t p = A(0);
    CHECK(p, 96, 1);
    rl_st64(mem, p + 32, A(1));
}
SVC(svc_msvcp_IoManip)
{
    uint64_t s = A(0), p = ios_base_at(c, mem, s);
    if (p) guest_call(c, mem, A(1), p, 0);
    RET(s);
}
SVC(svc_msvcp_IoFloat)
{
    uint64_t s = A(0), p = ios_base_at(c, mem, s);
    RET(s);
    if (!p || rl_ld32(mem, p + 16)) return;
    uint64_t b = rl_ld64(mem, p + 72), precision = rl_ld64(mem, p + 32);
    unsigned flags = rl_ld32(mem, p + 24);
    if ((flags & 0x3000) != 0x2000 || (flags & 0x1c0) || rl_ld64(mem, p + 40) || precision > INT32_MAX) {
        embed_fault(c, IMPORT);
        return;
    }
    double value = svc_f(c, 1);
    int n = snprintf(NULL, 0, "%.*f", (int)precision, value);
    char *text = n < 0 ? NULL : malloc((size_t)n + 1);
    if (!text) { embed_fault(c, RESOURCE); return; }
    snprintf(text, (size_t)n + 1, "%.*f", (int)precision, value);
    for (int i = 0; i < n; ++i) {
        if (stream_put(c, mem, b, (uint8_t)text[i])) { rl_st32(mem, p + 16, 4); break; }
    }
    free(text);
}
