static rl_u128 join128(uint64_t hi, uint64_t lo)
{
    return ((rl_u128)hi << 64) | lo;
}

int main(void)
{
    uint8_t *mem = mmap(NULL, 0x4000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED || case_count != 24) return 2;
    unsigned n = 0;
    for (unsigned i = 0; i < sizeof aes_vectors / sizeof aes_vectors[0]; ++i) {
        const uint64_t *v = aes_vectors[i];
        rl_u128 a = join128(v[1], v[2]), b = join128(v[3], v[4]), want = join128(v[5], v[6]);
        for (unsigned k = 0; k < 4; ++k) {
            unsigned vex = k >> 1, memory = k & 1;
            static rl_ctx c;
            memset(&c, 0, sizeof c);
            c.time.budget = INT64_MAX;
            c.r[2] = 0x2000 + vex;
            c.xmm[0] = vex ? ~a : a;
            c.xmm[1] = a;
            c.xmm[2] = memory ? ~b : b;
            c.ymmh[0] = ~(rl_u128)0;
            c.mxcsr = 0x1f80u;
            c.cf = c.df = 1;
            rl_u128 source = memory ? b : ~b;
            memcpy(mem + c.r[2], &source, sizeof source);
            next_pc = 0;
            unsigned fn = (unsigned)v[0] * 4 + k;
            uint64_t next = cases[fn](&c, mem);
            uint64_t pc = 0x20000000u + (uint64_t)fn * 0x1000u;
            if (c.pend.kind != RL_PEND_NONE || c.xmm[0] != want || c.ymmh[0] != (vex ? 0 : ~(rl_u128)0) ||
                c.mxcsr != 0x1f80u || (rl_x64_rflags(&c) & 0xcd5u) != 0x401u ||
                (next_pc ? next_pc : next) != pc + 5 + (v[0] == 5)) {
                fprintf(stderr, "AES vector %u form %u mismatch\n", i, fn);
                return 3;
            }
            ++n;
        }
    }
    printf("%u emitted C AES vectors\n", n);
    return 0;
}
