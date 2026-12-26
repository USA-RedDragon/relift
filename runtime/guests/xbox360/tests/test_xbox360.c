/**
 * @file test_x360.c
 * @brief The Xbox 360 layer's pieces that need no lifted program: the load
 * image's parse and refusals, the export table, and DbgPrint's formatting
 * of the guest's register arguments.
 */
#include "xbox360.h"
#include "runner.h"

#include <stdlib.h>
#include <string.h>

static size_t put32(uint8_t *p, size_t at, uint32_t v)
{
    p[at] = (uint8_t)(v >> 24);
    p[at + 1] = (uint8_t)(v >> 16);
    p[at + 2] = (uint8_t)(v >> 8);
    p[at + 3] = (uint8_t)v;
    return at + 4;
}

static size_t image(uint8_t *b, uint32_t entry)
{
    size_t at = 0;
    memcpy(b, "RLX3", 4);
    at = put32(b, 4, 1);
    at = put32(b, at, 0x82000000u);
    at = put32(b, at, 0x2000u);
    at = put32(b, at, entry);
    at = put32(b, at, 0x40000u);
    for (int i = 0; i < 4; i++)
        at = put32(b, at, 0);
    at = put32(b, at, 1);
    at = put32(b, at, 0x82001000u);
    at = put32(b, at, 0x10u);
    at = put32(b, at, 1);
    at = put32(b, at, 1);
    at = put32(b, at, 0x82001010u);
    at = put32(b, at, 1);
    at = put32(b, at, 3);
    at = put32(b, at, 12);
    memcpy(b + at, "xboxkrnl.exe", 12);
    at += 12;
    at = put32(b, at, 8);
    memset(b + at, 0x60, 8);
    return at + 8;
}

TEST(xbox360_the_load_image_parses)
{
    uint8_t b[256];
    size_t n = image(b, 0x82001000u);
    rl_xbox360_image im;
    CHECK_EQ(rl_xbox360_image_parse(&im, b, n), 0);
    CHECK_EQ(im.base, 0x82000000u);
    CHECK_EQ(im.entry, 0x82001000u);
    CHECK_EQ(im.stack, 0x40000u);
    CHECK_EQ(im.nsec, 1u);
    CHECK_EQ(im.sec[0].flags, 1u);
    CHECK_EQ(im.nimp, 1u);
    CHECK_EQ(im.imp[0].at, 0x82001010u);
    CHECK_EQ(im.imp[0].ordinal, 3u);
    CHECK(!strcmp(im.imp[0].library, "xboxkrnl.exe"));
    CHECK_EQ(im.memory_len, 8u);
    rl_xbox360_image_free(&im);
}

TEST(xbox360_a_bad_load_image_is_refused)
{
    uint8_t b[256];
    size_t n = image(b, 0x83000000u);
    rl_xbox360_image im;
    CHECK_EQ(rl_xbox360_image_parse(&im, b, n), -1);
    n = image(b, 0x82001000u);
    CHECK_EQ(rl_xbox360_image_parse(&im, b, n - 1), -1);
    b[0] = 'X';
    CHECK_EQ(rl_xbox360_image_parse(&im, b, n), -1);
}

TEST(xbox360_exports_are_found_by_library_and_ordinal)
{
    CHECK(rl_xbox360_kernel_find("xboxkrnl.exe", 3) != NULL);
    CHECK(!strcmp(rl_xbox360_export_name("xboxkrnl.exe", 3), "DbgPrint"));
    CHECK(rl_xbox360_kernel_find("xam.xex", 3) == NULL);
    CHECK(rl_xbox360_kernel_find("xboxkrnl.exe", 0x7FFF) == NULL);
}

TEST(xbox360_dbgprint_formats_register_arguments)
{
    uint8_t *mem = calloc(1, 0x1000);
    CHECK(mem != NULL);
    rl_ctx *c = calloc(1, sizeof *c);
    CHECK(c != NULL);
    strcpy((char *)mem + 0x100, "%s=%d %08x %u%%");
    strcpy((char *)mem + 0x200, "n");
    c->r[3] = 0x100;
    c->r[4] = 0x200;
    c->r[5] = (uint32_t)-42;
    c->r[6] = 0xBEEF;
    c->r[7] = 7;
    char out[64];
    size_t n = rl_xbox360_format(c, mem, 0x100, 1, out, sizeof out);
    CHECK(!strcmp(out, "n=-42 0000beef 7%"));
    CHECK_EQ(n, strlen("n=-42 0000beef 7%"));
    free(c);
    free(mem);
}
