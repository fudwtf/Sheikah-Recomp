#include "Cafe/HW/Latte/Core/LatteOverlay.h"
#include "Cafe/HW/Latte/Renderer/Renderer.h"
#include "config/CemuConfig.h"
#include "Cafe/GraphicPack/GraphicPack2.h"
#include "Cafe/CafeSystem.h"
#include "config/ActiveSettings.h"
#include "WindowSystem.h"
#include "imgui/imgui_extension.h"
#include "util/helpers/helpers.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <SDL3/SDL_scancode.h>
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>
#include <SDL3/SDL_misc.h>

#include "ui.h"
#include "game/play.h"
#include "core/bridge.h"
#include "loading_ui.h"
#include "bench.h"
#include "ui_kit.h"
#include "core/words.h"
#include "quick_hints.h"
#include "menu.h"
#include "cemu/prepare.h"
#include "picture/dynamic.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <cmath>
#include <mutex>
#include <thread>
#include <fstream>
#include <algorithm>
#include <ctime>
#include <functional>
#include "os/os.h"

extern float g_sheikahSharpness;
extern int g_sheikahColorVision;
extern int g_sheikahHdr;
extern int g_sheikahFullW;
extern int g_sheikahGen, g_sheikahGenTimes;
extern int g_sheikahAO, g_sheikahContact;
extern bool g_sheikahMirror;
#include "picture/latency.h"
extern std::atomic<unsigned int> g_sheikahGenerated;
extern float g_sheikahHdrPaper, g_sheikahHdrPeak;
extern float g_sheikahColorVisionStrength;
extern std::atomic<bool> g_sheikahHideHud;
void latte_grab(const std::string& path);
extern int g_sheikahUpscaler;
extern int g_sheikahVendor;
extern int g_sheikahPostAA;
extern int g_sheikahTAA;
std::atomic_int g_compiling_pipelines;
std::atomic_int g_compiling_pipelines_async;
std::atomic_uint64_t g_compiling_pipelines_syncTimeSum;

void scene_update(bool editing);
void start_screen_draw(ImFont* title, float scale, bool menu);
void logf(const char* fmt, ...);

namespace
{
	using Clock = std::chrono::steady_clock;
	double secs(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double>(b - a).count(); }

	const Clock::time_point s_t0 = Clock::now();
	std::atomic<bool> s_menu_open{false};
	std::atomic<int> s_menu_page{-1};
	std::atomic<int64_t> s_last_game_present{0};
	Clock::time_point s_last_idle{};
	bool s_initialized = false;

	ImFont* s_font_ui = nullptr;
	ImFont* s_font_heading = nullptr;
	ImFont* s_font_title = nullptr;
	ImFont* s_font_bar = nullptr;

	struct Tex { ImTextureID id = nullptr; int w = 0, h = 0; };
	std::vector<Tex> s_tex;
	bool s_tex_freed = false;

	struct LoadingClock { double last = -1, dt = 1.0 / 60.0, t = 0; int frame = -1; };
	LoadingClock s_clock;

	double s_fps = 0, s_made = 0;
	std::atomic<uint64_t> s_frames{0};
	int s_draws = 0;

	constexpr int kFrameHistory = 240;
	std::mutex s_frame_mtx;
	float s_frame_ms[kFrameHistory]{};
	int s_frame_head = 0, s_frame_count = 0;
	int64_t s_frame_last = 0;

	std::mutex s_note_mtx;
	struct Note { std::string text; Clock::time_point until; Clock::time_point start; };
	std::vector<Note> s_notes;

	float s_style_scale = 0;
	std::atomic<bool> s_menu_just_opened{false};

	struct Progress
	{
		int stage = -1, total = 0;
		float part = 0, at_start = 0;
		double updated = -1, since = -1;
	};
	Progress s_progress_in;
	std::mutex s_progress_mtx;
	float s_progress_shown = 0;
	constexpr float kStages[] = { 0.0f, 0.02f, 0.3f, 1.0f };

	std::thread s_async_thread;
	std::atomic<bool> s_async_stop{false};
	std::atomic<bool> s_async_active{false};
	std::atomic<int> s_bg_done{0}, s_bg_total{0};
	double s_bg_shown_since = -1;

	struct StatusText { char cur[128] = {}, prev[128] = {}; double changed = -1; };
	StatusText s_status;

