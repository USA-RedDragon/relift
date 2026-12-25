/// Part of relift, MIT licensed. The screen and video-interface pieces
/// MAME's NICK device uses: a 1024 x 312 bitmap and a 64 us scanline, as
/// MAME's ep64 driver configures its screen. No MAME code.
#ifndef RELIFT_MAME_EP_SHIM_SCREEN_H
#define RELIFT_MAME_EP_SHIM_SCREEN_H

#include "emu.h"

class screen_device
{
public:
	void register_screen_bitmap(bitmap_rgb32 &b) { b.allocate(1024, 312); }
	attotime time_until_pos(int, int) const { return attotime::zero; }
	attotime scan_period() const { return attotime::from_hz(15625); }
};

class device_video_interface
{
public:
	device_video_interface(const machine_config &, device_t &) {}
	virtual ~device_video_interface() = default;
	template <typename T> void set_screen(T &&) {}
	screen_device &screen() { return m_screen; }

private:
	screen_device m_screen;
};

#endif
