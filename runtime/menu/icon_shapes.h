#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace icon
{
	template <typename F> struct Shape : F
	{
		using F::operator();
	};
	template <typename F> Shape(F) -> Shape<F>;

	inline auto disc(float x, float y, float r)
	{
		return Shape{ [=](float px, float py) { return std::hypot(px - x, py - y) - r; } };
	}
	inline auto slab(float x, float y, float half_w, float half_h, float corner)
	{
		return Shape{ [=](float px, float py) {
			const float over_x = std::abs(px - x) - (half_w - corner), over_y = std::abs(py - y) - (half_h - corner);
			return (over_x > 0 && over_y > 0 ? std::hypot(over_x, over_y) : std::max(over_x, over_y)) - corner;
		} };
	}
	inline auto stroke(float x, float y, float to_x, float to_y, float half)
	{
		const float ux = to_x - x, uy = to_y - y, square = ux * ux + uy * uy;
		return Shape{ [=](float px, float py) {
			const float along = square > 0 ? std::min(1.0f, std::max(0.0f, ((px - x) * ux + (py - y) * uy) / square)) : 0.0f;
			return std::hypot(x + ux * along - px, y + uy * along - py) - half;
		} };
	}
	template <size_t N> auto facets(const std::array<std::array<float, 2>, N>& corner)
	{
		std::array<std::array<float, 3>, N> side{};
		for (size_t i = 0; i < N; i++)
		{
			const auto [ax, ay] = corner[i];
			const auto [bx, by] = corner[(i + 1) % N];
			const float length = std::hypot(bx - ax, by - ay), nx = (by - ay) / length, ny = (ax - bx) / length;
			side[i] = { nx, ny, nx * ax + ny * ay };
		}
		return Shape{ [=](float px, float py) {
			float most = -1e9f;
			for (const auto& [nx, ny, reach] : side)
				most = std::max(most, nx * px + ny * py - reach);
			return most;
		} };
	}
	template <typename A> auto rim(A a, float half)
	{
		return Shape{ [=](float x, float y) { return std::abs(a(x, y)) - half; } };
	}
	template <typename A, typename B> auto operator|(Shape<A> a, Shape<B> b)
	{
		return Shape{ [=](float x, float y) { return std::min(a(x, y), b(x, y)); } };
	}
	template <typename A, typename B> auto operator&(Shape<A> a, Shape<B> b)
	{
		return Shape{ [=](float x, float y) { return std::max(a(x, y), b(x, y)); } };
	}
	template <typename A> auto placed(Shape<A> a, float x, float y, float size = 1, int quarters = 0)
	{
		return Shape{ [=](float px, float py) {
			px = (px - x) / size, py = (py - y) / size;
			for (int i = 0; i < quarters; i++)
				px = std::exchange(py, -px);
			return a(px, py) * size;
		} };
	}
}