	int64_t now_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - s_t0).count(); }
	double now_s() { return std::chrono::duration<double>(Clock::now() - s_t0).count(); }

	float saturate(float x) { return std::clamp(x, 0.0f, 1.0f); }
	float smoothstep(float x) { x = saturate(x); return x * x * (3 - 2 * x); }
	float frac(float x) { return x - std::floor(x); }

	ImU32 rgba(int r, int g, int b, float a) { return IM_COL32(r, g, b, (int)(saturate(a) * 255.0f + 0.5f)); }
	ImU32 sheikah_blue(float a) { return rgba(72, 214, 240, a); }
	ImU32 ivory(float a) { return rgba(238, 244, 242, a); }
	ImU32 shadow(float a) { return rgba(0, 0, 0, a); }

	float ui_unit(ImVec2 size) { return std::max(0.4f, std::min(size.y / 1080.0f, size.x / 1920.0f)); }

	void add_fonts()
	{
		ImGuiIO& io = ImGui::GetIO();
		ImFontAtlas* atlas = io.Fonts;
		ImFontConfig cfg;
		cfg.OversampleH = 2;
		cfg.OversampleV = 1;
		for (const std::string& own : os::fonts(os::Letters::Plain))
		{
			std::error_code ec;
			if (fs::exists(own, ec) && (s_font_ui = sheikah_kit::font_file(atlas, own, 30.0f, &cfg)))
			{
				s_font_ui->Scale = 22.0f / 30.0f;
				const std::string lang = game_language().substr(2);
				static ImVector<ImWchar> menu_letters;
				ImFontGlyphRangesBuilder letters;
				letters.AddText(words_of("ja").c_str());
				letters.BuildRanges(&menu_letters);
				ImFontConfig more = cfg;
				more.MergeMode = true;
				const auto add_letters = [&](float size, bool whole)
				{
					for (const std::string& extra : os::fonts(os::Letters::Japanese))
						if (fs::exists(extra, ec) && sheikah_kit::font_file(atlas, extra, size, &more, whole ? atlas->GetGlyphRangesJapanese() : menu_letters.Data))
							break;
					static const ImWchar cyrillic[] = { 0x0400, 0x052F, 0x2010, 0x2026, 0 };
					sheikah_kit::font_file(atlas, own, size, &more, cyrillic);
				};
				add_letters(30.0f, lang == "ja");
				s_font_bar = sheikah_kit::font_file(atlas, own, 44.0f, &cfg);
				add_letters(44.0f, false);
				break;
			}
		}
		std::string brand = loading_font_path();
		std::error_code gone;
		for (const std::string& f : os::fonts(os::Letters::Heading))
			if (brand.empty() && fs::exists(f, gone))
				brand = f;
		if (!brand.empty())
		{
			s_font_heading = sheikah_kit::font_file(atlas, brand, 40.0f, &cfg);
			s_font_title = sheikah_kit::font_file(atlas, brand, 96.0f, &cfg);
		}
		if (!s_font_ui)
			s_font_ui = atlas->Fonts.empty() ? atlas->AddFontDefault() : atlas->Fonts[0];
		if (!s_font_heading)
			s_font_heading = s_font_ui;
		if (!s_font_title)
			s_font_title = s_font_heading;
		if (!s_font_bar)
			s_font_bar = s_font_ui;
	}

	void ensure_init()
	{
		if (s_initialized || !ImGui::GetCurrentContext())
			return;
		s_initialized = true;
		add_fonts();
		s_tex.resize(loading_image_count());
	}

	void apply_style(float scale)
	{
		if (std::abs(scale - s_style_scale) < 0.01f)
			return;
		s_style_scale = scale;
		sheikah_kit::style(scale);
	}

	void apply_renderer_settings()
	{
		const Settings& s = settings();
		auto& c = GetConfig();
		const int vsync = g_bench_uncap ? 0 : s.vsync;
		if (c.vsync.GetValue() != vsync) c.vsync = vsync;
		if (c.upscale_filter.GetValue() != kBicubicFilter) c.upscale_filter = kBicubicFilter;
		if (c.downscale_filter.GetValue() != kLinearFilter) c.downscale_filter = kLinearFilter;
		if (c.fullscreen_scaling.GetValue() != kKeepAspectRatio) c.fullscreen_scaling = kKeepAspectRatio;
		if (c.async_compile.GetValue() != s.async_shaders) c.async_compile = s.async_shaders;
		g_sheikahUpscaler = s.upscaler;
		g_sheikahVendor = s.upscaler >= 2 ? s.upscaler : 0;
		const int gen = g_bench_uncap || sheikah_dynamic_frames_off() ? 0 : s.frame_gen;
		const int smaa = s.anti_aliasing == 2 && !g_sheikahFullW && !gen,
			taa = s.anti_aliasing == 3 || g_sheikahFullW || (s.anti_aliasing == 2 && gen);
		if (g_sheikahGen != gen)
			logf("renderer: generated frames %s", gen ? "on" : "off");
		g_sheikahGen = gen;
		g_sheikahGenTimes = s.frame_gen_times;
		g_sheikahReflex = s.reflex;
		g_sheikahMirror = s.mirror;
		g_sheikahAO = s.finer_ao;
		g_sheikahContact = s.contact_shadows;
		if (g_sheikahPostAA != smaa)
			logf("renderer: SMAA %s", smaa ? "on" : "off");
		g_sheikahPostAA = smaa;
		if (g_sheikahTAA != taa)
			logf("renderer: TAA %s", taa ? "on" : "off");
		g_sheikahTAA = taa;
		g_sheikahSharpness = s.sharpening / 100.0f;
		g_sheikahHdrPaper = (float)s.hdr_ui;
		g_sheikahHdrPeak = (float)s.hdr_peak;
		g_sheikahHdr = s.hdr == 1 || (s.hdr == 0 && platform_display_hdr());
		g_sheikahColorVision = s.color_vision_strength > 0 ? s.color_vision : 0;
		g_sheikahColorVisionStrength = s.color_vision_strength / 100.0f;
	}

	float loading_fade_seconds() { return settings().loading_screen ? 1.2f : 0.35f; }

	float exit_progress()
	{
		double since = boot_seconds_since_done();
		return since < 0 ? 0.0f : saturate((float)(since / loading_fade_seconds()));
	}

	float loading_alpha() { return exit_progress() < 1.0f ? 1.0f : 0.0f; }
	float content_alpha() { return 1.0f - smoothstep(exit_progress() * 2.0f); }
	float cover_alpha() { return 1.0f - smoothstep(exit_progress() * 2.0f - 1.0f); }

	void upload_textures()
	{
		for (size_t i = 0; i < s_tex.size(); i++)
		{
			if (s_tex[i].id)
				continue;
			LoadingImage img;
			if (!loading_image_take((int)i, img))
				continue;
			s_tex[i].id = g_renderer->GenerateTexture(img.rgb, { img.w, img.h });
			s_tex[i].w = img.w;
			s_tex[i].h = img.h;
			break;
		}
	}

	void free_textures()
	{
		if (s_tex_freed)
			return;
		s_tex_freed = true;
		for (auto& t : s_tex)
			if (t.id)
				g_renderer->DeleteTexture(t.id);
		s_tex.clear();
	}

	double loading_clock_tick()
	{
		const int frame = ImGui::GetFrameCount();
		if (frame == s_clock.frame)
			return s_clock.dt;
		s_clock.frame = frame;
		const double now = now_s();
		if (s_clock.last < 0)
		{
			s_clock.last = now;
			return s_clock.dt;
		}
		double raw = now - s_clock.last;
		s_clock.last = now;
		if (raw <= 0.0 || raw > 0.1)
			raw = s_clock.dt;
		s_clock.dt += (raw - s_clock.dt) * 0.1;
		s_clock.t += s_clock.dt;
		return s_clock.dt;
	}

	void draw_backgrounds(ImDrawList* dl, ImVec2 size, float alpha, double t)
	{
		upload_textures();
		std::vector<sheikah_loading::Slide> slides;
		for (size_t i = 0; i < s_tex.size(); i++)
			if (s_tex[i].id)
				slides.push_back({ s_tex[i].id, s_tex[i].w, s_tex[i].h });
		sheikah_loading::draw_slideshow(dl, slides.data(), slides.size(), size, alpha, t, 5.0f);
	}

	void format_count(char* out, size_t n, int v)
	{
		char raw[16];
		int len = snprintf(raw, sizeof raw, "%d", std::max(v, 0));
		size_t o = 0;
		for (int i = 0; i < len && o + 1 < n; i++)
		{
			if (i > 0 && (len - i) % 3 == 0 && o + 2 < n)
				out[o++] = ',';
			out[o++] = raw[i];
		}
		out[o] = 0;
	}

	bool preparing(double now)
	{
		std::lock_guard lk(s_progress_mtx);
		return now - s_progress_in.updated < 1.5;
	}

	void update_status(double now)
	{
		char next[128];
		if (preparing(now))
			snprintf(next, sizeof next, "Preparing shaders");
		else
			boot_status(next, sizeof next);
		if (strcmp(next, s_status.cur) == 0)
			return;
		memcpy(s_status.prev, s_status.cur, sizeof s_status.cur);
		memcpy(s_status.cur, next, sizeof s_status.cur);
		s_status.changed = now;
	}

	void draw_loading(float alpha, float cover)
	{
		const float dt = (float)loading_clock_tick();
		const double now = now_s();

		ImDrawList* dl = ImGui::GetBackgroundDrawList();
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const double t = s_clock.t;

		dl->AddRectFilled(ImVec2(0, 0), size, shadow(cover));
		if (settings().loading_screen)
			draw_backgrounds(dl, size, alpha, t);

		const float a = alpha * smoothstep((float)(t / 0.4));
		if (a <= 0.0f)
			return;
		Progress progress;
		{
			std::lock_guard lk(s_progress_mtx);
			progress = s_progress_in;
		}
		update_status(now);
		sheikah_loading::draw_title(dl, s_font_title, size, a);

		const sheikah_loading::Bar bar = sheikah_loading::bar_layout(size);
		sheikah_loading::BarText tx;
		tx.label = tr(s_status.cur);
		tx.prev_label = s_status.prev[0] ? tr(s_status.prev) : nullptr;
		tx.label_mix = smoothstep((float)((now - s_status.changed) / 0.3));
		char detail[64] = {};
		float shown = -1.0f;
		if (now - progress.updated < 1.5)
		{
			s_progress_shown += (progress.part - s_progress_shown) * (1.0f - std::exp(-dt * 12.0f));
			shown = s_progress_shown;
			const double spent = now - progress.since;
			const float moved = progress.part - progress.at_start;
			if (spent > 3.0 && moved > 0.05f)
			{
				const double left = spent / moved * (1.0f - progress.part);
				if (left >= 60.0)
					snprintf(detail, sizeof detail, "about %d min left", (int)(left / 60.0 + 0.5));
				else
					snprintf(detail, sizeof detail, "about %d s left", std::max(1, (int)(left + 0.5)));
				tx.detail = tr(detail);
			}
			if (spent > 3.0 && prepare_is_active())
				tx.extra = tr("Esc or B: play now");
		}
		sheikah_loading::draw_bar(dl, s_font_bar, bar, a, shown, t, tx);
	}

	void draw_notifications()
	{
		std::lock_guard lk(s_note_mtx);
		auto now = Clock::now();
		std::erase_if(s_notes, [&](const Note& n) { return now > n.until; });
		if (s_notes.empty())
			return;
		ImDrawList* dl = ImGui::GetForegroundDrawList();
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const float u = ui_unit(size);
		const float fs = std::max(15.0f, 24.0f * u), pad = fs * 0.75f, dot = fs * 0.2f;
		float y = std::max(24.0f, 44.0f * u);
		for (auto& n : s_notes)
		{
			const float in = smoothstep((float)secs(n.start, now) / 0.3f);
			const float out = smoothstep((float)secs(now, n.until) / 0.4f);
			const float a = std::min(in, out);
			const char* const text = tr(n.text.c_str());
			const ImVec2 ts = s_font_ui->CalcTextSizeA(fs, FLT_MAX, 0, text);
			const float w = ts.x + pad * 2 + dot * 4;
			const float x = std::max(24.0f, 40.0f * u);
			const ImVec2 p0(x, y), p1(x + w, y + ts.y + pad * 1.3f);
			sheikah_loading::draw_card(dl, p0, p1, a, pad * 0.7f);
			dl->AddCircleFilled(ImVec2(p0.x + pad + dot, (p0.y + p1.y) / 2), dot, sheikah_blue(a), 16);
			dl->AddText(s_font_ui, fs, ImVec2(p0.x + pad + dot * 4, p0.y + pad * 0.65f), ivory(a), text);
			y += (p1.y - p0.y + pad * 0.5f) * std::min(1.0f, out * 1.5f);
		}
	}

	void draw_background_pipelines()
	{
		const int total = s_bg_total, done = s_bg_done;
		const double now = now_s();
		if (total <= 0 || loading_alpha() > 0.0f)
		{
			s_bg_shown_since = -1;
			return;
		}
		if (s_bg_shown_since < 0)
			s_bg_shown_since = now;
		const float a = 0.85f * smoothstep((float)((now - s_bg_shown_since) / 0.5));
		char d[16], t[16], text[96];
		format_count(d, sizeof d, done);
		format_count(t, sizeof t, total);
		snprintf(text, sizeof text, "%s   %s / %s", tr("Preparing graphics"), d, t);
		ImDrawList* dl = ImGui::GetForegroundDrawList();
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const float u = sheikah_loading::unit(size);
		const float fs = std::max(16.0f, 22.0f * u), pad = fs * 0.75f, bar_h = std::max(5.0f, 7.0f * u);
		const ImVec2 ts = s_font_bar->CalcTextSizeA(fs, FLT_MAX, 0, text);
		const float w = std::max(ts.x, 320.0f * u) + pad * 2, h = ts.y + bar_h + pad * 2.1f;
		const ImVec2 p0(fs, size.y - fs - h), p1(p0.x + w, size.y - fs);
		sheikah_loading::draw_card(dl, p0, p1, a, pad * 0.7f);
		dl->AddText(s_font_bar, fs, ImVec2(p0.x + pad, p0.y + pad * 0.8f), ivory(a), text);
		const ImVec2 b0(p0.x + pad, p1.y - pad * 0.8f - bar_h), b1(p1.x - pad, p1.y - pad * 0.8f);
		const float fr = saturate((float)done / (float)total);
		dl->AddRectFilled(b0, b1, ivory(a * 0.14f), bar_h / 2);
		if (fr > 0.0f)
			dl->AddRectFilled(b0, ImVec2(b0.x + std::max(bar_h, (b1.x - b0.x) * fr), b1.y), sheikah_blue(a), bar_h / 2);
	}

	float percentile_low(std::vector<float> ms, float worst_fraction)
	{
		if (ms.empty())
			return 0.0f;
		std::sort(ms.begin(), ms.end(), std::greater<float>());
		const size_t n = std::max<size_t>(1, (size_t)(ms.size() * worst_fraction));
		double sum = 0;
		for (size_t i = 0; i < n; i++)
			sum += ms[i];
		return sum > 0 ? (float)(1000.0 * n / sum) : 0.0f;
	}

	double memory_gb()
	{
		return os::memory_used() / (1024.0 * 1024.0 * 1024.0);
	}

	void draw_perf_full()
	{
		std::vector<float> ms;
		{
			std::lock_guard lk(s_frame_mtx);
			for (int i = 0; i < s_frame_count; i++)
				ms.push_back(s_frame_ms[(s_frame_head - s_frame_count + i + kFrameHistory) % kFrameHistory]);
		}
		static double mem = 0, mem_at = -10;
		static float video = 0, budget = 0, total = 0;
		if (now_s() - mem_at > 0.5)
		{
			mem = memory_gb();
			sheikah_video_memory(video, budget, total);
			mem_at = now_s();
		}
		char l1[96], l2[96], l3[96], l4[96] = {};
		const bool idle = s_fps <= 0 || ms.empty();
		if (idle)
		{
			snprintf(l1, sizeof l1, "Waiting for the game");
			snprintf(l2, sizeof l2, "No frames yet");
		}
		else
		{
			s_made > 1 ? snprintf(l1, sizeof l1, "%.0f FPS   %.0f real", s_fps + s_made, s_fps) : snprintf(l1, sizeof l1, "%.0f FPS   %.1f ms", s_fps, 1000.0 / s_fps);
			snprintf(l2, sizeof l2, "1%% low %.0f FPS   %d draws", percentile_low(ms, 0.01f), s_draws);
		}
		const float delay = sheikah_reflex_delay_ms();
		if (delay > 0 && !idle)
		{
			const size_t n = strlen(l1);
			snprintf(l1 + n, sizeof l1 - n, "   delay %.1f ms", delay);
		}
		if (mem > 0)
			video > 0 ? snprintf(l3, sizeof l3, "Memory %.1f GB   Video %.1f of %.1f GB%s", mem, video, budget, g_hold_30fps ? "   Held at 30 (F5)" : "")
				: snprintf(l3, sizeof l3, "Memory %.1f GB%s", mem, g_hold_30fps ? "   Held at 30 (F5)" : "");
		else
			snprintf(l3, sizeof l3, "%s", g_hold_30fps ? "Held at 30 (F5)" : "");
		const char* frames = sheikah_dynamic_frames_off() ? "generated frames off, no gain" : sheikah_dynamic_frames_useless() && settings().frame_gen ? "generated frames gain nothing" : "";
		if (sheikah_dynamic_active())
			snprintf(l4, sizeof l4, "Dynamic %.1fx   target %.0f FPS%s%s", sheikah_dynamic_factor(), sheikah_dynamic_target(), *frames ? "   " : "", frames);
		else if (*frames)
			snprintf(l4, sizeof l4, "%c%s", 'G', frames + 1);
		const char *const t1 = tr(l1), *const t2 = tr(l2), *const t3 = tr(l3), *const t4 = tr(l4);
		ImDrawList* dl = ImGui::GetForegroundDrawList();
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const float u = ui_unit(size);
		const float fs = std::max(14.0f, 20.0f * u), pad = fs * 0.6f, line = fs * 1.3f;
		const float gw = std::max(220.0f, 300.0f * u), gh = fs * 2.6f;
		float tw = gw;
		for (const char* t : { t1, t2, t3, t4 })
			tw = std::max(tw, s_font_ui->CalcTextSizeA(fs, FLT_MAX, 0, t).x);
		const int lines = 2 + (l3[0] != 0) + (l4[0] != 0);
		const ImVec2 p1(size.x - fs, fs * 0.7f + pad * 2 + line * lines + gh + pad);
		const ImVec2 p0(p1.x - tw - pad * 2, fs * 0.7f);
		sheikah_loading::draw_card(dl, p0, p1, 1.0f, pad);
		const ImU32 state = idle ? ivory(0.85f) : s_fps >= 55 ? rgba(120, 235, 160, 1) : s_fps >= 28 ? rgba(255, 196, 92, 1) : rgba(255, 104, 96, 1);
		float y = p0.y + pad;
		dl->AddText(s_font_ui, fs, ImVec2(p0.x + pad, y), state, t1);
		y += line;
		dl->AddText(s_font_ui, fs, ImVec2(p0.x + pad, y), ivory(0.85f), t2);
		y += line;
		if (l3[0])
		{
			dl->AddText(s_font_ui, fs, ImVec2(p0.x + pad, y), ivory(0.7f), t3);
			y += line;
		}
		if (l4[0])
		{
			dl->AddText(s_font_ui, fs, ImVec2(p0.x + pad, y), ivory(0.7f), t4);
			y += line;
		}
		const ImVec2 g0(p0.x + pad, y + pad * 0.3f), g1(p1.x - pad, y + pad * 0.3f + gh);
		dl->AddRectFilled(g0, g1, ivory(0.06f), 4.0f);
		float top = 1000.0f / 30.0f;
		for (float v : ms)
			top = std::max(top, v);
		const float y60 = g1.y - (g1.y - g0.y) * (1000.0f / 60.0f) / top;
		dl->AddLine(ImVec2(g0.x, y60), ImVec2(g1.x, y60), ivory(0.15f));
		if (ms.size() >= 2)
		{
			std::vector<ImVec2> pts;
			const float step = (g1.x - g0.x) / (kFrameHistory - 1);
			const float x0 = g1.x - step * (ms.size() - 1);
			for (size_t i = 0; i < ms.size(); i++)
				pts.emplace_back(x0 + step * i, g1.y - (g1.y - g0.y) * std::min(ms[i], top) / top);
			dl->AddPolyline(pts.data(), (int)pts.size(), sheikah_blue(0.95f), ImDrawFlags_None, std::max(1.0f, 1.5f * u));
		}
	}

	void draw_fps()
	{
		if (!settings().show_fps)
			return;
		if (settings().perf_full)
		{
			draw_perf_full();
			return;
		}
		char buf[64];
		if (s_made > 1)
			snprintf(buf, sizeof buf, "%.0f FPS   %.0f real   %d draws", s_fps + s_made, s_fps, s_draws);
		else
			snprintf(buf, sizeof buf, "%.0f FPS   %.1f ms   %d draws", s_fps, s_fps > 0 ? 1000.0 / s_fps : 0.0, s_draws);
		const char* const text = tr(buf);
		ImDrawList* dl = ImGui::GetForegroundDrawList();
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const float u = ui_unit(size);
		const float fs = std::max(14.0f, 20.0f * u);
		const ImVec2 ts = s_font_ui->CalcTextSizeA(fs, FLT_MAX, 0, text);
		const float dot = fs * 0.22f, pad = fs * 0.5f;
		const ImVec2 p0(size.x - ts.x - dot * 4 - pad * 2 - fs, fs * 0.7f), p1(size.x - fs, p0.y + ts.y + pad);
		const ImU32 state = s_fps >= 55 ? rgba(120, 235, 160, 1) : s_fps >= 28 ? rgba(255, 196, 92, 1) : rgba(255, 104, 96, 1);
		sheikah_loading::draw_card(dl, p0, p1, 1.0f, (p1.y - p0.y) / 2);
		dl->AddCircleFilled(ImVec2(p0.x + pad + dot, (p0.y + p1.y) / 2), dot, state, 12);
		dl->AddText(s_font_ui, fs, ImVec2(p0.x + pad + dot * 3, p0.y + pad / 2), ivory(0.92f), text);
	}

	std::atomic<int> s_photo_frames{0};

	ImVec2 text_card(ImVec2 p, ImVec2 anchor, const std::string& english, float fs, float a)
	{
		const std::string text = tr(english);
		const float pad = fs * 0.6f;
		const ImVec2 ts = s_font_ui->CalcTextSizeA(fs, FLT_MAX, 0, text.c_str()), full(ts.x + pad * 2, ts.y + pad * 1.1f);
		const ImVec2 p0(p.x - full.x * anchor.x, p.y - full.y * anchor.y);
		ImDrawList* dl = ImGui::GetForegroundDrawList();
		sheikah_loading::draw_card(dl, p0, ImVec2(p0.x + full.x, p0.y + full.y), a, pad * 0.7f);
		dl->AddText(s_font_ui, fs, ImVec2(p0.x + pad, p0.y + pad * 0.55f), ivory(a), text.c_str());
		return full;
	}

	void take_photo_now()
	{
		std::error_code ec;
		const auto dir = ActiveSettings::GetUserDataPath() / "screenshots";
		fs::create_directories(dir, ec);
		char name[64];
		time_t t = time(nullptr);
		strftime(name, sizeof name, "photo_%Y%m%d_%H%M%S", localtime(&t));
		std::string file = name;
		for (int i = 2; fs::exists(dir / (file + ".png"), ec); i++)
			file = std::string(name) + "_" + std::to_string(i);
		latte_grab(_pathToUtf8(dir / (file + ".png")));
		overlay_notify("Photo saved: " + file + ".png", 2000);
	}

	void draw_labels(const PlayStatus& st)
	{
		ImDrawList* dl = ImGui::GetForegroundDrawList();
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const float k = std::min(size.x / 1280.0f, size.y / 720.0f);
		char t[48];
		for (const ItemLabel& l : play_item_labels())
		{
			snprintf(t, sizeof t, "%d/%d", (l.now + 99) / 100, l.full);
			const float fs = std::max(9.0f, 15.0f * k);
			const ImVec2 ts = s_font_ui->CalcTextSizeA(fs, FLT_MAX, 0, t), at(std::round(size.x / 2 + l.x * k - ts.x / 2), std::round(size.y / 2 - l.y * k - ts.y / 2));
			const float part = (float)l.now / (l.full * 100.0f);
			dl->AddText(s_font_ui, fs, ImVec2(at.x + 1, at.y + 1), rgba(0, 0, 0, 0.9f), t);
			dl->AddText(s_font_ui, fs, at, part > 0.5f ? ivory(1) : part > 0.2f ? rgba(255, 214, 102, 1) : rgba(255, 120, 104, 1), t);
		}
		if (settings().link_health && st.in_world && st.max_life > 0 && !st.photo && !g_game_menu)
		{
			snprintf(t, sizeof t, "Health %d / %d", st.life, st.max_life);
			const char* const health = tr(t);
			const float fs = std::max(12.0f, 18.0f * k), pad = fs * 0.5f, part = (float)st.life / st.max_life;
			const ImVec2 ts = s_font_ui->CalcTextSizeA(fs, FLT_MAX, 0, health), at(24.0f * k, 150.0f * k);
			sheikah_loading::draw_card(dl, at, ImVec2(at.x + ts.x + pad * 2, at.y + ts.y + pad), 0.9f, pad * 0.7f);
			dl->AddText(s_font_ui, fs, ImVec2(at.x + pad, at.y + pad / 2), part > 0.5f ? rgba(150, 232, 120, 1) : part > 0.25f ? rgba(255, 214, 102, 1) : rgba(255, 120, 104, 1), health);
		}
	}

	void draw_ray_notice()
	{
		static int frames = 0;
		static Clock::time_point until{};
		if (frames < 0 || !sheikah_rt_started() || start_screen_open() || !boot_loading_done())
			return;
		if (frames < 90)
		{
			if (++frames == 90)
				until = Clock::now() + std::chrono::seconds(7);
			return;
		}
		if (Clock::now() > until)
		{
			frames = -1;
			return;
		}
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const float u = ui_unit(size);
		text_card(ImVec2(size.x / 2, 28 * u), ImVec2(0.5f, 0), "Ray tracing is on: it lowers the frame rate. Too slow? Turn it off on the start screen.", std::max(15.0f, 20.0f * u), 0.95f);
	}

	void draw_play()
	{
		const PlayStatus st = play_status();
		g_sheikahHideHud = st.photo;
		if (s_photo_frames > 0)
		{
			if (--s_photo_frames == 2)
				take_photo_now();
			return;
		}
		if (loading_alpha() > 0.0f || s_menu_open)
			return;
		draw_labels(st);
		draw_quick_hints(ImGui::GetForegroundDrawList(), s_font_ui, g_ui_input_source == 1);
		ImDrawList* dl = ImGui::GetForegroundDrawList();
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const float u = ui_unit(size), fs = std::max(15.0f, 22.0f * u), edge = std::max(20.0f, 36.0f * u);
		if (st.photo)
		{
			if (st.path_playing)
				return;
			const PhotoFilter* f = play_photo_filter();
			const std::string filter = std::string("Filter: ") + (f ? f->name : "none");
			char path[200];
			std::string keys;
			if (g_ui_input_source == 1)
			{
				keys = "Leave: both stick clicks   Move: left stick   Up, down: ZR, ZL   Filter: d-pad up   Hour: d-pad left, right   Picture: d-pad down";
				snprintf(path, sizeof path, "Y: add keyframe (%d)   X: play path (%.1fs)   B: remove keyframe   %s", st.keyframes, st.path_seconds, filter.c_str());
			}
			else
			{
				keys = "Leave: Home   Move: W A S D   Up, down: E, Q   Fast, slow: Shift, Ctrl   Filter: F8   Hour: [ ]   Picture: F7";
				snprintf(path, sizeof path, "K: keyframe (%d)   Backspace: undo   C: clear   P: play (%.1fs)   O: loop (%s)   -/+: speed   %s", st.keyframes, st.path_seconds,
					st.path_loop ? "On" : "Off", filter.c_str());
			}
			const float y = size.y - edge - text_card(ImVec2(size.x / 2, size.y - edge), ImVec2(0.5f, 1), path, fs * 0.8f, 0.9f).y - fs * 0.3f;
			text_card(ImVec2(size.x / 2, y), ImVec2(0.5f, 1), keys, fs * 0.8f, 0.9f);
			return;
		}
		if (st.traveling)
		{
			char left[48];
			snprintf(left, sizeof left, "   %.0f m", st.travel_left);
			text_card(ImVec2(size.x / 2, size.y - edge * 2), ImVec2(0.5f, 1), "Travelling to " + st.travel_name + (st.travel_left > 20 ? left : ""), fs, 0.95f);
		}
		if (settings().enemy_health && st.target_max > 0 && st.target_age < 4.0)
		{
			const float a = smoothstep((float)(4.0 - st.target_age) / 0.4f), w = 320.0f * std::max(u, 0.6f), h = fs * 0.35f;
			const ImVec2 p0(size.x / 2 - w / 2, edge + fs * 1.5f);
			char t[64];
			snprintf(t, sizeof t, "%d / %d     -%d", st.target_life, st.target_max, st.target_hit);
			const ImVec2 ts = s_font_ui->CalcTextSizeA(fs, FLT_MAX, 0, t);
			sheikah_loading::draw_card(dl, ImVec2(p0.x - fs * 0.6f, p0.y - fs * 1.7f), ImVec2(p0.x + w + fs * 0.6f, p0.y + h + fs * 0.6f), a, fs * 0.4f);
			dl->AddText(s_font_ui, fs, ImVec2(size.x / 2 - ts.x / 2, p0.y - fs * 1.5f), ivory(a), t);
			dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), ivory(a * 0.15f), h / 2);
			const float part = saturate((float)st.target_life / st.target_max);
			if (part > 0)
				dl->AddRectFilled(p0, ImVec2(p0.x + std::max(h, w * part), p0.y + h), rgba(255, 104, 96, a), h / 2);
		}
	}

	void draw_all()
	{
		ensure_init();
		const Settings& s = settings();
		scene_update(ImGui::IsAnyItemActive());
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const float scale = std::max(0.6f, std::min(size.y / 900.0f, size.x / 1280.0f)) * s.ui_size / 100.0f;
		apply_style(scale);
		ImGui::GetIO().FontGlobalScale = scale;
		words_language(settings().menu_language.empty() ? game_language().substr(2) : settings().menu_language);
		ImGui::PushFont(s_font_ui);

		if (start_screen_open())
		{
			loading_clock_tick();
			ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), size, shadow(1));
			draw_backgrounds(ImGui::GetBackgroundDrawList(), size, 1.0f, s_clock.t);
			start_screen_draw(s_font_title, scale, s_menu_open);
		}
		else if (loading_alpha() > 0.0f)
			draw_loading(content_alpha(), cover_alpha());
		else if (!s_tex_freed && boot_loading_done())
			free_textures();
		if (s_menu_just_opened.exchange(false))
		{
			const char* page = getenv("SHEIKAH_MENU_TAB");
			menu_opened(page ? atoi(page) : s_menu_page.exchange(-1));
		}
		if ((g_cutscene && s.cutscenes_16_9) || g_map_framed)
		{
			const float w = std::min(size.x, size.y * 16 / 9), h = std::min(size.y, size.x * 9 / 16), x = (size.x - w) / 2, y = (size.y - h) / 2;
			ImDrawList* dl = ImGui::GetBackgroundDrawList();
			if (x > 1)
				dl->AddRectFilled({ 0, 0 }, { x, size.y }, IM_COL32_BLACK), dl->AddRectFilled({ size.x - x, 0 }, size, IM_COL32_BLACK);
			if (y > 1)
				dl->AddRectFilled({ 0, 0 }, { size.x, y }, IM_COL32_BLACK), dl->AddRectFilled({ 0, size.y - y }, size, IM_COL32_BLACK);
		}
		menu_draw(s_font_heading, scale);
		menu_flush_settings(!s_menu_open);
		draw_play();
		if (s_photo_frames == 0)
		{
			if (!start_screen_open())
				draw_fps();
			draw_background_pipelines();
			draw_ray_notice();
			draw_notifications();
			benchmark_overlay(s_font_ui, std::max(15.0f, 22.0f * ui_unit(size)));
		}
		ImGui::PopFont();
	}

	ImGuiKey imgui_key(int sc)
	{
		if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return (ImGuiKey)(ImGuiKey_A + (sc - SDL_SCANCODE_A));
		if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return (ImGuiKey)(ImGuiKey_1 + (sc - SDL_SCANCODE_1));
		switch (sc)
		{
		case SDL_SCANCODE_0: return ImGuiKey_0;
		case SDL_SCANCODE_RETURN: return ImGuiKey_Enter;
		case SDL_SCANCODE_KP_ENTER: return ImGuiKey_KeypadEnter;
		case SDL_SCANCODE_ESCAPE: return ImGuiKey_Escape;
		case SDL_SCANCODE_BACKSPACE: return ImGuiKey_Backspace;
		case SDL_SCANCODE_TAB: return ImGuiKey_Tab;
		case SDL_SCANCODE_SPACE: return ImGuiKey_Space;
		case SDL_SCANCODE_LEFT: return ImGuiKey_LeftArrow;
		case SDL_SCANCODE_RIGHT: return ImGuiKey_RightArrow;
		case SDL_SCANCODE_UP: return ImGuiKey_UpArrow;
		case SDL_SCANCODE_DOWN: return ImGuiKey_DownArrow;
		case SDL_SCANCODE_PAGEUP: return ImGuiKey_PageUp;
		case SDL_SCANCODE_PAGEDOWN: return ImGuiKey_PageDown;
		case SDL_SCANCODE_HOME: return ImGuiKey_Home;
		case SDL_SCANCODE_END: return ImGuiKey_End;
		case SDL_SCANCODE_DELETE: return ImGuiKey_Delete;
		case SDL_SCANCODE_INSERT: return ImGuiKey_Insert;
		case SDL_SCANCODE_LCTRL: return ImGuiKey_LeftCtrl;
		case SDL_SCANCODE_RCTRL: return ImGuiKey_RightCtrl;
		case SDL_SCANCODE_LSHIFT: return ImGuiKey_LeftShift;
		case SDL_SCANCODE_RSHIFT: return ImGuiKey_RightShift;
		case SDL_SCANCODE_LALT: return ImGuiKey_LeftAlt;
		case SDL_SCANCODE_RALT: return ImGuiKey_RightAlt;
		default: return ImGuiKey_None;
		}
	}

	ImGuiKey imgui_pad_key(int pb)
	{
		if (settings().xbox_menu && (pb == PB_A || pb == PB_B))
			pb = pb == PB_A ? PB_B : PB_A;
		switch (pb)
		{
		case PB_A: return ImGuiKey_GamepadFaceDown;
		case PB_B: return ImGuiKey_GamepadFaceRight;
		case PB_X: return ImGuiKey_GamepadFaceUp;
		case PB_Y: return ImGuiKey_GamepadFaceLeft;
		case PB_UP: return ImGuiKey_GamepadDpadUp;
		case PB_DOWN: return ImGuiKey_GamepadDpadDown;
		case PB_LEFT: return ImGuiKey_GamepadDpadLeft;
		case PB_RIGHT: return ImGuiKey_GamepadDpadRight;
		case PB_L: return ImGuiKey_GamepadL1;
		case PB_R: return ImGuiKey_GamepadR1;
		case PB_ZL: return ImGuiKey_GamepadL2;
		case PB_ZR: return ImGuiKey_GamepadR2;
		case PB_PLUS: return ImGuiKey_GamepadStart;
		case PB_MINUS: return ImGuiKey_GamepadBack;
		default: return ImGuiKey_None;
		}
	}
}

