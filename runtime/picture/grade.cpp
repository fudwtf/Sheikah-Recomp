#include "core/runtime.h"
#include "menu/ui.h"
#include "grade.h"

#include "Common/unix/fast_float.h"

#include <SDL3/SDL_surface.h>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string_view>

fs::path sheikah_asset_dir(const char* name);

namespace
{
	constexpr std::string_view kShipped = "shipped:", kFirst = "Extreme";
	constexpr int kMostSteps = 64;

	using Words = std::vector<std::string_view>;

	Words words_of(std::string_view line)
	{
		constexpr std::string_view gaps = " \t\r";
		Words out;
		for (size_t at = line.find_first_not_of(gaps); at != line.npos; at = line.find_first_not_of(gaps, at))
		{
			const size_t end = std::min(line.find_first_of(gaps, at), line.size());
			out.push_back(line.substr(at, end - at));
			at = end;
		}
		return out;
	}

	template <typename T, size_t N> bool numbers(const Words& words, size_t from, T (&out)[N])
	{
		if (words.size() < from + N)
			return false;
		for (size_t i = 0; i < N; i++)
		{
			const std::string_view w = words[from + i];
			const char *begin = w.data() + (w[0] == '+'), *end = w.data() + w.size();
			std::errc wrong;
			if constexpr (std::is_floating_point_v<T>)
				wrong = fast_float::from_chars(begin, end, out[i]).ec;
			else
				wrong = std::from_chars(begin, end, out[i]).ec;
			if (wrong != std::errc())
				return false;
		}
		return true;
	}

	std::optional<SheikahLut> from_cube(const fs::path& file)
	{
		std::ifstream in(file, std::ios::binary);
		const std::string text(std::istreambuf_iterator<char>(in), {});
		std::string_view rest = text;
		if (rest.starts_with("\xef\xbb\xbf"))
			rest.remove_prefix(3);
		SheikahLut lut{};
		while (!rest.empty())
		{
			const size_t end = std::min(rest.find('\n'), rest.size());
			const Words words = words_of(rest.substr(0, end));
			rest.remove_prefix(std::min(end + 1, rest.size()));
			if (words.empty() || words[0][0] == '#')
				continue;
			if (const std::string_view key = words[0]; std::isalpha((unsigned char)key[0]))
			{
				int steps[1];
				if (key == "LUT_1D_SIZE" || (key == "DOMAIN_MIN" && !numbers(words, 1, lut.lo)) || (key == "DOMAIN_MAX" && !numbers(words, 1, lut.hi)))
					return std::nullopt;
				if (key == "LUT_3D_SIZE")
				{
					if (!numbers(words, 1, steps))
						return std::nullopt;
					lut.n = steps[0];
				}
				continue;
			}
			float colour[3];
			if (!numbers(words, 0, colour))
				return std::nullopt;
			lut.rgb.insert(lut.rgb.end(), std::begin(colour), std::end(colour));
		}
		const bool range = std::equal(std::begin(lut.lo), std::end(lut.lo), std::begin(lut.hi), std::less<>());
		if (!range || lut.n < 2 || lut.n > kMostSteps || lut.rgb.size() != size_t(lut.n) * lut.n * lut.n * 3)
			return std::nullopt;
		return lut;
	}

	std::optional<SheikahLut> from_picture(const fs::path& file)
	{
		using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;
		const Surface loaded(SDL_LoadPNG(u8s(file).c_str()), SDL_DestroySurface);
		const Surface picture(loaded ? SDL_ConvertSurface(loaded.get(), SDL_PIXELFORMAT_RGBA32) : nullptr, SDL_DestroySurface);
		if (!picture || picture->h < 2 || picture->h > kMostSteps || picture->w != picture->h * picture->h)
			return std::nullopt;
		SheikahLut lut{};
		const int n = lut.n = picture->h;
		lut.rgb.resize(size_t(n) * n * n * 3);
		for (int y = 0; y < n; y++)
		{
			const uint8_t* row = static_cast<const uint8_t*>(picture->pixels) + size_t(y) * picture->pitch;
			for (int x = 0; x < n * n; x++)
				for (int c = 0; c < 3; c++)
					lut.rgb[(size_t(x / n) * n * n + size_t(y) * n + x % n) * 3 + c] = row[x * 4 + c] / 255.0f;
		}
		return lut;
	}

	bool is_table(const fs::path& file, const char* kind)
	{
		return SDL_strcasecmp(u8s(file.extension()).c_str(), kind) == 0;
	}

	fs::path folder_of(bool shipped) { return shipped ? sheikah_asset_dir("colour-luts") : g_cfg.user_root / "luts"; }

	void list(bool shipped, std::vector<std::pair<std::string, std::string>>& out)
	{
		const size_t before = out.size();
		std::error_code failed;
		for (fs::directory_iterator it(folder_of(shipped), failed), end; !failed && it != end; it.increment(failed))
		{
			const fs::path& file = it->path();
			if (!is_table(file, ".cube") && !is_table(file, ".png"))
				continue;
			std::string shown = u8s(file.stem());
			std::replace(shown.begin(), shown.end(), '_', ' ');
			out.emplace_back((shipped ? std::string(kShipped) : std::string()) + u8s(file.filename()), std::move(shown));
		}
		std::sort(out.begin() + before, out.end(), [&](const auto& a, const auto& b) {
			const bool first_a = shipped && a.second == kFirst, first_b = shipped && b.second == kFirst;
			return first_a != first_b ? first_a : a.second < b.second;
		});
	}
}

std::vector<std::pair<std::string, std::string>> sheikah_luts()
{
	std::error_code ignored;
	fs::create_directories(folder_of(false), ignored);
	std::vector<std::pair<std::string, std::string>> all;
	for (const bool shipped : { true, false })
		list(shipped, all);
	return all;
}

bool sheikah_lut_load(const std::string& id, SheikahLut& l)
{
	l = {};
	const bool shipped = id.starts_with(kShipped);
	const std::string name = shipped ? id.substr(kShipped.size()) : id;
	if (name.empty() || name.find_first_of("/\\") != name.npos)
		return false;
	const fs::path file = folder_of(shipped) / u8p(name);
	std::optional<SheikahLut> lut = is_table(file, ".png") ? from_picture(file) : from_cube(file);
	logf("colour: table %s %s", id.c_str(), lut ? "loaded" : "could not be read");
	if (lut)
		l = std::move(*lut);
	return lut.has_value();
}
