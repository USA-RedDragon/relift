/* Host C ABI smoke: register real v1 callbacks and retry one resident draw. */
#include "rlfl.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#if UINTPTR_MAX == UINT64_MAX
_Static_assert(sizeof(rlfl_texture_views_v1) == 32 &&
                   offsetof(rlfl_texture_views_v1, query) == 16,
               "v1 config");
_Static_assert(sizeof(rlfl_view_key_v1) == 40 &&
                   offsetof(rlfl_view_key_v1, address) == 16,
               "v1 key");
_Static_assert(sizeof(rlfl_map_v1) == 48 && offsetof(rlfl_map_v1, rgba) == 32,
               "v1 map");
_Static_assert(sizeof(rlfl_draw_v1) == 512 &&
                   offsetof(rlfl_draw_v1, maps) == 88,
               "v1 draw");
#endif

#define TEX (0xe86u << 5)
#define SIDE 128u
#define PIXELS (SIDE * SIDE)
#define TOKEN UINT64_C(0x1234567887654321)
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      fprintf(stderr, "rlfl_views:%d: %s\n", __LINE__, #c);                    \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)

typedef struct probe {
  uint8_t *ram;
  unsigned queries, attempts, finishes, reports;
  uint64_t epoch;
  const float *vertices;
  const uint32_t *regs;
} probe;

static uint64_t stamp(void *user, uint32_t addr, uint32_t len) {
  CHECK(user && addr == TEX && len == PIXELS * 2);
  return 0;
}

static uint64_t query(void *user, const rlfl_view_key_v1 *key) {
  probe *p = user;
  CHECK(p->queries++ == 0 && key->binding_epoch != 0 && key->generation == 0);
  CHECK(key->address == TEX && key->byte_len == PIXELS * 2);
  CHECK(key->width == SIDE && key->height == SIDE && key->stride == SIDE * 8 &&
        key->format == 4);
  p->epoch = key->binding_epoch;
  return TOKEN;
}

static uint32_t landing(void *user, uint32_t *address) {
  probe *p = user;
  CHECK(p->attempts == 1 && p->reports++ == 0);
  *address = TEX;
  return PIXELS * 2;
}

static int draw(void *user, const rlfl_draw_v1 *d) {
  probe *p = user;
  const rlfl_map_v1 *m = &d->maps[0];
  CHECK(d->binding_epoch == p->epoch && d->key && d->prim == RLFL_TRIANGLES);
  CHECK(d->vert_words && d->frag_words && d->vert[0] == 0x07230203 &&
        d->frag[0] == 0x07230203);
  CHECK(d->vertex_count == 36 && d->vertices && d->regs_words > 0x1208 &&
        d->regs[0x1128] == 0x049040);
  CHECK(d->viewport[2] == 4096 && d->scissor[2] == 640);
  CHECK(m->width == SIDE && m->height == SIDE && m->levels == 1);
  CHECK(m->wrap_s == 1 && m->wrap_t == 1 && m->mag_linear == 1);
  for (unsigned i = 1; i < RLFL_MAPS; i++)
    CHECK(!d->maps[i].kind);
  if (p->attempts++ == 0) {
    CHECK(m->kind == RLFL_MAP_RESIDENT_IMAGE && m->token == TOKEN && !m->id &&
          !m->rgba);
    p->vertices = d->vertices;
    p->regs = d->regs;
    for (unsigned i = 0; i < PIXELS; i++)
      p->ram[TEX + i * 2] =
          0xf8; /* Land red RGB565 on rejection, before the new RAM read. */
    return RLFL_DRAW_NEED_CPU;
  }
  CHECK(p->attempts == 2 && p->vertices == d->vertices && p->regs == d->regs);
  CHECK(m->kind == RLFL_MAP_CPU_RGBA && m->token == 0 && m->rgba);
  for (unsigned i = 0; i < PIXELS; i++) {
    const uint8_t *px = m->rgba + i * 4;
    CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0 && px[3] == 255);
  }
  return RLFL_DRAW_OK;
}

static void legacy(void *user, const rlfl_draw *d) {
  (void)user;
  (void)d;
  CHECK(0 && "typed draw also reached ABI4 sink");
}

static void finish(void *user) {
  probe *p = user;
  p->finishes++;
}

int main(int argc, char **argv) {
  CHECK(argc == 2 && rlfl_abi() == RLFL_ABI);
  FILE *f = fopen(argv[1], "rb");
  CHECK(f);
  uint8_t *ram = calloc(1, 24u << 20);
  CHECK(ram);
  probe p = {.ram = ram};
  rlfl_sink sink = {.user = &p, .draw = legacy, .finish = finish};
  rlfl *g = rlfl_new(ram, 24u << 20, &sink);
  CHECK(g && rlfl_set_stamps(g, stamp, &p) == 0);
  {
    rlfl_texture_views_v1 cfg = {RLFL_TEXTURE_VIEWS_V1, sizeof cfg, &p, query,
                                 draw};
    CHECK(rlfl_set_retry_landing_v1(g, landing) == -1);
    CHECK(rlfl_set_texture_views_v1(g, &cfg) == 0);
    CHECK(rlfl_set_retry_landing_v1(g, landing) == 0);
  }
  uint8_t stream[32];
  for (size_t n; (n = fread(stream, 1, sizeof stream, f));)
    CHECK(rlfl_write(g, stream, n) == 0);
  CHECK(!ferror(f) && p.queries == 1 && p.attempts == 2 && p.finishes == 1);
  CHECK(p.reports == 1);
  fclose(f);
  rlfl_free(g);
  free(ram);
  puts("v1: 1 query, 2 typed attempts, exact fresh RGBA, 1 finish, no legacy "
       "draw");
  return 0;
}
