/* The PPU side of the second SPU floating-point probe: runs fp_probe2
   once per case set, each in its own SPU thread group, so an instruction
   the hardware lacks can stop only that set. Writes the records of every
   set to /dev_hdd0/tmp/spu_fp_probe2.txt and each step to
   /dev_hdd0/tmp/spu_fp_probe2.log, flushed at once, so the log shows how
   far each set got.

   Per set: the loader waits up to 20 s for the set's done record, then
   joins and logs the join's cause and status. A set whose thread stopped
   early (an instruction the hardware lacks) never writes the done record:
   it is terminated, and the loader goes on to the next set. The set's records up
   to its last flushed block are written either way; its first record is a
   marker (tag 255) written before the instruction under test, so a set
   that shows only its marker never got past that instruction. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/spu.h>
#include <sys/systime.h>

#include "spu_bin.h"

#define BUF_SIZE (1u << 20)
#define OUT_PATH "/dev_hdd0/tmp/spu_fp_probe2.txt"
#define LOG_PATH "/dev_hdd0/tmp/spu_fp_probe2.log"
#define SETS 7

static FILE *logf;

static void step(const char *what, int set, int r)
{
    printf("spu_fp_probe2: set %d %s %d\n", set, what, r);
    if (logf) {
        fprintf(logf, "set %d %s %d\n", set, what, r);
        fflush(logf);
    }
}

static const char *set_name[SETS] = {
    "dfceq", "dfcmeq", "dfcgt", "dfcmgt", "dftsv", "fi-low", "conv",
};

static const char *tag_name(uint32_t t)
{
    static const char *names[] = {
        "end", "dfceq", "dfcmeq", "dfcgt", "dfcmgt", "dftsv", "fi-low",
        "cflts", "cfltu", "csflt", "cuflt",
    };
    if (t == 255)
        return "mark";
    if (t == 254)
        return "done";
    return t < sizeof names / sizeof names[0] ? names[t] : "?";
}

/* Writes the set's records; gives their count. */
static uint32_t dump(FILE *f, uint32_t *buf, int set)
{
    uint32_t records = 0;
    for (uint32_t i = 0; (i + 1) * 16 <= BUF_SIZE;) {
        uint32_t *h = buf + 4 * i;
        uint32_t tag = h[0], n = h[1], extra = h[2];
        if (tag == 0)
            break;
        if ((i + 1 + n) * 16 > BUF_SIZE)
            break;
        if (f) {
            fprintf(f, "%s %d %u", tag_name(tag), set, extra);
            for (uint32_t k = 0; k < 4 * n; k++)
                fprintf(f, " %08x", buf[4 * (i + 1) + k]);
            fputc('\n', f);
        }
        records++;
        i += 1 + n;
    }
    return records;
}

int main(void)
{
    logf = fopen(LOG_PATH, "w");
    step("started", -1, 0);
    uint32_t *buf = memalign(128, BUF_SIZE);
    step("memalign", -1, buf != NULL);
    if (!buf)
        return 1;
    FILE *f = fopen(OUT_PATH, "w");
    step("open output", -1, f != NULL);

    sysSpuImage image;
    step("sysSpuInitialize", -1, sysSpuInitialize(6, 0));
    step("image import", -1, sysSpuImageImport(&image, spu_bin, 0));

    for (int set = 0; set < SETS; set++) {
        memset(buf, 0, BUF_SIZE);
        sys_spu_group_t group;
        sys_spu_thread_t thread;
        uint32_t cause = 0, status = 0;
        static const char gname[] = "fp_probe2";
        static const char tname[] = "fp_probe2_0";
        sysSpuThreadGroupAttribute gattr = {sizeof gname, gname, 0, {0}};
        sysSpuThreadAttribute tattr = {tname, sizeof tname, SPU_THREAD_ATTR_NONE};
        sysSpuThreadArgument arg = {(uint64_t)(uintptr_t)buf, (uint64_t)set, 0, 0};

        if (logf) {
            fprintf(logf, "set %d begin %s\n", set, set_name[set]);
            fflush(logf);
        }
        int r = sysSpuThreadGroupCreate(&group, 1, 100, &gattr);
        step("group create", set, r);
        if (r)
            continue;
        step("thread init", set, sysSpuThreadInitialize(&thread, group, 0, &image, &tattr, &arg));
        step("start", set, sysSpuThreadGroupStart(group));

        /* Wait for the done record (tag 254), at most 20 s, reading the
           buffer the SPU writes by DMA. Join blocks until the thread
           exits, so it is called only once the done record shows; a
           thread that trapped never writes it and is terminated. */
        int done = 0;
        for (int t = 0; t < 2000 && !done; t++) {
            __asm__ volatile("sync" ::: "memory");
            for (uint32_t i = 0; (i + 1) * 16 <= BUF_SIZE;) {
                volatile uint32_t *h = buf + 4 * i;
                if (h[0] == 0)
                    break;
                if (h[0] == 254) {
                    done = 1;
                    break;
                }
                i += 1 + h[1];
            }
            if (!done)
                sysUsleep(10000);
        }
        if (done) {
            step("join", set, sysSpuThreadGroupJoin(group, &cause, &status));
        }
        step("joined", set, done);
        if (done) {
            step("join cause", set, (int)cause);
            step("join status", set, (int)status);
        } else {
            step("terminate", set, sysSpuThreadGroupTerminate(group, 1));
            uint32_t c = 0, s = 0;
            step("join after terminate", set, sysSpuThreadGroupJoin(group, &c, &s));
            step("join cause", set, (int)c);
        }
        step("records", set, (int)dump(f, buf, set));
        if (f)
            fflush(f);
        step("group destroy", set, sysSpuThreadGroupDestroy(group));
    }
    if (f)
        fclose(f);
    sysSpuImageClose(&image);
    free(buf);
    step("done", -1, 0);
    if (logf)
        fclose(logf);
    return 0;
}