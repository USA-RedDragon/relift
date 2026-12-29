#include <ares/ares.hpp>
#include <component/video/tms9918/tms9918.hpp>
#include <cstdio>

struct Vdp : ares::TMS9918 {
  void step(u32) override {}
  void irq(bool) override {}
  void frame() override {}
};

int main() {
  Vdp vdp;
  vdp.power();
  vdp.vram.allocate(0x4000);
  vdp.control(0x20);
  vdp.control(0x85);
  vdp.vram.write(8, 0x80);
  vdp.vram.write(16, 0x00);
  const u8 sat[] = {0, 8, 1, 0, 0, 8, 2, 0, 0xd0};
  for(unsigned i = 0; i < sizeof sat; ++i) vdp.vram.write(0x1000 + i, sat[i]);

  vdp.sprite.setup(1);
  vdp.sprite.run(8, 1);
  if(vdp.status() & 0x20) {
    std::fputs("A clear pattern bit triggered sprite coincidence\n", stderr);
    return 1;
  }

  vdp.vram.write(16, 0x80);
  vdp.sprite.run(8, 1);
  if(vdp.sprite.output.color != 0 || !(vdp.status() & 0x20)) {
    std::fputs("Two overlapping transparent sprite pixels did not set coincidence without drawing\n", stderr);
    return 1;
  }
  if(vdp.status() & 0x20) {
    std::fputs("A status read did not clear sprite coincidence\n", stderr);
    return 1;
  }
  return 0;
}
