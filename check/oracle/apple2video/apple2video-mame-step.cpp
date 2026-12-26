#include "emu.h"
#define private public
#define protected public
#include "apple2video.h"

#include <vector>

namespace {

constexpr int kDots = 560;
constexpr int kLines = 192;
constexpr size_t kRomSize = 4096;
constexpr size_t kHeader = 8;
constexpr size_t kScenario = kHeader + 65536 + 65536;

enum { F_TEXT = 1, F_MIXED = 2, F_PAGE2 = 4, F_HIRES = 8, F_STORE80 = 16, F_COL80 = 32, F_ALT = 64, F_DHIRES = 128 };

struct Scenario {
	unsigned model, flags_a, flags_b, swcol, swline, flash;
	const uint8_t *main_ram;
	const uint8_t *aux_ram;
};

struct Renderer {
	machine_config mc;
	running_machine rm;
	a2_video_device dev;
	bitmap_ind16 bmp;
	const Scenario &sc;
	bool e;

	Renderer(const Scenario &s, uint8_t *rom) : dev(mc, "v", nullptr, 0), bmp(kDots, kLines), sc(s), e(s.model >= 2)
	{
		dev.m_machine = &rm;
		dev.set_base_model(e ? a2_video_device::model::IIE : a2_video_device::model::II);
		dev.set_ram_pointers(const_cast<uint8_t *>(s.main_ram), e ? const_cast<uint8_t *>(s.aux_ram) : nullptr);
		dev.set_ram_masks(0xffff, 0xffff);
		dev.set_char_pointer(rom, int(kRomSize));
		dev.device_start();
		dev.device_reset();
		if (e)
			dev.m_screen.frame = s.flash ? 0 : 0x10;
		else
			rm.now.ns = s.flash ? 250000000 : 0;
	}

	void set_flags(unsigned f)
	{
		dev.m_graphics = !(f & F_TEXT);
		dev.m_mix = (f & F_MIXED) != 0;
		dev.m_page2 = (f & F_PAGE2) != 0;
		dev.m_hires = (f & F_HIRES) != 0;
		dev.m_80store = (f & F_STORE80) != 0;
		dev.m_80col = (f & F_COL80) != 0;
		dev.m_altcharset = (f & F_ALT) != 0;
		dev.m_dhires = (f & F_DHIRES) != 0;
	}

	void draw(int left, int right, int top, int bottom)
	{
		if (left > right || top > bottom)
			return;
		rectangle r(left, right, top, bottom);
		if (e)
			dev.screen_update<a2_video_device::model::IIE, true, false>(dev.m_screen, bmp, r);
		else
			dev.screen_update<a2_video_device::model::II, true, true>(dev.m_screen, bmp, r);
	}

	void render(unsigned config)
	{
		dev.m_vidconfig.value = config;
		bmp.fill(0xffff);
		set_flags(sc.flags_a);
		if (!sc.swcol) {
			draw(0, kDots - 1, 0, kLines - 1);
			return;
		}
		int line = int(sc.swline);
		int col = int(sc.swcol) * 14;
		draw(0, kDots - 1, 0, line - 1);
		draw(0, col - 1, line, line);
		set_flags(sc.flags_b);
		draw(col, kDots - 1, line, line);
		draw(0, kDots - 1, line + 1, kLines - 1);
	}
};

}

int main(int argc, char **argv)
{
	if (argc != 4)
		return 2;
	FILE *fr = fopen(argv[2], "rb");
	if (!fr)
		return 1;
	std::vector<uint8_t> roms(4 * kRomSize);
	if (fread(roms.data(), 1, roms.size(), fr) != roms.size())
		return 1;
	fclose(fr);
	FILE *fi = fopen(argv[1], "rb");
	FILE *fo = fopen(argv[3], "wb");
	if (!fi || !fo)
		return 1;
	std::vector<uint8_t> buf(kScenario);
	std::vector<uint8_t> out;
	while (fread(buf.data(), 1, kScenario, fi) == kScenario) {
		Scenario sc{buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], &buf[kHeader], &buf[kHeader + 65536]};
		unsigned kind = sc.model < 2 ? 0 : ((sc.flags_a & F_ALT) ? (sc.model == 2 ? 2 : 3) : 1);
		unsigned kind_b = sc.model < 2 ? 0 : ((sc.flags_b & F_ALT) ? (sc.model == 2 ? 2 : 3) : 1);
		if (sc.swcol && kind != kind_b)
			return 3;
		Renderer r(sc, &roms[kind * kRomSize]);
		out.clear();
		r.render(4);
		for (int y = 0; y < kLines; y++)
			for (int x = 0; x < kDots; x++)
				out.push_back(r.bmp.pix(y, x) == 15 ? 1 : 0);
		fwrite(out.data(), 1, out.size(), fo);
		for (unsigned config : {0u, 0xA0u}) {
			r.render(config);
			out.clear();
			for (int y = 0; y < kLines; y++)
				for (int x = 0; x < kDots; x++) {
					rgb_t c = r.dev.pen_color(r.bmp.pix(y, x) & 15);
					out.push_back(c.r());
					out.push_back(c.g());
					out.push_back(c.b());
					out.push_back(0xff);
				}
			fwrite(out.data(), 1, out.size(), fo);
		}
	}
	fclose(fi);
	fclose(fo);
	return 0;
}
