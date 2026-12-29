#include "Cafe/HW/Latte/Core/LatteTexture.h"
#include "Cafe/HW/Latte/Core/LatteAsyncCommands.h"
#include "Cafe/HW/Latte/Core/LatteTiming.h"
#include "core/bridge.h"
#include "game/tweaks.h"
#include "menu/ui.h"
#include "dynamic.h"
#include "scene.h"
#include <SDL3/SDL_cpuinfo.h>
#include <SDL3/SDL_video.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>

int sheikah_gen_times();
extern int g_sheikahFullW, g_sheikahFullH, g_sheikahLodBias;

namespace
{
	struct SizeRule
	{
		std::vector<std::pair<int, int>> sizes;
		std::vector<uint32> formats;
		int tile, depth;
		bool shadow;
		float addW, addH;
		int format;
		bool hud = false;
	};
	const std::vector<SizeRule> kSizes = {
		{ {{1280, 720}, {640, 360}}, {0x001, 0x005, 0x007, 0x019, 0x01a, 0x41a, 0x806, 0x80e, 0x816, 0x820}, -1, 0, false, 0.0f, 0.0f, 0 },
		{ {{864, 480}, {854, 480}}, {0x019}, 0, 0, false, 0.0f, 0.0f, 0 },
		{ {{128, 720}, {110, 720}, {1504, 720}, {1500, 720}, {1280, 608}, {1280, 400}, {192, 192}}, {0x019}, 0, 0, false, 0.0f, 0.0f, 0, true },
		{ {{640, 368}}, {0x001, 0x005, 0x007, 0x019, 0x01a, 0x41a, 0x806, 0x80e, 0x816, 0x820}, 0, 0, false, 0.0f, 0.49f, 0 },
		{ {{384, 192}}, {0x001}, 0, 0, false, 0.99f, 0.99f, 0 },
		{ {{320, 192}}, {0x001, 0x005, 0x007, 0x019, 0x01a, 0x41a, 0x806, 0x80e, 0x816, 0x820}, 0, 0, false, 0.99f, 0.99f, 0 },
		{ {{320, 180}}, {0x001, 0x005, 0x007, 0x019, 0x01a, 0x41a, 0x806, 0x80e, 0x816, 0x820}, 0, 0, false, 0.0f, 0.0f, 0 },
		{ {{192, 96}}, {0x007, 0x806}, 0, 0, false, 0.99f, 0.99f, 0 },
		{ {{160, 96}}, {0x001, 0x005, 0x007, 0x806, 0x80e, 0x816}, 0, 0, false, 0.99f, 0.99f, 0 },
		{ {{160, 90}}, {0x001, 0x005, 0x007, 0x806, 0x80e, 0x816}, 0, 0, false, 0.0f, 0.0f, 0 },
		{ {{128, 48}}, {0x005, 0x007, 0x806, 0x816, 0x820}, 0, 0, false, 0.99f, 0.99f, 0 },
		{ {{96, 48}}, {0x80e, 0x816}, 0, 0, false, 0.99f, 0.99f, 0 },
		{ {{80, 45}}, {0x007, 0x806, 0x816}, 0, 0, false, 0.0f, 0.0f, 0 },
		{ {{64, 64}}, {0x80e}, 0, 0, false, 0.0f, 0.0f, 0 },
		{ {{1024, 512}, {512, 256}, {512, 512}}, {0x816}, 0, 1, false, 0.0f, 0.0f, 0 },
		{ {{256, 128}, {128, 64}, {64, 32}}, {0x816}, 4, 0, false, 0.0f, 0.0f, 0 },
		{ {{32, 16}, {24, 16}, {40, 22}, {20, 11}}, {0x816}, 4, 1, false, 0.0f, 0.0f, 0 },
		{ {{960, 540}}, {0x005, 0x007, 0x019, 0x01a, 0x41a, 0x806, 0x80e, 0x816}, -1, 0, false, 0.0f, 0.0f, 0 },
		{ {{960, 544}}, {0x005, 0x007, 0x019, 0x01a, 0x41a, 0x806, 0x80e, 0x816}, 0, 0, false, 0.0f, 0.0f, 0 },
		{ {{512, 272}}, {0x001, 0x005}, 0, 1, false, 0.0f, 0.0f, 0 },
		{ {{480, 272}, {480, 270}}, {0x001, 0x01a, 0x80e, 0x816, 0x820}, 0, 0, false, 0.0f, 0.0f, 0 },
		{ {{1920, 912}}, {0x001}, 0, 0, false, 0.0f, 0.0f, 0, true },
		{ {{512, 288}}, {0x01a, 0x80e}, 0, 0, false, 0.0f, 0.0f, 0 },
		{ {{1280, 720}, {640, 360}, {320, 180}, {128, 720}, {110, 720}}, {0x019}, 0, 0, false, 0.0f, 0.0f, 0x1f },
		{ {{640, 368}}, {0x019}, 0, 0, false, 0.0f, 0.49f, 0x1f },
		{ {{320, 192}}, {0x019}, 0, 0, false, 0.99f, 0.99f, 0x1f },
		{ {{1280, 288}, {1280, 278}}, {0x019}, 4, 1, false, 0.0f, 0.0f, 0, true },
		{ {{512, 256}, {256, 128}}, {0x001}, 4, 1, false, 0.0f, 0.0f, 0, true },
		{ {{293, 185}, {512, 96}, {500, 94}, {480, 32}, {464, 28}}, {0x01a}, 4, 1, false, 0.0f, 0.0f, 0, true },
		{ {{768, 720}, {720, 720}, {384, 368}, {384, 360}, {360, 360}}, {0x005}, 0, 0, true, 0.0f, 0.0f, 0 },
	};
	constexpr int kNoTileVideo = -1;
	constexpr uint32 kNeverSmoothed[] = { 0x001, 0x005, 0x007, 0x019, 0x01a, 0x01f, 0x122, 0x41a, 0x806, 0x80e, 0x816, 0x820 };

