#include "glyphs.h"
#include "icon_shapes.h"
#include "game/pad_plan.h"

#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace
{
	using namespace icon;
	using namespace pads;

	enum Tone : uint8_t { Black = 0, Screen = 22, Dark = 48, Ink = 84, Band = 160, Edge = 192, Seam = 204, Grip = 216, Body = 243, Face = 253 };

	struct Corner { float x, y; bool sharp = false; };

	auto outline(const std::vector<Corner>& at)
	{
		constexpr int kSteps = 8;
		struct Side { float x, y, ux, uy, square, to_y; };
		const size_t n = at.size();
		const auto along = [&](size_t from, size_t to) {
			const float dx = at[to].x - at[from].x, dy = at[to].y - at[from].y, length = std::max(std::hypot(dx, dy), 1e-3f);
			return std::array<float, 2>{ dx / length, dy / length };
		};
		std::vector<std::array<float, 2>> path;
		for (size_t i = 0; i < n; i++)
		{
			const size_t next = (i + 1) % n, before = (i + n - 1) % n, after = (i + 2) % n;
			const Corner &a = at[i], &b = at[next];
			const float length = std::hypot(b.x - a.x, b.y - a.y);
			const auto out = a.sharp ? along(i, next) : along(before, next), in = b.sharp ? along(i, next) : along(i, after);
			for (int k = 0; k < kSteps; k++)
			{
				const float t = float(k) / kSteps, u = 1 - t, a0 = u * u * (1 + 2 * t), b0 = t * t * (3 - 2 * t), a1 = t * u * u * length, b1 = -t * t * u * length;
				path.push_back({ a0 * a.x + b0 * b.x + a1 * out[0] + b1 * in[0], a0 * a.y + b0 * b.y + a1 * out[1] + b1 * in[1] });
			}
		}
		const auto sides = std::make_shared<std::vector<Side>>();
		for (size_t i = 0; i < path.size(); i++)
		{
			const auto [x, y] = path[i];
			const auto [to_x, to_y] = path[(i + 1) % path.size()];
			if (const float ux = to_x - x, uy = to_y - y; ux || uy)
				sides->push_back({ x, y, ux, uy, ux * ux + uy * uy, to_y });
		}
		return Shape{ [sides](float px, float py) {
			float least = 1e18f;
			bool inside = false;
			for (const Side& s : *sides)
			{
				const float dx = px - s.x, dy = py - s.y, t = std::min(1.0f, std::max(0.0f, (dx * s.ux + dy * s.uy) / s.square));
				const float ox = dx - s.ux * t, oy = dy - s.uy * t;
				least = std::min(least, ox * ox + oy * oy);
				if ((s.y > py) != (s.to_y > py) && px < s.x + s.ux * dy / s.uy)
					inside = !inside;
			}
			return inside ? -std::sqrt(least) : std::sqrt(least);
		} };
	}
	auto mirrored(std::vector<Corner> right)
	{
		for (size_t i = right.size(); i--;)
			if (right[i].x > 0.01f)
				right.push_back({ -right[i].x, right[i].y, right[i].sharp });
		return outline(right);
	}
	auto one_side(std::vector<Corner> right, float side)
	{
		for (Corner& c : right)
			c.x *= side;
		return outline(right);
	}
	template <typename A> auto grown(A a, float by)
	{
		return Shape{ [=](float x, float y) { return a(x, y) - by; } };
	}

	class Picture
	{
	  public:
		Picture(uint8_t* out, uint32_t w, uint32_t h, int first, int last, float x, float y, float width, float height)
			: m_out(out), m_w(int(w)), m_h(int(h)), m_first(first), m_last(last), m_x(x - width / 2), m_y(y + height / 2), m_dx(width / w), m_dy(height / h) {}

		template <typename A> void paint(const Spot& area, const A& shape, float tone) { paint(area, shape, 0, [=](float, float, float) { return tone; }); }
		template <typename A, typename T> void paint(const Spot& area, const A& shape, float depth, const T& tone)
		{
			constexpr int kTile = 8;
			const float pixel = std::sqrt(m_dx * m_dy), reach = std::hypot(m_dx, m_dy) * kTile / 2 + pixel;
			const int x0 = std::max(0, int((area.x - area.half_w - m_x) / m_dx) - 2), x1 = std::min(m_w, int((area.x + area.half_w - m_x) / m_dx) + 3);
			const int y0 = std::max(m_first, int((m_y - area.y - area.half_h) / m_dy) - 2), y1 = std::min(m_last, int((m_y - area.y + area.half_h) / m_dy) + 3);
			for (int top = y0; top < y1; top += kTile)
				for (int left = x0; left < x1; left += kTile)
				{
					const float middle = shape(m_x + (left + kTile / 2) * m_dx, m_y - (top + kTile / 2) * m_dy);
					if (middle > reach)
						continue;
					const bool solid = middle < -reach - depth;
					for (int row = top; row < std::min(top + kTile, y1); row++)
						for (int column = left; column < std::min(left + kTile, x1); column++)
						{
							const float x = m_x + (column + 0.5f) * m_dx, y = m_y - (row + 0.5f) * m_dy, off = solid ? middle : shape(x, y);
							put(column, row, 0.5f - off / pixel, [&] { return tone(x, y, off); });
						}
				}
		}
		void round(float x, float y, float r, float tone) { paint({ x, y, r, r }, disc(x, y, r), tone); }
		void plate(float x, float y, float half_w, float half_h, float corner, float tone) { paint({ x, y, half_w, half_h }, slab(x, y, half_w, half_h, corner), tone); }
		void write(const std::string& text, float x, float y, float cap, float tone)
		{
			const auto ink = glyphs::lettering(text, cap / m_dy);
			const float squeeze = m_dx / m_dy;
			const int w = int(ink.w / squeeze), left = int((x - m_x) / m_dx - w / 2.0f + 0.5f), top = int((m_y - y) / m_dy - ink.h / 2.0f + 0.5f);
			for (int row = 0; row < ink.h; row++)
				for (int column = 0; column < w; column++)
					if (left + column >= 0 && left + column < m_w && top + row >= m_first && top + row < m_last)
						put(left + column, top + row, ink.v[size_t(row) * ink.w + std::min(ink.w - 1, int((column + 0.5f) * squeeze))] / 255.0f, [&] { return tone; });
		}

	  private:
		template <typename T> void put(int column, int row, float ink, const T& tone)
		{
			if (ink <= 0)
				return;
			ink = std::min(ink, 1.0f);
			uint8_t* at = m_out + (size_t(row) * m_w + column) * 2;
			const float kept = at[1] / 255.0f * (1 - ink), solid = ink + kept;
			at[0] = uint8_t(std::clamp((tone() * ink + at[0] * kept) / solid + 0.5f, 0.0f, 255.0f));
			at[1] = uint8_t(solid * 255 + 0.5f);
		}

		uint8_t* m_out;
		int m_w, m_h, m_first, m_last;
		float m_x, m_y, m_dx, m_dy;
	};

	constexpr Spot kAll{ 0, 0, 190, 95 };
	constexpr float kLine = 0.85f;

	template <typename A> void shell(Picture& p, const Spot& area, const A& shape, float tone = Body, float edge = Edge)
	{
		p.paint({ area.x, area.y, area.half_w + 2, area.half_h + 2 }, shape, edge);
		p.paint(area, grown(shape, -2.2f), tone);
	}
	template <typename A> void seam(Picture& p, const Spot& area, const A& shape, float tone = Seam, float half = 0.45f) { p.paint({ area.x, area.y, area.half_w + 2, area.half_h + 2 }, rim(shape, half), tone); }

	template <typename A> void button(Picture& p, const Spot& area, const A& shape, float face = Face, float line = kLine)
	{
		p.paint({ area.x, area.y, area.half_w + 2, area.half_h + 2 }, grown(shape, line), float(Black));
		p.paint(area, grown(shape, -line), face);
	}

	void thumbstick(Picture& p, const Spot& s, bool arcs = true)
	{
		const float r = s.half_w, arc = r + 4;
		if (arcs)
			p.paint({ s.x, s.y, arc + 1, arc + 1 }, rim(disc(s.x, s.y, arc), 0.5f) & (disc(s.x + arc * 0.95f, s.y + arc * 0.25f, arc * 0.6f) | disc(s.x - arc * 0.2f, s.y - arc * 0.95f, arc * 0.62f)), float(Band));
		button(p, s, disc(s.x, s.y, r - kLine), Edge);
		p.round(s.x, s.y, r * 0.64f, Face);
	}

	void arrow(Picture& p, float x, float y, float dx, float dy, float length, float wide, float tone)
	{
		p.paint({ x, y, length + wide, length + wide }, outline({ { x + dx * length, y + dy * length, true }, { x - dx * length - dy * wide, y - dy * length + dx * wide, true }, { x - dx * length + dy * wide, y - dy * length - dx * wide, true } }), tone);
	}
	constexpr float kWays[][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };

	void cross(Picture& p, const Spot& s, bool arrows)
	{
		const float reach = s.half_w * 1.5f, half = s.half_w * 0.5f;
		button(p, { s.x, s.y, reach, reach }, slab(s.x, s.y, reach, half, 1.6f) | slab(s.x, s.y, half, reach, 1.6f));
		for (const auto& [dx, dy] : kWays)
			if (arrows)
				arrow(p, s.x + dx * reach * 0.72f, s.y + dy * reach * 0.72f, dx, dy, half * 0.24f, half * 0.34f, Ink);
			else
				p.paint({ s.x, s.y, reach, reach }, stroke(s.x + dx * reach * 0.5f, s.y + dy * reach * 0.5f, s.x + dx * reach * 0.8f, s.y + dy * reach * 0.8f, 0.4f), float(Seam));
	}

	void split_cross(Picture& p, const Spot& s, bool marked)
	{
		const float reach = s.half_w * 1.5f, half = s.half_w * 0.5f, neck = reach * 0.42f, tip = reach * 0.14f;
		for (const auto& way : kWays)
		{
			const float dx = way[0], dy = way[1], c = half * 0.35f;
			const auto at = [&](float out, float across) { return Corner{ s.x + dx * out - dy * across, s.y + dy * out + dx * across, true }; };
			button(p, { s.x + dx * reach / 2, s.y + dy * reach / 2, reach * 0.7f, reach * 0.7f }, outline({ at(tip, 0), at(neck, half), at(reach - c, half), at(reach, half - c), at(reach, c - half), at(reach - c, -half), at(neck, -half) }));
			if (marked)
				arrow(p, s.x + dx * reach * 0.74f, s.y + dy * reach * 0.74f, dx, dy, half * 0.24f, half * 0.34f, Ink);
		}
	}

	void letters(Picture& p, const Plan& plan, const char* const (&names)[4])
	{
		for (int key = East; key <= West; key++)
		{
			const Spot s = plan.at(key);
			button(p, s, disc(s.x, s.y, s.half_w - kLine));
			p.write(names[key], s.x, s.y, s.half_w * 0.88f, Ink);
		}
	}

	void symbols(Picture& p, const Plan& plan)
	{
		for (int key = East; key <= West; key++)
		{
			const Spot s = plan.at(key);
			button(p, s, disc(s.x, s.y, s.half_w - kLine));
			const float r = s.half_w * 0.46f, line = 0.6f;
			if (key == East)
				p.paint(s, rim(disc(s.x, s.y, r), line), float(Ink));
			else if (key == South)
				p.paint(s, stroke(s.x - r * 0.8f, s.y - r * 0.8f, s.x + r * 0.8f, s.y + r * 0.8f, line) | stroke(s.x - r * 0.8f, s.y + r * 0.8f, s.x + r * 0.8f, s.y - r * 0.8f, line), float(Ink));
			else if (key == West)
				p.paint(s, rim(slab(s.x, s.y, r * 0.85f, r * 0.85f, 0.4f), line), float(Ink));
			else
			{
				const float low = s.y - r * 0.6f, high = s.y + r;
				p.paint(s, stroke(s.x - r, low, s.x + r, low, line) | stroke(s.x + r, low, s.x, high, line) | stroke(s.x, high, s.x - r, low, line), float(Ink));
			}
		}
	}

	void bars(Picture& p, float x, float y, float half)
	{
		for (int i = -1; i <= 1; i++)
			p.plate(x, y + i * half * 0.75f, half, 0.45f, 0.4f, Ink);
	}

	void deck_front(Picture& p, const Plan& plan)
	{
		const auto body = mirrored({ { 0, 66 }, { 142, 66 }, { 162, 63 }, { 173, 52 }, { 176, 30 }, { 178, -10 }, { 177, -44 }, { 170, -60 }, { 152, -66 }, { 120, -64 }, { 0, -63 } });
		shell(p, kAll, body);
		seam(p, { 0, 3, 103, 59 }, slab(0, 3, 101.5f, 57.5f, 3));
		p.plate(0, 3, 98.6f, 54.6f, 1.2f, Black);
		p.paint({ 0, 3, 97, 53 }, slab(0, 3, 97, 53, 0.4f) & Shape{ [](float x, float y) { return (x * 0.5f - y + 22) * 0.89f; } }, float(Screen));
		cross(p, plan.cross, false);
		letters(p, plan, { "B", "A", "Y", "X" });
		for (const float side : { -1.0f, 1.0f })
		{
			p.paint(kAll, grown(body, -2.2f) & rim(one_side({ { 190, 22 }, { 168, 20 }, { 162, 6 }, { 157, -28 }, { 136, -80 }, { 190, -80 } }, side), 0.45f), float(Seam));
			thumbstick(p, plan.stick[side > 0], false);
			seam(p, { side * 131, 2, 20, 18 }, slab(side * 131, 2, 19, 17, 2.6f), Band, 0.5f);
			button(p, { side * 127, -26, 8.4f, 3.2f }, slab(side * 127, -26, 8, 2.8f, 2.7f), Face, 0.6f);
			for (int row = 0; row < 3; row++)
				for (int i = 0; i < 4 - row / 2; i++)
					p.plate(side * (137 - i * 6.4f - row * 1.6f), -38 - row * 4.2f, 2.4f, 0.7f, 0.6f, Dark);
		}
		p.round(-127, -26, 1.3f, Ink);
		for (int i = -1; i <= 1; i++)
			p.round(127 + i * 3.4f, -26, 0.8f, Ink);
		for (const Spot& s : { plan.plus, plan.minus })
			button(p, s, slab(s.x, s.y, s.half_w - 0.5f, s.half_h - 0.5f, 1.6f), Face, 0.6f);
		bars(p, plan.plus.x, plan.plus.y, 1.2f);
		p.paint(plan.minus, rim(slab(plan.minus.x, plan.minus.y, 1.7f, 0.9f, 0.2f), 0.3f), float(Ink));
	}

	void xbox_front(Picture& p, const Plan& plan)
	{
		for (const float side : { -1.0f, 1.0f })
			shell(p, kAll, one_side({ { 46, 84 }, { 54, 93 }, { 72, 92 }, { 92, 84 }, { 108, 66 }, { 90, 60 }, { 60, 70 } }, side), Edge, Band);
		const auto body = mirrored({ { 0, 89 }, { 46, 88.5f }, { 70, 84 }, { 92, 73 }, { 108, 54 }, { 119, 26 }, { 128, -8 }, { 136, -42 }, { 138.5f, -66 }, { 133, -84 }, { 117, -92 }, { 100, -85 }, { 84, -66 }, { 68, -50 }, { 48, -43 }, { 0, -42 } });
		shell(p, kAll, body);
		seam(p, { 0, 71, 11, 11 }, disc(0, 71, 10.4f), Band, 0.6f);
		p.paint({ 0, 71, 10, 10 }, disc(0, 71, 8.6f) & (stroke(-6.4f, 62.4f, 0, 72.4f, 1) | stroke(0, 72.4f, 6.4f, 62.4f, 1) | stroke(-3.6f, 78.8f, 0, 72.4f, 0.8f) | stroke(0, 72.4f, 3.6f, 78.8f, 0.8f)), float(Band));
		for (const Spot& s : plan.stick)
			thumbstick(p, s);
		button(p, { plan.cross.x, plan.cross.y, 22, 22 }, disc(plan.cross.x, plan.cross.y, 21.4f), Edge);
		cross(p, { plan.cross.x, plan.cross.y, 12.6f, 12.6f }, false);
		letters(p, plan, { "B", "A", "Y", "X" });
		for (const Spot& s : { plan.plus, plan.minus })
			button(p, s, disc(s.x, s.y, s.half_w - 0.7f), Face, 0.7f);
		bars(p, plan.plus.x, plan.plus.y, 2.2f);
		for (const float shift : { -0.8f, 1.0f })
			p.paint(plan.minus, rim(slab(plan.minus.x + shift, plan.minus.y - shift, 1.7f, 1.3f, 0.2f), 0.35f), float(Ink));
		button(p, { 0, 26, 7, 3.8f }, slab(0, 26, 6.6f, 3.4f, 3.3f), Face, 0.6f);
		p.paint({ 0, 26, 5, 4 }, stroke(-2.2f, 24.6f, 2.2f, 24.6f, 0.35f) | stroke(0, 25.4f, 0, 28, 0.35f) | stroke(-1.2f, 26.9f, 0, 28.1f, 0.35f) | stroke(1.2f, 26.9f, 0, 28.1f, 0.35f), float(Ink));
	}

	void dualsense_front(Picture& p, const Plan& plan)
	{
		for (const float side : { -1.0f, 1.0f })
			shell(p, kAll, one_side({ { 68, 84 }, { 72, 93 }, { 88, 92 }, { 103, 82 }, { 104, 70 }, { 86, 72 } }, side), Edge, Band);
		const auto body = mirrored({ { 0, 90 }, { 53, 89 }, { 74, 89 }, { 92, 83.5f }, { 105, 70 }, { 115.5f, 40 }, { 124, 6 }, { 130, -32 }, { 130.5f, -58 }, { 125, -76 }, { 115, -84 }, { 97, -92, true }, { 88, -80 }, { 79, -55 }, { 70, -30 }, { 61, -20 }, { 48, -18 }, { 0, -18.5f } });
		shell(p, kAll, body, Edge, Band);
		for (const float side : { -1.0f, 1.0f })
		{
			const auto wing = one_side({ { 53, 100, true }, { 50, 78 }, { 47.5f, 60 }, { 50, 48 }, { 62, 33 }, { 78, 8 }, { 90, -22 }, { 98, -52 }, { 106, -90, true }, { 160, -100, true }, { 160, 100, true } }, side);
			p.paint(kAll, body & wing, float(Band));
			p.paint(kAll, grown(body, -1.1f) & grown(wing, -0.7f), float(Edge));
			p.paint(kAll, grown(body, -2.4f) & grown(wing, -0.7f), float(Body));
		}
		const auto pad = mirrored({ { 0, 86.6f }, { 49.5f, 85.6f, true }, { 46, 70 }, { 42, 53 }, { 39, 46.5f }, { 33, 43.6f }, { 0, 42.6f } });
		p.paint(kAll, grown(pad, 1.2f), float(Band));
		p.paint(kAll, pad, float(Body));
		split_cross(p, plan.cross, true);
		symbols(p, plan);
		for (const Spot& s : plan.stick)
			thumbstick(p, s);
		for (const float side : { -1.0f, 1.0f })
		{
			const Spot s = side > 0 ? plan.plus : plan.minus;
			button(p, s, stroke(s.x + side * 0.9f, s.y - 3, s.x - side * 0.9f, s.y + 3, s.half_w - 1), Face, 0.7f);
		}
		for (int i = 0; i < 9; i++)
			p.round(-8.8f + i % 5 * 4.4f + i / 5 * 2.2f, 37.4f - i / 5 * 3.8f, 0.95f, Dark);
		button(p, { 0, 21, 6, 6 }, disc(0, 21, 5.4f), Face, 0.7f);
		p.round(0, 21, 1.5f, Band);
		p.plate(0, 5, 6.5f, 1.6f, 1.5f, Dark);
		p.plate(0, -8, 2, 0.7f, 0.6f, Dark);
	}

	void dualshock_front(Picture& p, const Plan& plan)
	{
		for (const float side : { -1.0f, 1.0f })
			shell(p, kAll, one_side({ { 70, 80 }, { 72, 88 }, { 88, 92.5f }, { 107, 88.5f }, { 113, 82 }, { 104, 74 } }, side), Edge, Band);
		shell(p, kAll, mirrored({ { 0, 84.5f }, { 66, 84 }, { 78, 87 }, { 97, 87.5f }, { 112, 82 }, { 121, 70 }, { 129, 50 }, { 139, 7 }, { 147, -44 }, { 148, -64 }, { 142, -80 }, { 129, -90.5f }, { 113, -92 }, { 98, -86 }, { 88, -73 }, { 80, -52 }, { 72, -31 }, { 66, -25.5f }, { 50, -24.6f }, { 0, -24.6f } })
							| disc(-47.5f, -3.4f, 28.6f) | disc(47.5f, -3.4f, 28.6f));
		for (const float side : { -1.0f, 1.0f })
		{
			const Spot disc_at{ side * 93, 41, 35, 35 }, well{ side * 47.5f, -3.4f, 27, 27 };
			seam(p, disc_at, disc(disc_at.x, disc_at.y, 33.4f));
			p.paint(well, disc(well.x, well.y, 26.4f), float(Seam));
			p.paint(well, disc(well.x, well.y, 25.5f), float(Body));
			for (const auto& [dx, dy] : kWays)
				if (side < 0)
					arrow(p, plan.cross.x + dx * 28.6f, plan.cross.y + dy * 28.6f, dx, dy, 1.1f, 1.7f, Seam);
		}
		seam(p, { 0, 56, 50, 28 }, slab(0, 56, 49.4f, 26, 5), Band, 0.6f);
		for (int row = 0; row < 5; row++)
			for (int i = -11; i <= 11; i++)
				p.round(i * 4, 77 - row * 4, 0.62f - row * 0.06f, Seam);
		split_cross(p, plan.cross, false);
		symbols(p, plan);
		for (const Spot& s : plan.stick)
			thumbstick(p, s, false);
		for (const Spot& s : { plan.plus, plan.minus })
			button(p, s, slab(s.x, s.y, s.half_w - 0.7f, s.half_h - 0.7f, 3.6f), Face, 0.7f);
		for (int row = 0; row < 3; row++)
			for (int i = 0; i < 6 - row; i++)
				p.round(-10.5f + i * 4.2f + row * 2.1f, 21 - row * 3.7f, 1.05f, Dark);
		button(p, { 0, -3, 7, 7 }, disc(0, -3, 6.4f), Face, 0.7f);
		p.round(0, -3, 1.8f, Band);
	}

	void switch_front(Picture& p, const Plan& plan)
	{
		for (const float side : { -1.0f, 1.0f })
			shell(p, kAll, one_side({ { 38, 86 }, { 46, 92 }, { 68, 92 }, { 90, 83 }, { 100, 70 }, { 80, 66 }, { 50, 76 } }, side), Edge, Band);
		const auto body = mirrored({ { 0, 88 }, { 44, 87.5f }, { 68, 84.5f }, { 92, 75 }, { 107, 61 }, { 116, 40 }, { 123, 8 }, { 130, -34 }, { 132.5f, -62 }, { 127, -83 }, { 113, -92 }, { 99, -87 }, { 90, -69 }, { 81, -48 }, { 70, -35 }, { 54, -30.5f }, { 0, -30 } });
		shell(p, kAll, body);
		for (const float side : { -1.0f, 1.0f })
		{
			const auto grip = body & one_side({ { 118, 40, true }, { 96, 8 }, { 68, -36, true }, { 68, -120, true }, { 170, -120, true }, { 170, 40, true } }, side);
			p.paint(kAll, grip, float(Band));
			p.paint(kAll, grown(grip, -1.2f), float(Grip));
		}
		for (const Spot& s : plan.stick)
			thumbstick(p, s);
		cross(p, plan.cross, true);
		letters(p, plan, { "A", "B", "X", "Y" });
		for (const Spot& s : { plan.plus, plan.minus })
		{
			button(p, s, disc(s.x, s.y, s.half_w - 0.7f), Face, 0.7f);
			p.paint(s, stroke(s.x - 2, s.y, s.x + 2, s.y, 0.5f), float(Ink));
		}
		p.paint(plan.plus, stroke(plan.plus.x, plan.plus.y - 2, plan.plus.x, plan.plus.y + 2, 0.5f), float(Ink));
		button(p, { -21, 46, 5, 5 }, slab(-21, 46, 4.6f, 4.6f, 0.8f), Face, 0.7f);
		p.round(-21, 46, 2.3f, Band);
		button(p, { 21, 46, 5.6f, 5.6f }, disc(21, 46, 5.2f), Face, 0.7f);
		seam(p, { 21, 46, 4, 4 }, disc(21, 46, 2.6f), Band);
	}

	void back(Picture& p, const Plan& plan, int device)
	{
		constexpr const char* names[][4] = { { "L2", "R2", "L1", "R1" }, { "LT", "RT", "LB", "RB" }, { "L2", "R2", "L1", "R1" }, { "L2", "R2", "L1", "R1" }, { "ZL", "ZR", "L", "R" } };
		const bool deck = device == Deck, sony = device == DualSense || device == DualShock;
		const float wide = deck ? 178.0f : device == DualShock ? 134.0f : device == DualSense ? 124.0f : device == Xbox ? 126.0f : 122.0f, floor = deck ? -27.0f : -30.0f;
		const Spot all{ 0, 0, 190, 46 };
		for (const Spot& s : plan.stick)
		{
			p.plate(s.x, floor - 3, 6, 5, 1, Dark);
			p.plate(s.x, floor - 9, deck ? 11 : 13.5f, 4, 3, Dark);
			p.plate(s.x, floor - 10.6f, deck ? 9.6f : 12, 1.6f, 1.4f, Band);
		}
		for (int key = East; key <= West && !deck; key++)
			p.plate(plan.at(key).x, floor + plan.at(key).x * plan.at(key).x * 0.00035f, 7, 3.4f, 1.8f, Band);
		if (!deck)
			for (const float side : { -1.0f, 1.0f })
				shell(p, all, one_side({ { wide - 34, 12 }, { wide - 16, 26 }, { wide, 22 }, { wide + 8, 6 }, { wide + 6, -14 }, { wide - 10, -26 }, { wide - 34, -22 } }, side), device == SwitchPro ? float(Grip) : float(Body));
		const auto body = deck ? mirrored({ { 0, 9 }, { 160, 9 }, { 174, 4 }, { 178, -8 }, { 172, -22 }, { 150, -27 }, { 0, -27 } })
							   : sony ? mirrored({ { 0, 15 }, { 64, 14 }, { 84, 12 }, { wide - 8, 6 }, { wide - 2, -8 }, { wide - 12, -22 }, { wide - 40, -29 }, { 0, -30 } })
									  : mirrored({ { 0, 14 }, { 46, 13 }, { wide - 24, 10 }, { wide - 4, 0 }, { wide - 4, -14 }, { wide - 24, -26 }, { 40, -31 }, { 0, -31 } });
		shell(p, all, body);
		const auto under = Shape{ [=](float x, float y) { return y - (floor + 13) + x * x * 0.00012f; } };
		p.paint(all, grown(body, -0.4f) & under, float(Seam));
		p.paint(all, grown(body, -0.4f) & grown(under, -0.9f), float(Edge));
		for (int i = 0; i < 4; i++)
		{
			const Spot s = plan.at(i < 2 ? LeftTrigger + i : LeftBumper + i - 2);
			const float side = i % 2 ? 1.0f : -1.0f, x = side * s.x, w = s.half_w, h = s.half_h;
			button(p, all, i < 2 ? one_side({ { x - w, s.y - h, true }, { x - w * 0.94f, s.y + h * 0.2f }, { x - w * 0.66f, s.y + h * 0.86f }, { x, s.y + h }, { x + w * 0.66f, s.y + h * 0.8f }, { x + w * 0.94f, s.y + h * 0.1f }, { x + w, s.y - h, true } }, side)
								 : one_side({ { x - w, s.y - h * 0.7f }, { x - w, s.y + h * 0.6f }, { x - w * 0.8f, s.y + h }, { x + w * 0.7f, s.y + h * 0.96f }, { x + w, s.y + h * 0.3f }, { x + w * 0.96f, s.y - h * 0.7f }, { x + w * 0.7f, s.y - h }, { x - w * 0.8f, s.y - h } }, side));
			p.write(names[device][i], side * (x - w * 0.45f), s.y - (i < 2 ? h * 0.42f : 0), 5, Ink);
		}
		if (deck)
		{
			for (int i = -5; i <= 5; i++)
				p.plate(i * 9.0f, -4, 2.4f, 3.6f, 1.4f, Dark);
			for (const float x : { -78.0f, 78.0f })
				p.plate(x, -4, 7, 2, 1.8f, Dark);
			return;
		}
		if (device == DualShock)
			seam(p, { 0, 6, 25, 5 }, slab(0, 6, 24, 4, 1.8f), Band, 0.6f);
		p.plate(0, device == DualShock ? -7.0f : 0.0f, 8, 2.8f, 2.4f, Dark);
	}
}

bool glyphs::draw_device(int device, int part, uint32_t w, uint32_t h, uint8_t* out)
{
	if (device < 0 || device >= DeviceCount || part < 0 || part >= kPictures || !w || !h)
		return false;
	memset(out, 0, size_t(w) * h * 2);
	const Plan& plan = kPlans[device];
	const View whole{ part == 1, 0, 0, 0 }, view = part < kFirstView ? whole : plan.view[part - kFirstView];
	const float width = view.side ? view.side : view.top ? kTopWidth : kFrontWidth, height = view.side ? view.side : view.top ? kTopHeight : kFrontHeight;
	constexpr int kHands = 6;
	const auto work = [&](int hand) {
		Picture picture(out, w, h, int(h) * hand / kHands, int(h) * (hand + 1) / kHands, view.x, view.y, width, height);
		constexpr void (*fronts[])(Picture&, const Plan&) = { deck_front, xbox_front, dualsense_front, dualshock_front, switch_front };
		view.top ? back(picture, plan, device) : fronts[device](picture, plan);
	};
	std::vector<std::thread> helpers;
	for (int i = 1; i < kHands; i++)
		helpers.emplace_back(work, i);
	work(0);
	for (std::thread& one : helpers)
		one.join();
	return true;
}