void platform_take_photo() { s_photo_frames = 6; }
bool overlay_menu_open() { return s_menu_open || start_screen_open(); }
bool overlay_settings_open() { return s_menu_open; }
void overlay_open_page(int page)
{
	s_menu_page = page;
	overlay_set_menu(true);
}
void overlay_set_menu(bool open)
{
	if (s_menu_open.exchange(open) == open)
		return;
	if (open)
		s_menu_just_opened = true;
	else
		input_begin_capture(CaptureKind::None, 0, 0);
}
void overlay_toggle_menu() { overlay_set_menu(!s_menu_open); }
void overlay_toggle_console()
{
	if (!s_menu_open)
	{
		console_opened();
		g_menu_console = true;
	}
	else if (!g_menu_console)
		return;
	overlay_set_menu(!s_menu_open);
}

bool sheikah_menu_open() { return s_menu_open; }

void sheikah_frame_rates(double& fps, double& made)
{
	fps = s_fps;
	made = s_made;
}

void overlay_stats(double& fps, uint64_t& frames)
{
	fps = s_fps;
	frames = s_frames;
}

void overlay_notify(const std::string& text, int ms)
{
	std::lock_guard lk(s_note_mtx);
	auto now = Clock::now();
	s_notes.push_back({ text, now + std::chrono::milliseconds(ms), now });
	if (s_notes.size() > 5)
		s_notes.erase(s_notes.begin());
}

