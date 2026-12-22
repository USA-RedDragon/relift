static int version_pread(int fd, uint64_t file_size, uint64_t pos, void *buf, unsigned len)
{
    return pos <= file_size && len <= file_size - pos && pread(fd, buf, len, (off_t)pos) == (ssize_t)len;
}

static unsigned version_read(int fd, uint8_t *buf)
{
    struct stat st;
    uint8_t h[64];
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0)
        return 0;
    uint64_t size = st.st_size;
    if (!version_pread(fd, size, 0, h, 64) || rl_ld16(h, 0) != 0x5a4d)
        return 0;
    uint64_t pe = rl_ld32(h, 60);
    if (!version_pread(fd, size, pe, h, 26) || rl_ld32(h, 0) != 0x4550)
        return 0;
    unsigned count = rl_ld16(h, 6), opt = rl_ld16(h, 20), magic = rl_ld16(h, 24);
    unsigned dir = magic == 0x20b ? 112 : magic == 0x10b ? 96 : 0;
    if (!dir || opt < dir + 24 || count > 96 ||
        !version_pread(fd, size, pe + 24 + dir - 4, h, 28) || rl_ld32(h, 0) < 3)
        return 0;
    unsigned rva = rl_ld32(h, 20), span = rl_ld32(h, 24);
    if (!rva || span < 16)
        return 0;
    uint64_t section = pe + 24 + opt;
    for (unsigned i = 0; i < count; ++i, section += 40) {
        if (!version_pread(fd, size, section, h, 40))
            return 0;
        unsigned va = rl_ld32(h, 12), raw = rl_ld32(h, 16);
        if (rva < va || rva - va > raw || span > raw - (rva - va))
            continue;
        uint64_t base = (uint64_t)rl_ld32(h, 20) + (rva - va);
        if (base > size || span > size - base)
            return 0;
        unsigned pos = 0;
        for (unsigned level = 0; level < 3; ++level) {
            if (pos > span - 16 || !version_pread(fd, size, base + pos, h, 16))
                return 0;
            unsigned named = rl_ld16(h, 12), entries = named + rl_ld16(h, 14);
            pos += 16;
            if (entries > (span - pos) / 8)
                return 0;
            unsigned j = level == 1 ? 0 : named;
            for (; j < entries; ++j) {
                if (!version_pread(fd, size, base + pos + 8 * j, h, 8))
                    return 0;
                if (level || rl_ld32(h, 0) == 16)
                    break;
            }
            if (j == entries || (rl_ld32(h, 4) >> 31) != (level < 2))
                return 0;
            pos = rl_ld32(h, 4) & 0x7fffffff;
        }
        if (pos > span - 16 || !version_pread(fd, size, base + pos, h, 16))
            return 0;
        unsigned addr = rl_ld32(h, 0), len = rl_ld32(h, 4);
        if (addr < rva || len < 92 || len > UINT16_MAX || len > span || addr - rva > span - len ||
            !version_pread(fd, size, base + (addr - rva), buf, len))
            return 0;
        return len;
    }
    return 0;
}

static unsigned version_root(uint8_t *buf, unsigned len)
{
    static const char key[] = "VS_VERSION_INFO";
    if (len < 92)
        return 0;
    unsigned end = rl_ld16(buf, 0);
    if (end < 92 || end > len || rl_ld16(buf, 2) != 52 || rl_ld16(buf, 4) ||
        rl_ld32(buf, 40) != 0xfeef04bd)
        return 0;
    for (unsigned i = 0; i < sizeof key; ++i)
        if (rl_ld16(buf, 6 + 2 * i) != (unsigned char)key[i])
            return 0;
    return end;
}

static void version_info(rl_ctx *c, uint8_t *mem, unsigned wide, unsigned copy)
{
    uint64_t path = A(wide), dest = copy ? A(wide + 3) : A(wide + 1);
    unsigned cap = copy ? (unsigned)A(wide + 2) : 0;
    RET(0);
    if (!copy && dest) {
        CHECK(dest, 4, 1);
        rl_st32(mem, dest, 0);
    }
    int fd = win_path_units(c, mem, path, NULL, wide + 1);
    if (fd < 0)
        return;
    uint8_t buf[UINT16_MAX];
    unsigned len = version_read(fd, buf);
    close(fd);
    if (!version_root(buf, len)) {
        set_error(c, mem, 1813);
        return;
    }
    if (!copy) {
        RET(len);
        return;
    }
    if (cap < len) {
        set_error(c, mem, 122);
        return;
    }
    CHECK(dest, len, 1);
    memcpy(mem + dest, buf, len);
    RET(1);
}

static unsigned version_align(unsigned n) { return (n + 3) & ~3u; }

static void version_query(rl_ctx *c, uint8_t *mem, unsigned unit)
{
    uint64_t data = A(0), key = A(1), out = A(2), len = A(3);
    RET(0);
    char path[256];
    for (unsigned i = 0;; ++i) {
        uint64_t p = key + unit * i;
        if (i == sizeof path || p < key)
            return;
        CHECK(p, unit, 0);
        unsigned ch = unit == 2 ? rl_ld16(mem, p) : mem[p];
        if (ch > 127)
            return;
        path[i] = win_fold(ch);
        if (!ch)
            break;
    }
    if (path[0] != '\\')
        return;
    CHECK(data, 2, 0);
    unsigned end = rl_ld16(mem, data);
    CHECK(data, end, 0);
    uint8_t *buf = mem + data;
    if (!version_root(buf, end))
        return;
    unsigned value = 40, count = 52, bytes = 52, type = 0;
    for (const char *part = path + 1; *part;) {
        size_t n = strcspn(part, "\\");
        if (!n || (part[n] && !part[n + 1]))
            return;
        unsigned pos = version_align(value + bytes);
        for (;;) {
            if (pos > end || end - pos < 8)
                return;
            unsigned size = rl_ld16(buf, pos);
            if (size < 8 || size > end - pos)
                return;
            unsigned stop = pos + size, k = pos + 6;
            while (k + 2 <= stop && rl_ld16(buf, k))
                k += 2;
            if (k + 2 > stop)
                return;
            size_t i = 0;
            if ((k - pos - 6) / 2 == n) {
                for (; i < n; ++i) {
                    unsigned ch = rl_ld16(buf, pos + 6 + 2 * i);
                    if (ch > 127 || win_fold(ch) != part[i])
                        break;
                }
            }
            if (i == n) {
                type = rl_ld16(buf, pos + 4);
                count = rl_ld16(buf, pos + 2);
                bytes = count * (type ? 2 : 1);
                value = version_align(k + 2);
                end = stop;
                if (type > 1 || value > end || bytes > end - value)
                    return;
                break;
            }
            pos = version_align(stop);
        }
        part += n + (part[n] != 0);
    }
    if (unit == 1 && type)
        return;
    CHECK(out, 8, 1);
    CHECK(len, 4, 1);
    rl_st64(mem, out, data + value);
    rl_st32(mem, len, count);
    RET(1);
}

SVC(svc_version_GetFileVersionInfoSizeExW) { version_info(c, mem, 1, 0); }
SVC(svc_version_GetFileVersionInfoExW) { version_info(c, mem, 1, 1); }
SVC(svc_version_GetFileVersionInfoSizeA) { version_info(c, mem, 0, 0); }
SVC(svc_version_GetFileVersionInfoA) { version_info(c, mem, 0, 1); }
SVC(svc_version_VerQueryValueA) { version_query(c, mem, 1); }
SVC(svc_version_VerQueryValueW) { version_query(c, mem, 2); }