	enum class When { Always, Sharp, Bloom, Haze };
	struct GameShader
	{
		uint64 base, aux;
		bool vertex;
		When when;
		const char* text;
	};
	const GameShader kShaders[] = {
#include "game_shaders.inc"
	};

	struct Look
	{
		int w = 1280, h = 720, fullW = 1280, fullH = 720, hud = 0;
		double shadow = 1, half = 1;
		bool fxaa = false, blur = true;
		int anisotropy = 0;
		double bloom = 1, haze = 1;
		bool operator==(const Look&) const = default;
	};

	std::mutex s_mtx;
	Look s_look;
	bool s_known = false, s_whole = false;
	int s_shown = 0;
	std::vector<std::pair<SceneShaderId, std::string>> s_sources;
	std::atomic<bool> s_ready{false};

	WindowSize picture_size()
	{
		static std::atomic<uint64> last{ 0 };
		const auto [w, h] = platform_picture_size();
		if (w >= 64 && h >= 64)
			last = (uint64)w << 32 | (uint32)h;
		const uint64 known = last;
		return known ? WindowSize{ (int)(known >> 32), (int)(uint32)known } : WindowSize{ settings().window_w, settings().window_h };
	}

	double view_ratio()
	{
		const auto [w, h] = picture_size();
		const double r = settings().wide_view && w > 0 && h > 0 ? std::clamp((double)w / h, 1.0, 4.0) : 16.0 / 9.0;
		return std::abs(r * 9 / 16 - 1) < 0.01 ? 16.0 / 9.0 : r;
	}

	int display_hz()
	{
		int count = 0;
		SDL_Window** windows = SDL_GetWindows(&count);
		SDL_DisplayID d = windows && count > 0 ? SDL_GetDisplayForWindow(windows[0]) : 0;
		SDL_free(windows);
		if (!d)
			d = SDL_GetPrimaryDisplay();
		const SDL_DisplayMode* m = d ? SDL_GetCurrentDisplayMode(d) : nullptr;
		return m && m->refresh_rate >= 24.0f ? (int)std::lround(m->refresh_rate) : 60;
	}

	int frame_limit(const Settings& s)
	{
		constexpr int kNoLimit = 500;
		if (g_hold_30fps)
			return 30;
		if (g_bench_uncap)
			return kNoLimit;
		int want = s.fps_limit < 0 ? display_hz() : s.fps_limit;
		if (s.frame_gen)
			want = s.fg_base_fps ? s.fg_base_fps : want / sheikah_gen_times();
		return want ? std::clamp(want, 20, 1000) : kNoLimit;
	}

	WindowSize shown_size()
	{
		const auto [w, h] = picture_size();
		const double r = view_ratio();
		const int high = std::max(1, std::min(h, (int)std::lround(w / r))), wide = std::max(1, std::min(w, (int)std::lround(high * r)));
		return w - wide <= w / 100 && h - high <= h / 100 ? WindowSize{ w, h } : WindowSize{ wide, high };
	}