namespace
{
	Uint64 display_period_ns()
	{
		const SDL_DisplayID d = SDL_GetPrimaryDisplay();
		const SDL_DisplayMode* m = d ? SDL_GetCurrentDisplayMode(d) : nullptr;
		const double hz = m && m->refresh_rate >= 24.0f ? m->refresh_rate : 60.0;
		return (Uint64)(1e9 / hz);
	}

	bool present_is_paced()
	{
		const int v = GetConfig().vsync.GetValue();
		return v == 1 || v == 3;
	}
}

bool SheikahOverlay_IdleFrame(bool force)
{
	if (!g_renderer)
		return false;
	if (s_initialized && loading_alpha() <= 0.0f)
		return false;
	auto now = Clock::now();
	if (!force)
	{
		if (now_ns() - s_last_game_present.load() < 120'000'000)
			return false;
		static const auto period = std::chrono::nanoseconds(display_period_ns());
		const bool paced = present_is_paced();
		if (now < s_last_idle + (paced ? period * 3 / 4 : period))
			return false;
		s_last_idle = paced ? now : std::max(s_last_idle + period, now - period);
	}
	else
		s_last_idle = now;
	if (!g_renderer->BeginFrame(true))
		return false;
	if (g_renderer->ImguiBegin(true))
	{
		apply_renderer_settings();
		draw_all();
		g_renderer->ImguiEnd();
	}
	g_renderer->SwapBuffers(true, false);
	return true;
}

