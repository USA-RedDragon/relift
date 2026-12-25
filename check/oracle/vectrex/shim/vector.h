#pragma once
#include "emu.h"
struct rectangle {
	int min_x = 0, max_x = 399, min_y = 0, max_y = 299;
	int width() const { return max_x - min_x + 1; }
	int height() const { return max_y - min_y + 1; }
};
struct vector_device {
	rectangle va;
	const rectangle &visible_area() const { return va; }
	void clear_list() {}
	void add_point(int, int, rgb_t, int) {}
};