	int render_height(const Settings& s)
	{
		static const int heights[] = { 720, 1080, 1440, 2160 }, scales[] = { 50, 75, 100, 125, 150, 200 };
		const int h = std::max(1, shown_size().h);
		if (s.legacy_res >= 0)
		{
			Settings& w = settings();
			const int want = heights[std::clamp(w.legacy_res, 0, 3)] * 100 / h;
			w.render_scale = scales[0];
			for (int v : scales)
				if (std::abs(v - want) < std::abs(w.render_scale - want))
					w.render_scale = v;
			if (w.upscaler >= 2)
				w.render_scale = 100;
			w.legacy_res = -1;
			logf("settings: the old resolution is now a render scale of %d%%", w.render_scale);
		}
		return std::max(180, s.upscaler ? h : h * std::clamp(s.render_scale, 50, 200) / 100);
	}

	struct Size { int w, h, fullW, fullH, lodBias; };

	Size pick_size(const Settings& s)
	{
		const double part[] = { 1 / 1.3, 1 / 1.5, 1 / 1.7, 0.5, 1.0, 1 / 3.0, 1 / sheikah_dynamic_factor() };
		const WindowSize shown = shown_size();
		const int h = render_height(s), w = (int)std::lround((double)h * shown.w / shown.h);
		auto whole = [](int v) { return std::max(8, (v + 7) / 8 * 8); };
		auto even = [](double v) { return std::max(8, (int)std::lround(v / 8) * 8); };
		if (s.upscaler >= 2)
		{
			const double k = s_whole ? 1.0 : part[std::clamp(s.upscale_quality, 0, 6)];
			return { even(w * k), even(h * k), whole(w), h, (int)std::lround(std::log2(k) * 64) - s.tex_sharpness * 32 };
		}
		const double k = s.upscaler ? (s.upscale_quality == 4 ? part[1] : part[std::clamp(s.upscale_quality, 0, 6)]) * (s.upscale_quality == 6 ? std::min(s.render_scale, 100) / 100.0 : 1.0) : 1.0;
		const bool smaller = s.upscaler || s.render_scale < 100;
		return { s.upscaler ? even(w * k) : whole(w), s.upscaler ? even(h * k) : s.render_scale == 100 ? h : (h + 1) / 2 * 2, smaller ? whole(shown.w) : 0, smaller ? shown.h : 0, -s.tex_sharpness * 32 };
	}

	void use_size(const Size& z)
	{
		g_sheikahFullW = z.fullW;
		g_sheikahFullH = z.fullH;
		g_sheikahLodBias = z.lodBias;
	}

	Look make_look(const Settings& s, const Size& z)
	{
		static const double shadows[] = { 448, 720, 2048, 4096, 8192 };
		Look l;
		l.w = z.w;
		l.h = z.h;
		l.fullW = z.fullW ? z.fullW : z.w;
		l.fullH = z.fullH ? z.fullH : z.h;
		l.half = s.upscaler >= 2 && s.shadow_res > 1 && l.fullW > l.w * 1.6 ? 2 : 1;
		l.hud = view_ratio() > 16.0 / 9 ? (s.hud_edges ? 1 : 2) : 0;
		l.shadow = shadows[std::clamp(s.shadow_res, 0, 4)] / 720;
		l.fxaa = s.anti_aliasing == 1 && s.upscaler < 2;
		l.blur = s.depth_of_field;
		l.anisotropy = std::clamp(s.anisotropy, 0, 4);
		l.bloom = std::clamp(s.bloom, 0, 200) / 100.0;
		l.haze = std::clamp(s.haze, 0, 200) / 100.0;
		return l;
	}

