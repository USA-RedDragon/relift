/**
 * @file main.c
 * @brief PPU side of spu_sync: one SPU thread group of NT threads running at once.
 * Each thread gets a seed through its inbound mailbox, DMAs its block in and
 * out, and adds to a shared 128-byte counter line with getllar/putllc while
 * this thread adds to the same word with lwarx/stwcx. The PPU then reads
 * each thread's reply from its local store, writes a value into it, sends a
 * second mailbox word, joins the group and prints the counter, the checksums
 * and the exit statuses. Every printed value is fixed by the program, so the
 * output is the same on every run. MIT, see NOTICE.md.
 */

#include <ppu-types.h>
#include <stdio.h>
#include <string.h>
#include <sys/spu.h>

#include "spu_sync_bin.h"

#define NT 4
#define BLOCK 4096
#define SPU_ITERS 1000
#define PPU_ITERS 3000
#define ptr2ea(x) ((u64)(void *)(x))

static u8 in[NT][BLOCK] __attribute__((aligned(128)));
static u8 out[NT][BLOCK + 128] __attribute__((aligned(128)));
static u32 counter[32] __attribute__((aligned(128)));

static u32 checksum(const u8 *p)
{
    u32 s = 0;
    int i;
    for (i = 0; i < BLOCK; i++)
        s = s * 31u + p[i];
    return s;
}

int main(void)
{
    sysSpuImage image;
    u32 group, th[NT], cause = 0, status = 0;
    sysSpuThreadGroupAttribute grpattr = {7 + 1, "syncgrp", 0, 0};
    sysSpuThreadAttribute attr = {"syncthr", 7 + 1, SPU_THREAD_ATTR_NONE};
    u32 sum_in[NT], sum_out[NT], mul[NT];
    int i, j, n;

    printf("spu_sync: %d SPU threads, %d getllar/putllc adds each, %d lwarx/stwcx adds\n", NT, SPU_ITERS, PPU_ITERS);
    for (i = 0; i < NT; i++)
        for (j = 0; j < BLOCK; j++)
            in[i][j] = (u8)(i * 131 + j * 7 + (j >> 8));

    if (sysSpuInitialize(6, 0) || sysSpuImageImport(&image, spu_sync_bin, 0) ||
        sysSpuThreadGroupCreate(&group, NT, 100, &grpattr)) {
        printf("setup failed\n");
        return 1;
    }
    for (i = 0; i < NT; i++) {
        sysSpuThreadArgument arg = {ptr2ea(in[i]), ptr2ea(out[i]), ptr2ea(counter), 0};
        if (sysSpuThreadInitialize(&th[i], group, i, &image, &attr, &arg)) {
            printf("thread %d initialize failed\n", i);
            return 1;
        }
    }
    if (sysSpuThreadGroupStart(group)) {
        printf("start failed\n");
        return 1;
    }
    for (i = 0; i < NT; i++)
        sysSpuThreadWriteMb(th[i], 0x40 + i);
    for (n = 0; n < PPU_ITERS; n++)
        __atomic_fetch_add(&counter[0], 1, __ATOMIC_SEQ_CST);

    for (i = 0; i < NT; i++) {
        u64 v = 0, seed = 0, done = 0;
        u32 at;
        while (!(at = __atomic_load_n((u32 *)(void *)(out[i] + BLOCK), __ATOMIC_ACQUIRE)))
            ;
        sysSpuThreadReadLocalStorage(th[i], at, &v, 4);
        sysSpuThreadReadLocalStorage(th[i], at + 4, &seed, 4);
        sysSpuThreadReadLocalStorage(th[i], at + 8, &done, 4);
        sum_in[i] = (u32)v;
        mul[i] = 0x1000u * (u32)(i + 1);
        sysSpuThreadWriteLocalStorage(th[i], at + 12, mul[i], 4);
        sysSpuThreadWriteMb(th[i], 0xACC0 + i);
        printf("thread %d: seed 0x%02x done %u in-sum %s\n", i, (unsigned)seed, (unsigned)done,
               sum_in[i] == checksum(in[i]) ? "ok" : "BAD");
    }

    if (sysSpuThreadGroupJoin(group, &cause, &status)) {
        printf("join failed\n");
        return 1;
    }
    printf("join: cause %u\n", (unsigned)cause);
    for (i = 0; i < NT; i++) {
        u8 want[BLOCK];
        s32 st = 0;
        for (j = 0; j < BLOCK; j++)
            want[j] = in[i][j] ^ (u8)(0x40 + i);
        sum_out[i] = checksum(out[i]);
        sysSpuThreadGetExitStatus(th[i], &st);
        printf("thread %d: in 0x%08x out 0x%08x %s status 0x%08x %s\n", i, (unsigned)sum_in[i], (unsigned)sum_out[i],
               memcmp(out[i], want, BLOCK) ? "BAD" : "ok", (unsigned)st,
               (u32)st == (sum_in[i] ^ mul[i] ^ (0xACC0u + i)) ? "ok" : "BAD");
    }
    printf("counter %u, expected %u: %s\n", (unsigned)counter[0], (unsigned)(NT * SPU_ITERS + PPU_ITERS),
           counter[0] == NT * SPU_ITERS + PPU_ITERS ? "ok" : "BAD");
    sysSpuThreadGroupDestroy(group);
    sysSpuImageClose(&image);
    return 0;
}