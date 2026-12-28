#include "x64.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
static const rl_guest_desc guest = {.name = "test",
                                    .page_size = 4096,
                                    .address_bits = 47,
                                    .tick_hz = 1000000000};
static uint8_t mem[0x810000];
extern uint64_t orbis_000000800000(rl_ctx *, uint8_t *);
extern const rl_unit rl_unit_orbis;
static unsigned unwind, calls;
static int hook(rl_ctx *c, uint8_t *m, uint32_t code) {
  assert(code == RL_X64_TRAP_SYSCALL && m == mem && c->r[4] == 0x8000 &&
         rl_ld64(mem, 0x8000) == 0x800197);
  calls++;
  if (unwind) {
    c->pend.kind = RL_PEND_UNWIND;
    c->pend.pc = 0xdead;
    c->pend.sp = 0x8030;
    return RL_PENDING;
  }
  c->r[2] += 7;
  return RL_OK;
}
int main(int argc, char **argv) {
  assert(argc == 3 && !rl_core_init(&guest, rl_x64_cpu()));
  const rl_unit *units[] = {&rl_unit_orbis};
  assert(!rl_units_register(units, 1));
  rl_report_set_dir(".");
  struct rl_thread *th = rl_thread_alloc();
  assert(th);
  rl_ctx *c = th->ctx;
  c->time.budget = INT64_MAX;
  c->r[4] = 0x8008;
  rl_st64(mem, 0x8008, 0x123456);
  unsigned i = atoi(argv[1]);
  unwind = atoi(argv[2]);
  rl_x64_set_trap_hook(hook);
  unsigned offsets[18] = {0};
  for (unsigned j = 0; j < 16; j++)
    offsets[j] = 18 + j * 3;
  offsets[16] = 410;
  offsets[17] = 19;
  c->r[2] = 0;
  for (unsigned k = 0; k < 18; k++)
    rl_st32(mem, 0x804000 + 4 * k, offsets[k] - 0x4000);
  c->r[6] = i | UINT64_C(0xabcd00000000);
  uint64_t ret = orbis_000000800000(c, mem);
  if (i < 16 && unwind) {
    assert(calls == 1 && ret == RL_PENDING && c->pend.kind == RL_PEND_UNWIND &&
           c->pend.pc == 0xdead && c->pend.sp == 0x8030);
  } else if (i < 16) {
    assert(calls == 1 && ret == 0x123456 && !c->pend.kind &&
           c->r[4] == 0x8010 && c->r[0] == 135 - i);
  } else {
    assert(!calls && ret == RL_PENDING &&
           c->pend.kind == RL_PEND_EXIT_PROCESS &&
           c->pend.code == RL_EXIT_SOFTWARE && c->pc == 0x800000 + offsets[i]);
  }
  printf(
      "entry=%u unwind=%u calls=%u ret=%llu pending=%d sp=%llu result=%llu\n",
      i, unwind, calls, (unsigned long long)ret, c->pend.kind,
      (unsigned long long)c->r[4], (unsigned long long)c->r[0]);
  rl_thread_free(th);
}