	Tweaks make_tweaks(const Settings& s, const Look& l)
	{
		static const float sight[] = { 0.6f, 1, 1.25f, 1.5f, 1.75f }, trees[] = { 0.75f, 1, 1.5f, 1.5f, 2 }, blades[] = { 0.6f, 1, 1.5f, 2.45f, 3 };
		const int view = std::clamp(s.draw_distance, 0, 4), grass = s.grass_distance ? std::clamp(s.grass_distance - 1, 0, 4) : view;
		Tweaks t;
		t.scene_w = l.w;
		t.scene_h = l.h;
		t.hud = l.hud;
		t.fps = frame_limit(s);
		t.far_sight = view != 1 || grass != 1;
		t.actors = t.objects = sight[view];
		t.trees = 0.5f / trees[view];
		t.grass = 1000 / blades[grass];
		t.more_memory = scene_more_memory();
		constexpr double kHalf = 25 * 3.14159265358979 / 180;
		const double shape = std::min(1.0, view_ratio() * 9 / 16);
		if (s.fov != 100 || shape < 1)
			t.fov = (float)(std::clamp(s.fov, 70, 150) / 100.0 * std::atan(std::tan(kHalf) / shape) / kHalf);
		t.quick_travel = s.quick_travel;
		t.menu_speed = std::clamp(s.menu_speed, 50, 300) / 100.0f;
		t.wear = std::clamp(s.durability, 0, 100000) / 100.0f;
		t.arrow_speed = std::clamp(s.arrow_speed, 0, 4000) / 100.0f;
		t.stamina = s.infinite_stamina;
		t.hearts = s.infinite_hearts;
		t.arrows = s.infinite_arrows;
		t.amiibo = s.infinite_amiibo;
		t.stamps = s.more_stamps;
		t.urbosa = s.infinite_urbosa;
		t.revali = s.infinite_revali;
		t.daruk = s.infinite_daruk;
		t.mipha = s.infinite_mipha;
		t.cycle_energy = s.infinite_motorcycle;
		t.cycle_everywhere = s.motorcycle_everywhere;
		t.master_flags = 0x01 | (s.master_no_one_hit ? 0 : 0x08) | (s.master_no_stun_lock ? 0x10 : 0) | (s.master_regen ? 0x20 : 0) | (s.master_random_fire ? 0x40 : 0) |
			(s.master_damage != 2 ? 0x80 : 0) | (s.master_short_notice ? 0x100 : 0);
		t.master_damage_all = s.master_damage == 1;
		t.no_spawn = (s.no_yiga ? kNoYiga : 0) | (s.no_skeletons ? kNoSkeletons : 0) | (s.no_keese ? kNoKeese : 0) | (s.no_chuchus ? kNoChuchus : 0) |
			(s.no_octoroks ? kNoOctoroks : 0) | (s.no_lizalfos ? kNoLizalfos : 0) | (s.no_animals ? kNoAnimals : 0);
		return t;
	}

	bool wanted(When w, const Look& l)
	{
		switch (w)
		{
		case When::Sharp: return !l.blur;
		case When::Bloom: return l.bloom != 1;
		case When::Haze: return l.haze != 1;
		default: return true;
		}
	}

	std::string fill(std::string_view text, const Look& l)
	{
		const std::pair<std::string_view, std::string> names[] = {
			{ "width", fmt::format("{:.1f}", (double)l.w) }, { "height", fmt::format("{:.1f}", (double)l.h) },
			{ "gameWidth", "1280.0" }, { "gameHeight", "720.0" }, { "shadowRes", fmt::format("{:f}", l.shadow) },
			{ "fxaa", l.fxaa ? "1" : "0" }, { "subPix", "1" }, { "edgeThreshold", "0" }, { "edgeThresholdMin", "0" },
			{ "ultrawideHUDMode", std::to_string(l.hud) }, { "bloom", fmt::format("{:f}", l.bloom) },
			{ "distantfoglevel", fmt::format("{:f}", l.haze) }, { "distantlighting", "1.0" },
			{ "distantfogred", "1.0" }, { "distantfoggreen", "1.0" }, { "distantfogblue", "1.0" },
		};
		std::string out;
		out.reserve(text.size() + 64);
		for (size_t at = 0; at < text.size();)
		{
			const size_t mark = text.find('$', at);
			out += text.substr(at, mark - at);
			if (mark == std::string_view::npos)
				break;
			size_t end = mark + 1;
			while (end < text.size() && isalpha((unsigned char)text[end]))
				end++;
			const std::string_view name = text.substr(mark + 1, end - mark - 1);
			for (auto& [n, v] : names)
				if (n == name)
					out += v;
			at = end;
		}
		return out;
	}

	std::vector<std::pair<SceneShaderId, std::string>> build_sources(const Look& l)
	{
		std::vector<std::pair<SceneShaderId, std::string>> out;
		for (const GameShader& g : kShaders)
		{
			if (!wanted(g.when, l))
				continue;
			const SceneShaderId id{ g.base, g.aux, g.vertex };
			auto same = std::find_if(out.begin(), out.end(), [&](auto& o) { return o.first == id; });
			if (same == out.end())
				same = out.insert(out.end(), { id, {} });
			same->second = fill(g.text, l);
		}
		return out;
	}

