/* Offline generic verification, limited to the exact files checked at build time. */
struct win_buffer { unsigned size; const unsigned char *data; const unsigned *fixups; };
struct win_cert { const char *name; struct win_buffer context; };
struct win_record {
    uint64_t start, end;
    size_t size;
    const char *digest;
    struct win_buffer signer;
    const struct win_cert *certs;
};
#ifdef EMBED_TRUSTED_IMAGES
#include <relift/datacheck.h>
static const struct win_record trusted[] = {EMBED_TRUSTED_IMAGES {0}};
static uint32_t win_verified_file(int fd, const struct win_record **record)
{
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0)
        return 0x80096010u;
    for (size_t i = 0; trusted[i].digest; ++i) {
        if ((uint64_t)st.st_size != trusted[i].size)
            continue;
        size_t size = trusted[i].size, pos = 0;
        uint8_t *bytes = malloc(size);
        if (!bytes)
            return 0x80096010u;
        while (pos < size) {
            ssize_t n = pread(fd, bytes + pos, size - pos, (off_t)pos);
            if (n <= 0)
                break;
            pos += (size_t)n;
        }
        char digest[65];
        rl_data_sha256(bytes, pos, digest);
        free(bytes);
        if (pos == size && !strcmp(digest, trusted[i].digest) && !fstat(fd, &st) && (uint64_t)st.st_size == size)
        {
            time_t now = time(NULL);
            if (now < 0 || (uint64_t)now < trusted[i].start || (uint64_t)now > trusted[i].end)
                return 0x800b0101u;
            if (record) *record = &trusted[i];
            return 0;
        }
    }
    return 0x80096010u;
}
#endif
SVC(svc_wintrust_WinVerifyTrust)
{
    static const uint32_t generic[] = {0x00aac56b, 0x11d0cd44, 0xc000c28c, 0xee95c24f};
    uint64_t action = A(1), data = A(2);
    RET(0x800b0002u);
    CHECK(action, 16, 0);
    if (memcmp(mem + action, generic, sizeof generic))
        return;
    CHECK(data, 88, 0);
    if (rl_ld32(mem, data) != 88 || rl_ld64(mem, data + 8) || rl_ld64(mem, data + 16) ||
        rl_ld32(mem, data + 28) || rl_ld32(mem, data + 32) != 1 || rl_ld32(mem, data + 48) ||
        rl_ld64(mem, data + 56) || (rl_ld32(mem, data + 72) & ~0x1010u) || rl_ld64(mem, data + 80))
        return;
    uint64_t info = rl_ld64(mem, data + 40);
    CHECK(info, 32, 0);
    if (rl_ld32(mem, info) != 32 || rl_ld64(mem, info + 16) || rl_ld64(mem, info + 24))
        return;
    RET(0x800b0100u);
#ifdef EMBED_TRUSTED_IMAGES
    int fd = win_path(c, mem, rl_ld64(mem, info + 8), NULL);
    if (fd >= 0) {
        RET(win_verified_file(fd, NULL));
        close(fd);
    }
#endif
}
#include "crypt32.h"
