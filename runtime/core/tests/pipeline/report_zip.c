#include "core.h"
#include "zip.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char metadata[1601], keys[1200];

const char *__wrap_rl_report_info_value(const char *key);
const char *__wrap_rl_report_info_value(const char *key)
{
    return !strcmp(key, "relift") ? metadata : !strcmp(key, "program") ? "test" : NULL;
}

static bool key_path(char *out, size_t n)
{
    return snprintf(out, n, "%s", keys) < (int)n;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int main(void)
{
    char dir[1024], zip[1200];
    const char *tmp = getenv("TMPDIR");
    assert(tmp && snprintf(dir, sizeof dir, "%s/rl-pipe-XXXXXX", tmp) < (int)sizeof dir);
    assert(mkdtemp(dir));
    assert(setenv("XDG_DOWNLOAD_DIR", dir, 1) == 0);
    assert(snprintf(keys, sizeof keys, "%s/keys.bin", dir) < (int)sizeof keys);
    FILE *f = fopen(keys, "wb");
    assert(f && fwrite("RLPLK001keys", 1, 12, f) == 12 && fclose(f) == 0);
    memset(metadata, 'x', sizeof metadata - 1);
    memcpy(metadata + sizeof metadata - 5, "TAIL", 4);
    rl_pipeline_list_register(key_path);
    assert(rl_pipeline_list_save(zip, sizeof zip));
    f = fopen(zip, "rb");
    assert(f);
    uint8_t bytes[4096] = { 0 };
    size_t n = fread(bytes, 1, sizeof bytes, f);
    assert(fclose(f) == 0 && unlink(zip) == 0 && unlink(keys) == 0 && rmdir(dir) == 0);
    const size_t second = 30 + 17 + 12;
    assert(n > second + 40 && le32(bytes) == 0x04034b50u && le32(bytes + second) == 0x04034b50u);
    assert(!memcmp(bytes + second + 30, "report.txt", 10));
    uint32_t len = le32(bytes + second + 18);
    uint8_t *report = bytes + second + 40;
    static const char start[] = "Pipeline list\nProgram: test\nrelift: ";
    static const char end[] = "Nothing was uploaded.\n";
    assert(len > sizeof metadata && len < n - (second + 40));
    assert(le32(bytes + second + 14) == rl_zip_crc32(report, len));
    assert(!memchr(report, 0, len));
    assert(!memcmp(report, start, sizeof start - 1));
    assert(!memcmp(report + sizeof start - 1, metadata, sizeof metadata - 1));
    assert(!memcmp(report + len - (sizeof end - 1), end, sizeof end - 1));
    printf("report.txt: %u bytes, full metadata and suffix, CRC verified\n", len);
    return 0;
}