bool SheikahOverlay_DrawBackdrop()
{
	ensure_init();
	if (loading_alpha() <= 0.0f)
		return false;
	draw_loading(content_alpha(), cover_alpha());
	return true;
}

void SheikahOverlay_SetShaderProgress(bool pipelines, int done, int total)
{
	std::lock_guard lk(s_progress_mtx);
	Progress& p = s_progress_in;
	const double now = now_s();
	if (p.since < 0)
		p.since = now;
	if (pipelines)
		p.stage = 2;
	else if (total != p.total)
		p.stage = std::min(p.stage + 1, 1);
	p.total = total;
	const float within = total > 0 ? saturate((float)done / (float)total) : 0.0f;
	p.part = std::max(p.part, kStages[p.stage] + (kStages[p.stage + 1] - kStages[p.stage]) * within);
	p.updated = now;
	prepare_active(!prepare_skipped());
}

bool SheikahOverlay_AsyncLoading() { return s_async_active; }

void SheikahOverlay_SetBackgroundPipelines(int done, int total)
{
	prepare_active(false);
	s_bg_done = done;
	s_bg_total = total;
}

bool SheikahOverlay_PacedIdleFrame()
{
	static const Uint64 period = display_period_ns();
	thread_local Uint64 next = 0;
	const bool presented = SheikahOverlay_IdleFrame(true);
	const Uint64 now = SDL_GetTicksNS();
	if (presented && present_is_paced())
	{
		next = now;
		return true;
	}
	next = std::max(next + period, now > period ? now - period : 0);
	if (next > now)
		SDL_DelayPrecise(next - now);
	return presented;
}

