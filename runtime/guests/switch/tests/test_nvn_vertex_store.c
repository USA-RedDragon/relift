/** @file test_nvn_vertex_store.c
 * @brief A vertex shader writes a physical word beside a deferred report while
 * capturing XFB.
 */
#include "hos.h"
#include "nvn/nvn_priv.h"
#include "nvn/nvn_vk.h"
#include "tc.h"

#include <relift/settings.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <unistd.h>
/** Zstd-compressed vertex SPIR-V: gl_Position = vec4(0,0,0,1), gl_PointSize =
 * 1, XFB buffer 0 (stride 16, offset 0) receives 12u, and a physical uint at
 * the address in set 1, binding 1, member 0.xy receives 73u. */
static const uint8_t point_frame[] = {
    0x28, 0xb5, 0x2f, 0xfd, 0x64, 0x78, 0x03, 0x6d, 0x0e, 0x00, 0x52, 0x8e,
    0x2f, 0x34, 0x60, 0x6d, 0xd2, 0x18, 0x90, 0x20, 0xd4, 0x04, 0x41, 0x10,
    0x04, 0x41, 0x10, 0x04, 0xa9, 0x35, 0xbc, 0xaf, 0x6b, 0xe4, 0x94, 0xef,
    0x46, 0x0b, 0xbb, 0x0e, 0x38, 0x38, 0xda, 0x57, 0xc4, 0x22, 0x29, 0x8d,
    0x92, 0xb7, 0xc8, 0x31, 0x9a, 0xa5, 0x6d, 0x96, 0x10, 0x02, 0x39, 0xf1,
    0xed, 0xde, 0x7b, 0xcb, 0xbd, 0x53, 0xbb, 0x27, 0x76, 0xa7, 0xc4, 0x3f,
    0x0c, 0x0a, 0x23, 0x73, 0x8d, 0x8a, 0x2b, 0x63, 0xd9, 0x3f, 0x34, 0x7e,
    0xf1, 0xc7, 0xdf, 0x28, 0x71, 0x89, 0x85, 0x61, 0xc6, 0xcf, 0xd9, 0xe8,
    0xc9, 0xce, 0xc9, 0x10, 0x0e, 0xaa, 0xc1, 0x17, 0xec, 0x00, 0xe6, 0xba,
    0x58, 0xe6, 0x0f, 0x16, 0x24, 0x56, 0x45, 0xb9, 0x89, 0x42, 0x60, 0x78,
    0x26, 0xaf, 0x01, 0xc3, 0x31, 0x00, 0x07, 0xf8, 0xf5, 0x73, 0x78, 0xe6,
    0xcf, 0x7e, 0xf9, 0x8e, 0xd9, 0x35, 0xef, 0x8b, 0xb6, 0x6d, 0xc2, 0x9a,
    0xbf, 0x62, 0xd8, 0xbb, 0xd1, 0xb6, 0x0d, 0x1c, 0xb4, 0xfb, 0x5c, 0x1c,
    0xe3, 0x7f, 0x7b, 0xb4, 0x57, 0x7f, 0xfd, 0x09, 0x7e, 0x09, 0xc4, 0x83,
    0xe3, 0xe3, 0x87, 0x57, 0xa6, 0xa6, 0x26, 0xef, 0x13, 0x84, 0x27, 0xa2,
    0xd3, 0x21, 0x12, 0xd2, 0x09, 0x6d, 0x84, 0x40, 0xf2, 0xe8, 0x69, 0x89,
    0xc7, 0xfd, 0xb6, 0x6e, 0x58, 0x3a, 0xda, 0xc9, 0xa7, 0xf6, 0x36, 0x80,
    0xa3, 0xa8, 0x11, 0x46, 0xb1, 0x30, 0x29, 0x28, 0x48, 0xa1, 0x31, 0x60,
    0x82, 0x21, 0x87, 0xca, 0x3c, 0x10, 0x78, 0x26, 0x27, 0x49, 0x6b, 0xd7,
    0x79, 0xab, 0x98, 0x39, 0xf1, 0xaf, 0x2f, 0xe3, 0x54, 0x3b, 0x94, 0x5b,
    0xb1, 0x2f, 0x30, 0x3e, 0x9e, 0xe9, 0x52, 0xe2, 0xfb, 0xda, 0xd7, 0xa9,
    0xe4, 0x08, 0x7f, 0xfe, 0xfc, 0x33, 0x2a, 0x0f, 0xd7, 0x33, 0x13, 0xeb,
    0x43, 0x78, 0x62, 0xcc, 0x8d, 0xc9, 0x61, 0xf8, 0x88, 0xc9, 0x30, 0x32,
    0xef, 0x8e, 0xec, 0xd5, 0x48, 0x1c, 0xc1, 0xe5, 0xcf, 0x32, 0x42, 0x38,
    0xb2, 0x00, 0x1b, 0xe4, 0xb3, 0x15, 0x5d, 0xde, 0xf6, 0xae, 0xf4, 0x92,
    0xf0, 0xbb, 0xd9, 0x9b, 0x09, 0x2f, 0xe2, 0xc0, 0x83, 0x27, 0x18, 0x9f,
    0xfd, 0xf5, 0xcf, 0xdd, 0xe6, 0xb4, 0xc7, 0x3c, 0x8b, 0xac, 0xd5, 0x07,
    0xaf, 0xf4, 0x58, 0xd7, 0x1e, 0xba, 0xe9, 0x7d, 0xfc, 0x7c, 0xe0, 0x2f,
    0xc7, 0xf4, 0x57, 0x34, 0x4f, 0x86, 0xcd, 0x3f, 0x99, 0x68, 0xe0, 0x1d,
    0xf1, 0x47, 0x8f, 0xb7, 0xd1, 0x79, 0x3f, 0x1f, 0xd9, 0xe3, 0x72, 0x16,
    0x7d, 0x7b, 0x17, 0x75, 0x1c, 0x7e, 0x82, 0x73, 0xe7, 0x53, 0x32, 0x63,
    0xeb, 0x1d, 0xcf, 0x86, 0xda, 0x3e, 0xf5, 0x97, 0x47, 0x71, 0xd8, 0xbe,
    0xa6, 0xce, 0xfb, 0x09, 0x39, 0x80, 0x07, 0xc5, 0x7c, 0x5b, 0xdf, 0x3c,
    0x4f, 0xf3, 0x71, 0x17, 0xd0, 0x96, 0xf0, 0x03, 0x7b, 0x60, 0xfe, 0x72,
    0x8f, 0x8f, 0x3e, 0xcd, 0x38, 0xdb, 0xa0, 0xa2, 0xf6, 0x90, 0xdf, 0xb6,
    0x61, 0x22, 0x93, 0x3e, 0xcd, 0x14, 0x11, 0x7f, 0xd9, 0x7a, 0x3d, 0x70,
    0x0c, 0xda, 0x8e, 0x1b, 0xbb, 0xfb, 0xbd, 0xd6, 0xb2, 0x8f, 0x06, 0x9b,
    0xe8, 0x75, 0x7b, 0x01, 0xaa, 0xd7, 0x03, 0xa6, 0x25, 0xcb, 0x7b, 0x9e,
    0x54, 0x90, 0x1b, 0x77, 0xbe, 0x4d, 0x14, 0x52, 0xab, 0xe7, 0xbc, 0xa5,
    0xa5, 0x7a, 0xff, 0x0e, 0x1b, 0xaa, 0xf9,
};
static bool point_table(const char *path, const char key[65]) {
  uint8_t header[60] = "RLSPV002";
  rl_st32(header, 8, 1);
  for (unsigned i = 0; i < 32; ++i) {
    unsigned b;
    if (sscanf(key + 2 * i, "%2x", &b) != 1)
      return false;
    header[12 + i] = (uint8_t)b;
  }
  rl_st64(header, 44, sizeof header);
  rl_st32(header, 52, sizeof point_frame);
  rl_st32(header, 56, 1144 / 4);
  FILE *f = fopen(path, "wb");
  if (!f)
    return false;
  bool ok = fwrite(header, 1, sizeof header, f) == sizeof header &&
            fwrite(point_frame, 1, sizeof point_frame, f) == sizeof point_frame;
  return fclose(f) == 0 && ok;
}

