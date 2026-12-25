#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

namespace enlarge
{
	struct Plane
	{
		uint32_t w = 0, h = 0;
		std::vector<uint8_t> v;

		Plane() = default;
		Plane(uint32_t w, uint32_t h) : w(w), h(h), v(size_t(w) * h) {}
		uint8_t* row(uint32_t y) { return v.data() + size_t(y) * w; }
		const uint8_t* row(uint32_t y) const { return v.data() + size_t(y) * w; }
	};
	struct Cells { uint32_t w = 0, h = 0; };
	enum class Way { Blocks, Smooth, Letters };

	class Axis
	{
	  public:
		struct Taps { uint32_t at[4]; float weight[4]; };

		Axis(uint32_t size, uint32_t cell, uint32_t scale) : m_taps(size_t(size) * scale)
		{
			for (uint32_t i = 0; i < m_taps.size(); i++)
			{
				const uint32_t own = i / scale, first = cell ? own - own % (cell + 1) : 0, last = cell ? std::min(first + cell, size - 1) : size - 1;
				const float centre = (i + 0.5f) / scale - 0.5f, left = std::floor(centre);
				for (int k = 0; k < 4; k++)
				{
					const float at = left - 1 + k;
					m_taps[i].at[k] = uint32_t(std::clamp(at, float(first), float(last)));
					m_taps[i].weight[k] = bump(std::abs(centre - at));
				}
			}
		}
		const Taps& operator[](uint32_t i) const { return m_taps[i]; }

	  private:
		static float bump(float d)
		{
			if (d >= 2)
				return 0;
			return d < 1 ? 1 + d * d * (1.5f * d - 2.5f) : 2 + d * (d * (2.5f - 0.5f * d) - 4);
		}
		std::vector<Taps> m_taps;
	};

	template <typename F> void rows(uint32_t count, size_t work, F f)
	{
		const uint32_t helpers = work < 60000 ? 0 : 5;
		std::vector<std::thread> crew;
		for (uint32_t i = 0; i < helpers; i++)
			crew.emplace_back([=] {
				for (uint32_t y = i + 1; y < count; y += helpers + 1)
					f(y);
			});
		for (uint32_t y = 0; y < count; y += helpers + 1)
			f(y);
		for (std::thread& one : crew)
			one.join();
	}

	inline Plane blocks(const Plane& in, uint32_t scale)
	{
		Plane out(in.w * scale, in.h * scale);
		for (uint32_t y = 0; y < out.h; y++)
			if (y % scale)
				memcpy(out.row(y), out.row(y - 1), out.w);
			else
				for (uint32_t x = 0; x < out.w; x++)
					out.row(y)[x] = in.row(y / scale)[x / scale];
		return out;
	}

	inline Plane resample(const Plane& in, uint32_t scale, Cells cells, bool letters)
	{
		Plane out(in.w * scale, in.h * scale);
		const Axis across(in.w, cells.w, scale), down(in.h, cells.h, scale);
		const size_t work = out.v.size();
		std::vector<float> wide(size_t(out.w) * in.h), brightest(letters ? wide.size() : 0);
		rows(in.h, work, [&](uint32_t y) {
			const uint8_t* from = in.row(y);
			for (uint32_t x = 0; x < out.w; x++)
			{
				const auto& [at, weight] = across[x];
				float sum = 0, most = 0;
				for (int k = 0; k < 4; k++)
					sum += weight[k] * from[at[k]], most = std::max(most, float(from[at[k]]));
				wide[size_t(y) * out.w + x] = sum;
				if (letters)
					brightest[size_t(y) * out.w + x] = most;
			}
		});
		const float steepness = 0.4f + 0.7f * scale;
		rows(out.h, work, [&](uint32_t y) {
			const auto& [at, weight] = down[y];
			uint8_t* to = out.row(y);
			for (uint32_t x = 0; x < out.w; x++)
			{
				float v = 0;
				for (int k = 0; k < 4; k++)
					v += weight[k] * wide[size_t(at[k]) * out.w + x];
				if (letters)
				{
					float full = 0;
					for (int k = 0; k < 4; k++)
						full = std::max(full, brightest[size_t(at[k]) * out.w + x]);
					v = full < 8 ? 0 : full * std::clamp(0.5f + (v / full - 0.5f) * steepness, 0.0f, 1.0f);
				}
				to[x] = uint8_t(std::clamp(v, 0.0f, 255.0f) + 0.5f);
			}
		});
		return out;
	}

	inline Plane apply(const Plane& in, uint32_t scale, Cells cells, Way way)
	{
		if (scale < 2)
			return in;
		return way == Way::Blocks ? blocks(in, scale) : resample(in, scale, cells, way == Way::Letters);
	}

	inline Plane half(const Plane& in)
	{
		Plane out(in.w / 2, in.h / 2);
		for (uint32_t y = 0; y < out.h; y++)
			for (uint32_t x = 0; x < out.w; x++)
			{
				const uint8_t *top = in.row(2 * y) + 2 * x, *low = in.row(2 * y + 1) + 2 * x;
				out.row(y)[x] = uint8_t((top[0] + top[1] + low[0] + low[1] + 2) >> 2);
			}
		return out;
	}
}