void SheikahOverlay_BeginAsyncLoading()
{
	if (s_async_active || !g_renderer || getenv("SHEIKAH_SYNC_LOADING_SCREEN"))
		return;
	s_async_stop = false;
	s_async_active = true;
	s_async_thread = std::thread([] {
		SetThreadName("Loading screen");
		while (!s_async_stop)
			SheikahOverlay_PacedIdleFrame();
	});
}

void SheikahOverlay_EndAsyncLoading()
{
	if (!s_async_active)
		return;
	s_async_stop = true;
	if (s_async_thread.joinable())
		s_async_thread.join();
	s_async_active = false;
}

bool SheikahOverlay_DrawShaderProgress(bool pipelines, int done, int total)
{
	ensure_init();
	SheikahOverlay_SetShaderProgress(pipelines, done, total);
	apply_style(std::max(0.6f, ImGui::GetIO().DisplaySize.y / 900.0f) * settings().ui_size / 100.0f);
	if (!SheikahOverlay_DrawBackdrop())
		ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImGui::GetIO().DisplaySize, IM_COL32(0, 0, 0, 255));
	return true;
}

void LatteOverlay_init() {}

void LatteOverlay_render(bool pad_view)
{
	if (pad_view)
		return;
	{
		const int64_t t = now_ns();
		const int64_t last = s_last_game_present.exchange(t);
		if (last > 0 && t > last)
		{
			const float ms = (float)((t - last) / 1e6);
			benchmark_frame(ms);
			s_frames++;
			std::lock_guard lk(s_frame_mtx);
			s_frame_ms[s_frame_head] = ms;
			s_frame_head = (s_frame_head + 1) % kFrameHistory;
			s_frame_count = std::min(s_frame_count + 1, kFrameHistory);
		}
	}
	bench_present();
	bench_burst();
	apply_renderer_settings();
	draw_all();
}