static PFN_vkCmdCopyBuffer copy_buffer;
static unsigned bitmaps;
static void count_copy(VkCommandBuffer cb, VkBuffer src, VkBuffer dst,
                       uint32_t n, const VkBufferCopy *regions) {
  for (uint32_t i = 0; i < n; ++i)
    if (regions[i].size == 131072)
      ++bitmaps;
  copy_buffer(cb, src, dst, n, regions);
}
static unsigned waits;
static PFN_vkWaitForFences wait_fences;
static VkResult count_wait(VkDevice dev, uint32_t n, const VkFence *f,
                           VkBool32 all, uint64_t t) {
  __atomic_fetch_add(&waits, 1, __ATOMIC_RELAXED);
  return wait_fences(dev, n, f, all, t);
}
static uint64_t start_meter(void) {
  copy_buffer = (PFN_vkCmdCopyBuffer)g.fns.f[VKG_vkCmdCopyBuffer];
  g.fns.f[VKG_vkCmdCopyBuffer] = (void (*)(void))count_copy;
  wait_fences = (PFN_vkWaitForFences)g.fns.f[VKG_vkWaitForFences];
  g.fns.f[VKG_vkWaitForFences] = (void (*)(void))count_wait;
  return nvn_vk_submitted();
}
static bool meter(uint64_t seq, unsigned submits, unsigned maps) {
  uint64_t added = nvn_vk_submitted() - seq;
  unsigned w = __atomic_load_n(&waits, __ATOMIC_RELAXED);
  printf("meter submits=%lu waits=%u bitmaps=%u\n", added, w, bitmaps);
  return added == submits && w == 0 && bitmaps == maps;
}
static void probe(bool mirror, int kind) {
  const char *base = getenv("TMPDIR");
  char dir[4096], path[4120];
  snprintf(dir, sizeof dir, "%s/relift-xfb-replay-XXXXXX",
           base && *base ? base : "/tmp");
  CHECK(mkdtemp(dir));
  snprintf(path, sizeof path, "%s/table.rlspv", dir);
  CHECK_EQ(setenv("RELIFT_NVN_SHADERS", dir, 1), 0);
  rl_ctx *c = t_boot(NULL);
  CHECK_EQ(rl_settings_set("nvn.memory", mirror ? "mirror" : "auto"),
           RL_SETTING_OK);
  uint64_t heap = t_heap(c, 0x400000), hp = hos.vm.host_page;
  uint64_t at = (heap + 0x40000 + hp - 1) / hp * hp, pool = heap + 0x200,
           code = heap + 0x2000;
  CHECK(nvn_pool_make(pool, at, 4 * hp, 0));
  uint64_t gpu = nvn_pool_gpu(pool), ctrl = gpu + 0x400;
  bool available = g.xfb_draw_stride_limit >= 24 && g.query_ok && gpu != at;
  CHECK(available || !getenv("RELIFT_VK_REQUIRE"));
  if (!available) {
    printf("  skipped: no Vulkan byte-count draw, pipeline stats or pool "
           "backing\n");
    return;
  }
  CHECK_EQ(nvn_mirror_guest(at, 4 * hp), mirror);
  static const uint8_t end[16] = {0x47, 0x79, 0,    0,    0xf0, 0xff,
                                  0xff, 0xff, 0xff, 0xff, 0x83, 0x03};
  memcpy(t_mem() + code, end, sizeof end);
  char key[65];
  uint64_t len;
  CHECK(nvn_shader_key(t_mem(), code, key, &len));
  CHECK(point_table(path, key));
  char iface[4120];
  snprintf(iface, sizeof iface, "%s/table.rlspi", dir);
  FILE *f = fopen(iface, "wb");
  CHECK(f);
  bool ranged = kind == 3;
  uint8_t empty_iface[100] = "RLSPI006";
  rl_st32(empty_iface, 8, 1);
  for (int i = 0; i < 32; i++) {
    unsigned x;
    CHECK_EQ(sscanf(key + 2 * i, "%2x", &x), 1);
    empty_iface[12 + i] = x;
  }
  rl_st32(empty_iface, 48, ranged ? 3 : 2);
  rl_st32(empty_iface, 68, NVN_IFACE_GLOBAL_STORE);
  rl_st32(empty_iface, 52, NVN_IFACE_XFB);
  rl_st32(empty_iface, 60, 16);
  if (ranged) {
    rl_st32(empty_iface, 80, 1);
    rl_st32(empty_iface, 84, NVN_IFACE_STORE_RANGE);
    rl_st32(empty_iface, 88, 1u << 16);
    rl_st32(empty_iface, 96, 0x000ffffd);
  }
  size_t bytes = ranged ? 100 : 84;
  CHECK_EQ(fwrite(empty_iface, 1, bytes, f), bytes);
  CHECK_EQ(fclose(f), 0);
  CHECK(!getenv("RELIFT_NVN_SPV_OVERRIDE"));

  nvn_shader_tables_reopen();
  static nvn_gfx st;
  nvn_gfx_init(&st);

  st.viewports[0][2] = st.viewports[0][3] = 8;
  st.xfb.stride0 = 24;
  replay r = {.c = c, .mem = t_mem(), .st = &st};
  uint64_t guest = at + 0x400;

  CHECK(g.transform_feedback);
  st.code[0] = code;
  st.consts[0].addr = at + 0x2000;
  st.consts[0].size = 16;
  rl_st64(t_mem(), at + 0x2000, ctrl);
  st.xfb.addr[0] = ctrl + 0x200;
  st.xfb.size[0] = 64;
  nvn_cmd begin = {.op = NVN_CMD_BEGIN_TRANSFORM_FEEDBACK,
                   .x = {0, gpu + 0x800}};
  nvn_cmd endcap = {.op = NVN_CMD_END_TRANSFORM_FEEDBACK,
                    .x = {0, gpu + 0x800}};
  nvn_cmd draw = {.op = NVN_CMD_DRAW_ARRAYS,
                  .x = {0, kind == 2 ? 1 : 0, 0, kind == 2 ? 2 : 1}};
  nvn_cmd rep = {.op = NVN_CMD_REPORT_VALUE, .x = {0, 44, ctrl}};
  nvn_cmd pad = {.op = NVN_CMD_REPORT_VALUE, .x = {0, 55, ctrl + 32}};
  CHECK_EQ(nvn_vk_cmd(&r, &begin), RL_OK);
  uint64_t seq = start_meter();
  if (kind > 0)
    CHECK_EQ(nvn_vk_cmd(&r, &rep), RL_OK);
  if (kind >= 0)
    CHECK_EQ(nvn_vk_cmd(&r, &pad), RL_OK);
  CHECK_EQ(nvn_vk_cmd(&r, &draw), RL_OK);
  CHECK_EQ(nvn_vk_cmd(&r, &endcap), RL_OK);
  bool ordered = meter(seq, 0, 0);
  CHECK(nvn_vk_flush(&r));
  CHECK(nvn_vk_reading_guest(guest, 64));
  meter(seq, 0, 0);
  printf("final=%u gap=%u ts=%lu count=%u\n", rl_ld32(t_mem(), guest),
         rl_ld32(t_mem(), guest + 32), rl_ld64(t_mem(), guest + 8),
         rl_ld32(t_mem(), at + 0x804));
  CHECK_EQ(rl_ld32(t_mem(), guest), 73);
  CHECK_EQ(rl_ld32(t_mem(), guest + 32), kind >= 0 ? 55 : 0);
  if (kind > 0)
    CHECK(rl_ld64(t_mem(), guest + 8));
  CHECK_EQ(rl_ld32(t_mem(), at + 0x804), kind == 2 ? 32 : 16);
  if (kind == 2)
    CHECK_EQ(rl_ld32(t_mem(), guest + 0x200 + 16), 12);
  CHECK_EQ(rl_ld32(t_mem(), guest + 0x200), 12);
  CHECK(ordered);
  g.fns.f[VKG_vkCmdCopyBuffer] = (void (*)(void))copy_buffer;
  g.fns.f[VKG_vkWaitForFences] = (void (*)(void))wait_fences;
  remove(path);
  remove(iface);
  rmdir(dir);
}
TEST(nvn_vertex_store_direct) { probe(false, 1); }
TEST(nvn_vertex_store_mirror) { probe(true, 1); }
TEST(nvn_vertex_store_control) { probe(false, 0); }
TEST(nvn_vertex_store_line_direct) { probe(false, 2); }
TEST(nvn_vertex_store_line_mirror) { probe(true, 2); }
TEST(nvn_vertex_store_no_reports) { probe(false, -1); }
TEST(nvn_vertex_store_ranged) { probe(true, 3); }
#endif
