#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace glyphs
{
	constexpr int kSheet = 1, kDevice = 2, kDeviceParts = 7;

	struct Ink
	{
		int w = 0, h = 0;
		std::vector<uint8_t> v;
	};
	Ink lettering(const std::string& text, float cap);

	int picture_of(const uint8_t* at, uint32_t room, bool bc4, uint32_t w, uint32_t h);
	uint32_t generation();
	int device();
	void draw_sheet(const uint8_t* plain, const uint8_t* base, uint32_t w, uint32_t h, uint32_t scale, uint8_t* out);
	bool draw_picture(int code, const uint8_t* plain, uint32_t w, uint32_t h, uint32_t scale, uint8_t* out);
	bool draw_device(int device, int part, uint32_t w, uint32_t h, uint8_t* out);
}