void LatteOverlay_updateStats(double fps, sint32 drawcalls, sint32 fastDrawcalls)
{
	s_fps = fps;
	{
		static unsigned int before = 0;
		static auto when = std::chrono::steady_clock::now();
		const unsigned int made = g_sheikahGenerated.load(std::memory_order_relaxed);
		const auto now = std::chrono::steady_clock::now();
		const double span = std::chrono::duration<double>(now - when).count();
		if (span > 0.2)
		{
			s_made = (made - before) / span;
			before = made;
			when = now;
		}
	}
	s_draws = drawcalls;
	static const bool log_fps = getenv("SHEIKAH_FPS_LOG") != nullptr;
	if (log_fps)
		logf("fps: %.2f generated %.2f delay %.1f", fps, s_made, sheikah_reflex_delay_ms());
}

void LatteOverlay_pushNotification(const std::string& text, sint32 duration)
{
	overlay_notify(text, duration);
}

ImFont* ImGui_GetFont(float size)
{
	if (!ImGui::GetCurrentContext())
		return nullptr;
	if (s_font_ui)
		return s_font_ui;
	ImFontAtlas* atlas = ImGui::GetIO().Fonts;
	return (atlas && !atlas->Fonts.empty()) ? atlas->Fonts[0] : nullptr;
}
void ImGui_PrecacheFonts() { ensure_init(); }
void ImGui_ClearFonts() {}

