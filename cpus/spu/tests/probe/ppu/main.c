/* The PPU side of the SPU floating-point probe: runs fp_probe (embedded
   as spu_bin) as one SPU thread, gives it a buffer for its records (the
   thread's first argument, r3), waits for it, then writes every record as
   one line of hex words to /dev_hdd0/tmp/spu_fp_probe.txt and a summary to
   the TTY.

   Record format (see fp_probe.c): a header quadword {tag, count, extra, 0},
   then `count` quadwords; tag 0 ends the stream. Output line:
   "<tag> <extra> <word> <word> ...". The expected values of the model's
   tests come from this file. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/spu.h>

#include "spu_bin.h"

#define BUF_SIZE (4u << 20)
#define OUT_PATH "/dev_hdd0/tmp/spu_fp_probe.txt"
#define LOG_PATH "/dev_hdd0/tmp/spu_fp_probe.log"

/* Every step also goes to LOG_PATH, flushed at once, so a run that dies
   part way leaves the last step it reached on the console's disk. */
static FILE *logf;

static void step(const char *what, int r)
{
    printf("spu_fp_probe: %s %d\n", what, r);
    if (logf) {
        fprintf(logf, "%s %d\n", what, r);
        fflush(logf);
    }
}

static const char *tag_name(uint32_t t)
{
    static const char *names[] = {
        "end", "frest", "frsqest", "fi-frest", "fi-frsqest", "dfa",
        "dfm", "dfma", "frds", "fesd", "cfl",
    };
    return t < sizeof names / sizeof names[0] ? names[t] : "?";
}

int main(void)
{
    logf = fopen(LOG_PATH, "w");
    step("started", 0);
    uint32_t *buf = memalign(128, BUF_SIZE);
    step("memalign", buf != NULL);
    if (!buf)
        return 1;
    memset(buf, 0, BUF_SIZE);

    sysSpuImage image;
    sys_spu_group_t group;
    sys_spu_thread_t thread;
    uint32_t cause = 0, status = 0;
    static const char gname[] = "fp_probe";
    static const char tname[] = "fp_probe0";
    sysSpuThreadGroupAttribute gattr = {sizeof gname, gname, 0, {0}};
    sysSpuThreadAttribute tattr = {tname, sizeof tname, SPU_THREAD_ATTR_NONE};
    sysSpuThreadArgument arg = {(uint64_t)(uintptr_t)buf, 0, 0, 0};

    step("sysSpuInitialize", sysSpuInitialize(6, 0));
    step("image import", sysSpuImageImport(&image, spu_bin, 0));
    step("group create", sysSpuThreadGroupCreate(&group, 1, 100, &gattr));
    step("thread init", sysSpuThreadInitialize(&thread, group, 0, &image, &tattr, &arg));
    step("start", sysSpuThreadGroupStart(group));
    step("join", sysSpuThreadGroupJoin(group, &cause, &status));
    step("join cause", (int)cause);
    step("join status", (int)status);

    FILE *f = fopen(OUT_PATH, "w");
    if (!f)
        printf("spu_fp_probe: cannot open %s\n", OUT_PATH);
    uint32_t records = 0, words = 0;
    for (uint32_t i = 0; (i + 1) * 4 <= BUF_SIZE / 4;) {
        uint32_t *h = buf + 4 * i;
        uint32_t tag = h[0], n = h[1], extra = h[2];
        if (tag == 0)
            break;
        if ((i + 1 + n) * 16 > BUF_SIZE) {
            printf("spu_fp_probe: record %u runs past the buffer\n", records);
            break;
        }
        if (f) {
            fprintf(f, "%s %u", tag_name(tag), extra);
            for (uint32_t k = 0; k < 4 * n; k++)
                fprintf(f, " %08x", buf[4 * (i + 1) + k]);
            fputc('\n', f);
        }
        records++;
        words += 4 * n;
        i += 1 + n;
    }
    if (f)
        fclose(f);
    step("records", (int)records);
    step("words", (int)words);
    if (logf)
        fclose(logf);

    sysSpuThreadGroupDestroy(group);
    sysSpuImageClose(&image);
    free(buf);
    return 0;
}