	std::vector<SceneShaderId> use_look(const Look& l)
	{
		auto next = build_sources(l);
		std::vector<SceneShaderId> changed;
		std::lock_guard lk(s_mtx);
		auto differs = [&](const auto& a, const auto& b) {
			for (auto& [id, text] : a)
				if (auto o = std::find_if(b.begin(), b.end(), [&](auto& x) { return x.first == id; });
					(o == b.end() || o->second != text) && std::find(changed.begin(), changed.end(), id) == changed.end())
					changed.push_back(id);
		};
		differs(next, s_sources);
		differs(s_sources, next);
		s_sources = std::move(next);
		s_look = l;
		s_known = true;
		return changed;
	}

	void remake(const std::vector<SceneShaderId>& ids)
	{
		for (const SceneShaderId& id : ids)
			LatteAsyncCommands_queueDeleteShader(id.base, id.aux, id.vertex ? LatteConst::ShaderType::Vertex : LatteConst::ShaderType::Pixel);
	}

	struct Wanted
	{
		Look look;
		Tweaks tweaks;
		int lodBias = 0, fullW = 0, fullH = 0;
		bool whole = false;
		bool operator==(const Wanted&) const = default;
	};

	Wanted wanted_now()
	{
		const Settings& s = settings();
		const Size z = pick_size(s);
		Wanted w;
		w.look = make_look(s, z);
		w.tweaks = make_tweaks(s, w.look);
		w.lodBias = z.lodBias;
		w.fullW = z.fullW;
		w.fullH = z.fullH;
		w.whole = s_whole && s.upscale_quality != 4;
		if (sheikah_dynamic_active())
		{
			w.look.w = w.look.h = w.tweaks.scene_w = w.tweaks.scene_h = 0;
			w.lodBias = 0;
		}
		return w;
	}

	Wanted s_used, s_waiting;
	std::chrono::steady_clock::time_point s_changed;
	bool s_due = false, s_memory_at_start = false;
}

bool scene_more_memory()
{
	const Settings& s = settings();
	const bool room = SDL_GetSystemRAM() >= 12 * 1024;
	return s.more_memory == 1 || (s.more_memory == 0 && room) || s.draw_distance >= 3 || mods_need_memory();
}

bool scene_memory_changed() { return s_ready && scene_more_memory() != s_memory_at_start; }

void scene_start()
{
	const Settings& s = settings();
	const Size z = pick_size(s);
	use_size(z);
	const Look l = make_look(s, z);
	use_look(l);
	const Tweaks t = make_tweaks(s, l);
	tweaks_start(t);
	s_memory_at_start = t.more_memory;
	LatteTiming_setCustomVsyncFrequency(t.fps);
	s_used = wanted_now();
	logf("scene: world at %dx%d, shadows x%.2f, %d FPS, menu layout %d", l.w, l.h, l.shadow, t.fps, l.hud);
}

void scene_open()
{
	s_ready = true;
	s_ready.notify_all();
}

void scene_wait() { s_ready.wait(false); }

SceneSize scene_texture(int w, int h, int depth, uint32 format, int tile)
{
	SceneSize out;
	std::lock_guard lk(s_mtx);
	if (!s_known)
		return out;
	bool hud = false;
	for (const SizeRule& r : kSizes)
	{
		if ((r.depth && r.depth != depth) || (r.tile == kNoTileVideo ? tile == 1 : r.tile && r.tile != tile) ||
			std::find(r.sizes.begin(), r.sizes.end(), std::pair{ w, h }) == r.sizes.end() || std::find(r.formats.begin(), r.formats.end(), format) == r.formats.end())
			continue;
		out.resized = true;
		hud |= r.hud;
		const double finer = w == 640 && (h == 360 || h == 368) ? s_look.half : 1;
		out.w = (int)(r.shadow ? w * s_look.shadow + 1e-6 : ((hud ? s_look.fullW : s_look.w) + 1e-6) / 1280 * finer * w + r.addW);
		out.h = (int)(r.shadow ? h * s_look.shadow + 1e-6 : ((hud ? s_look.fullH : s_look.h) + 1e-6) / 720 * finer * h + r.addH);
		if (r.format)
			out.format = r.format;
	}
	if (!out.resized && h == 720 && w > 1504 && depth == 1 && tile == 4 && format == 0x19)
	{
		out.resized = true;
		out.h = s_look.fullH;
		out.w = (int)std::lround((double)w * out.h / h);
	}
	if ((s_look.anisotropy || !s_look.blur) && tile != 1 && std::find(std::begin(kNeverSmoothed), std::end(kNeverSmoothed), format) == std::end(kNeverSmoothed))
		out.anisotropy = s_look.anisotropy;
	return out;
}