void ImGui_UpdateWindowInformation(bool mainWindow)
{
	ImGuiIO& io = ImGui::GetIO();
	if (!mainWindow)
	{
		io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
		return;
	}
	static Clock::time_point last_frame = Clock::now();
	const auto this_frame = Clock::now();
	io.DeltaTime = (float)std::clamp(secs(last_frame, this_frame), 0.0001, 0.1);
	last_frame = this_frame;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
	io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
	io.MouseDrawCursor = false;
	bool open = overlay_menu_open();
	static std::vector<UiEvent> events;
	ui_take_events(events);
	for (const UiEvent& e : events)
	{
		const bool release = (e.type == UiEvent::Key || e.type == UiEvent::MouseButton) && !e.down;
		if (!open && !release && e.type != UiEvent::Focus)
			continue;
		switch (e.type)
		{
		case UiEvent::MousePos: io.AddMousePosEvent(e.x, e.y); break;
		case UiEvent::MouseButton: io.AddMouseButtonEvent(e.key, e.down); break;
		case UiEvent::MouseWheel: io.AddMouseWheelEvent(e.x, e.y); break;
		case UiEvent::Text: io.AddInputCharactersUTF8(e.text); break;
		case UiEvent::Focus: io.AddFocusEvent(e.down); break;
		case UiEvent::Key:
			if (e.key < 0)
			{
				ImGuiKey k = imgui_pad_key(-1 - e.key);
				if (k != ImGuiKey_None)
					io.AddKeyEvent(k, e.down);
			}
			else
			{
				ImGuiKey k = imgui_key(e.key);
				if (k != ImGuiKey_None)
					io.AddKeyEvent(k, e.down);
				if (e.key == SDL_SCANCODE_LCTRL || e.key == SDL_SCANCODE_RCTRL) io.AddKeyEvent(ImGuiMod_Ctrl, e.down);
				if (e.key == SDL_SCANCODE_LSHIFT || e.key == SDL_SCANCODE_RSHIFT) io.AddKeyEvent(ImGuiMod_Shift, e.down);
				if (e.key == SDL_SCANCODE_LALT || e.key == SDL_SCANCODE_RALT) io.AddKeyEvent(ImGuiMod_Alt, e.down);
			}
			break;
		}
	}
	if (!open)
		io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
}
void ImRotateStart() {}
ImVec2 ImRotationCenter() { return ImVec2(0, 0); }
void ImRotateEnd(float, ImVec2) {}
