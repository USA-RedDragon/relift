/* MSVC x64 image-relative RTTI. Only public base trees
 * with unique target subobjects are supported. Never use host RTTI. */
SVC(svc_crt___RTDynamicCast)
{
    uint64_t p = A(0), source = A(2), target = A(3), base;
    int reference = (int32_t)A(4);
    if (!p) {
        RET(0);
        return;
    }
    CHECK(p, 8, 0);
    uint64_t vf = rl_ld64(mem, p);
    CHECK(vf - 8, 8, 0);
    uint64_t locator = rl_ld64(mem, vf - 8);
    CHECK(locator, 24, 0);
    base = pe_image_at(locator);
    if (!base) {
        embed_fault(c, GUEST);
        return;
    }
    if (rl_ld32(mem, locator) != 1 || base + rl_ld32(mem, locator + 20) != locator) {
        embed_fault(c, GUEST);
        return;
    }
    uint64_t object = p - rl_ld32(mem, locator + 4);
    uint32_t cd = rl_ld32(mem, locator + 8);
    if (cd) {
        CHECK(p - cd, 4, 0);
        object -= (int32_t)rl_ld32(mem, p - cd);
    }
    uint64_t hierarchy = base + rl_ld32(mem, locator + 16);
    CHECK(hierarchy, 16, 0);
    uint32_t n = rl_ld32(mem, hierarchy + 8);
    if (!n || n > 65536) {
        embed_fault(c, GUEST);
        return;
    }
    uint64_t entries = base + rl_ld32(mem, hierarchy + 12);
    CHECK(entries, n * 4, 0);
    uint64_t result = 0;
    int found = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint64_t d = base + rl_ld32(mem, entries + 4 * i);
        CHECK(d, 24, 0);
        uint64_t type = base + rl_ld32(mem, d);
        if (type != source && type != target)
            continue;
        if (rl_ld32(mem, d + 20) & 0x0f) {
            embed_fault(c, GUEST);
            return;
        }
        uint64_t sub = object + (int32_t)rl_ld32(mem, d + 8);
        int32_t vb = (int32_t)rl_ld32(mem, d + 12);
        if (vb != -1) {
            uint64_t slot = object + vb;
            CHECK(slot, 8, 0);
            uint64_t entry = rl_ld64(mem, slot) + (int32_t)rl_ld32(mem, d + 16);
            CHECK(entry, 4, 0);
            sub += vb + (int64_t)(int32_t)rl_ld32(mem, entry);
        }
        CHECK(sub, 1, 0);
        if (type == source && sub == p - (int32_t)A(1))
            found = 1;
        if (type == target) {
            if (result && result != sub) {
                embed_fault(c, GUEST);
                return;
            }
            result = sub;
        }
    }
    if (!found || (reference && !result)) {
        embed_fault(c, GUEST);
        return;
    }
    RET(result);
}
