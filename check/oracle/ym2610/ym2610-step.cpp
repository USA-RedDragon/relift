#include "ymfm_opn.h"

#include <cstdint>
#include <cstdio>

struct Host : ymfm::ymfm_interface {
  uint64_t now = 0;
  int64_t expiry[2] = {-1, -1};
  uint64_t busy_end = 0;
  void ymfm_set_timer(uint32_t tnum, int32_t duration) override {
    expiry[tnum] = duration < 0 ? -1 : (int64_t)now + duration;
  }
  void ymfm_set_busy_end(uint32_t clocks) override { busy_end = now + clocks; }
  bool ymfm_is_busy() override { return now < busy_end; }
  void ymfm_update_irq(bool asserted) override { printf("i %d\n", asserted ? 1 : 0); }
  uint8_t ymfm_external_read(ymfm::access_class type, uint32_t address) override {
    if (type != ymfm::ACCESS_ADPCM_A && type != ymfm::ACCESS_ADPCM_B) return 0;
    return (uint8_t)(((uint32_t)(address * 2654435761u)) >> 13);
  }
  void fire(ymfm::ym2610 &chip, uint32_t t) { m_engine->engine_timer_expired(t); (void)chip; }
};

struct Chip {
  Host host;
  ymfm::ym2610 ym;
  uint64_t samples = 0;
  Chip() : ym(host) {
    ym.set_fidelity(ymfm::OPN_FIDELITY_MIN);
    ym.reset();
  }
  void until(uint64_t t) {
    for (;;) {
      uint64_t next = (samples + 1) * 144;
      int which = -1;
      uint64_t best = next;
      for (int i = 0; i < 2; i++)
        if (host.expiry[i] >= 0 && (uint64_t)host.expiry[i] < best) {
          best = (uint64_t)host.expiry[i];
          which = i;
        }
      if (best > t) break;
      host.now = best;
      if (which < 0) {
        ymfm::ym2610::output_data o;
        ym.generate(&o, 1);
        printf("%d %d %d\n", o.data[0], o.data[1], o.data[2]);
        samples++;
      } else {
        host.expiry[which] = -1;
        host.fire(ym, (uint32_t)which);
      }
    }
    if (t > host.now) host.now = t;
  }
};

int main() {
  Chip chip;
  char line[128];
  while (fgets(line, sizeof line, stdin)) {
    unsigned long long t;
    char kind[8];
    unsigned p = 0, v = 0;
    if (sscanf(line, "%llu %7s %u %u", &t, kind, &p, &v) < 2) continue;
    chip.until(t);
    if (kind[0] == 'w')
      chip.ym.write(p, (uint8_t)v);
    else if (kind[0] == 'r')
      printf("r %u\n", chip.ym.read(p));
  }
  return 0;
}