void sheikah_target_scale(int w, int h, int toW, int toH, float& x, float& y)
{
	x = (float)toW / w;
	y = (float)toH / h;
	std::lock_guard lk(s_mtx);
	const double finer = w == 640 ? s_look.half : 1, exactX = s_look.w / 1280.0 * finer, exactY = s_look.h / 720.0 * finer;
	auto rounded = [](int from, int to, double scale) { return to > from * scale - 0.01 && to < from * scale + 1; };
	if (s_known && rounded(w, toW, exactX) && rounded(h, toH, exactY))
	{
		x = (float)exactX;
		y = (float)exactY;
	}
}

bool sheikah_color_float(bool isDepth, uint32 format, uint32 width, uint32 height);

uint32 sheikah_target_format(uint32 width, uint32 height, uint32 tile, uint32 format)
{
	if (sheikah_color_float(false, format, width, height))
		return (uint32)Latte::E_GX2SURFFMT::R16_G16_B16_A16_FLOAT;
	const SceneSize z = scene_texture((int)width, (int)height, 1, format, (int)tile);
	return z.format >= 0 ? (uint32)z.format : format;
}

void sheikah_scene_texture(LatteTexture* t)
{
	const SceneSize z = scene_texture(t->width, t->height, t->depth, (uint32)t->format, (int)t->tileMode);
	auto& o = t->overwriteInfo;
	if (z.resized)
	{
		o.hasResolutionOverwrite = true;
		o.width = z.w;
		o.height = z.h;
		o.depth = t->depth;
	}
	if (z.format >= 0)
	{
		o.hasFormatOverwrite = true;
		o.format = z.format;
	}
	if (z.anisotropy >= 0)
		o.anisotropicLevel = z.anisotropy;
}

bool scene_shader(uint64 base, uint64 aux, bool vertex, std::string& source)
{
	std::lock_guard lk(s_mtx);
	for (auto& [id, text] : s_sources)
		if (id == SceneShaderId{ base, aux, vertex })
		{
			source = text;
			return true;
		}
	return false;
}

bool scene_next_size(int& w, int& h)
{
	if (!s_ready)
		return false;
	const Size z = pick_size(settings());
	w = z.w;
	h = z.h;
	return true;
}

bool scene_due() { return s_due; }

bool scene_whole() { return s_whole; }

void scene_world_back()
{
	s_shown = 0;
	s_whole = false;
}

size_t scene_apply()
{
	const Settings& s = settings();
	const Size z = pick_size(s);
	use_size(z);
	const Look l = make_look(s, z);
	const auto changed = use_look(l);
	remake(changed);
	const Tweaks t = make_tweaks(s, l);
	tweaks_change(t);
	LatteTiming_setCustomVsyncFrequency(t.fps);
	s_used = s_waiting = wanted_now();
	s_due = false;
	return changed.size();
}

void scene_update(bool editing)
{
	if (!s_ready)
		return;
	constexpr int kPictureTaken = 12;
	s_shown = g_inventory && settings().upscaler >= 2 ? std::min(s_shown + 1, kPictureTaken) : 0;
	const bool was = std::exchange(s_whole, s_shown == kPictureTaken), turned = was != s_whole;
	const Wanted now = wanted_now();
	const auto time = std::chrono::steady_clock::now();
	if (now == s_used)
	{
		s_waiting = now;
		s_due = false;
		return;
	}
	if (turned)
	{
		s_waiting = now;
		s_due = true;
		return;
	}
	if (now != s_waiting)
	{
		s_waiting = now;
		s_changed = time;
		return;
	}
	s_due = !editing && time - s_changed >= std::chrono::milliseconds(300);
}

float scene_shape() { return (float)(view_ratio() * 9 / 16); }

double scene_target_fps()
{
	const Settings& s = settings();
	const double hz = display_hz();
	return s.fps_limit > 0 ? std::min<double>(s.fps_limit, hz) : hz;
}

