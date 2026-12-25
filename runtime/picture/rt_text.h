#pragma once
#include <cstdint>
#include <string>

namespace rt
{
	enum Part : uint32_t
	{
		Sun = 1,
		Light = 2,
		Cube = 4,
		Plain = 8,
		Skin = 16
	};
	struct Wanted
	{
		bool shadows, mirror, shine, bounce;
	};

	uint32_t part_of(uint64_t shader);
	void write_places(std::string& source);
	void read_light(std::string& source, uint32_t part, const Wanted& wanted);
}
