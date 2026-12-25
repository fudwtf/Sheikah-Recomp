#include "core/runtime.h"
#include "game/play.h"
#include "ui.h"
#include "ui_kit.h"
#include "game/world_data.h"
#include "menu.h"

#include <SDL3/SDL_clipboard.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>

namespace kit = sheikah_kit;
extern int g_sheikahFullW, g_sheikahFullH;
bool sheikah_video_memory(float& used, float& budget, float& total);
std::string sheikah_gpu_name();
std::atomic<bool> g_bench_uncap{false};

namespace
{
	struct Route { const char* place; float yaw, pitch; };
	constexpr Route kRoutes[] = {
		{ "Hateno", 90, -8 },
		{ "Kakariko", 180, -8 },
		{ "WhiteZora", 180, -4 },
		{ "Goron", 180, -4 },
		{ "Gerudo", 180, -4 },
		{ "Rito", 180, -4 },
		{ "Cokiri", 0, -6 },
	};
	constexpr int kRouteCount = (int)std::size(kRoutes);

	const WorldPlace* place_of(int route)
	{
		if (const WorldData* world = world_data())
			for (const WorldPlace& p : world->places)
				if (p.id == kRoutes[route].place)
					return &p;
		return nullptr;
	}

	std::string name_of(int route)
	{
		const WorldPlace* p = route < 0 ? nullptr : place_of(route);
		return p ? p->name : "Where I am";
	}

	constexpr int kBands[] = { 120, 60, 30 };
	constexpr int kBandCount = (int)std::size(kBands) + 1;

	struct Stats
	{
		std::string id, name;
		std::vector<float> ms;
		double fps = 0, slow_1 = 0, slow_01 = 0, mean = 0, middle = 0, high_95 = 0, high_99 = 0, least = 0, most = 0, seconds = 0;
		int stutters = 0;
		std::array<int, kBandCount> bands{};
		float vram = 0;

		bool good() const { return !ms.empty(); }
		double share(int band) const { return 100.0 * bands[band] / ms.size(); }

		void work_out()
		{
			if (!good())
				return;
			std::vector<float> up = ms;
			std::sort(up.begin(), up.end());
			const size_t n = up.size();
			std::vector<double> total(n + 1);
			for (size_t i = 0; i < n; i++)
				total[i + 1] = total[i] + up[i];
			const auto rank = [&](int percent) -> double { return up[(n - 1) * percent / 100]; };
			const auto slowest = [&](size_t one_in) {
				const size_t count = (n + one_in - 1) / one_in;
				return 1000 * count / (total[n] - total[n - count]);
			};
			seconds = total[n] / 1000;
			mean = total[n] / n;
			fps = n / seconds;
			slow_1 = slowest(100);
			slow_01 = slowest(1000);
			middle = rank(50);
			high_95 = rank(95);
			high_99 = rank(99);
			least = up.front();
			most = up.back();
			const float jolt = (float)std::max(2 * middle, 1000.0 / 30);
			stutters = (int)(up.end() - std::upper_bound(up.begin(), up.end(), jolt));
			size_t from = 0;
			for (int b = 0; b < kBandCount; b++)
			{
				const size_t to = b + 1 < kBandCount ? std::upper_bound(up.begin(), up.end(), 1000.0f / kBands[b]) - up.begin() : n;
				bands[b] = (int)(to - from);
				from = to;
			}
		}
	};
	struct Result { std::vector<Stats> routes; Stats overall; std::string about; int w = 0, h = 0; bool cut_short = false; };

	enum Phase { Idle, Waiting, Travelling, Settling, Measuring, Returning };
	Phase s_phase = Idle;
	std::vector<int> s_queue;
	size_t s_at = 0;
	double s_since = 0;
	int s_suite = 0, s_route = 0, s_seconds = 1, s_warmup = 1;
	bool s_uncap = true, s_sweep = false, s_run_sweep = false, s_cancel = false;
	PlaySpot s_home;
	float s_home_hour = 0;
	Result s_result, s_base;
	std::string s_note;
	int s_picked = -1;
	Stats s_now;
	std::mutex s_mtx;
	std::vector<float> s_frames;
	std::atomic<bool> s_record{ false };

	constexpr int kSeconds[] = { 5, 10, 15, 20 }, kWarmup[] = { 3, 5, 8 };

	double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
	void go(Phase p) { s_phase = p; s_since = now_s(); }

	std::string about()
	{
		static const char* const up[] = { "FSR 1", "FSR 3", "DLSS", "XeSS" };
		static const char* const quality[] = { "Highest quality", "Quality", "Balanced", "Performance", "Native size", "Highest performance", "Dynamic" };
		static const char* const level[] = { "Low", "Medium", "High", "Ultra", "Extreme" };
		const Settings& s = settings();
		std::string t = "Internal resolution " + std::to_string(s.render_scale) + "%";
		if (s.upscaler > 0 && s.upscaler <= (int)std::size(up))
			t += s.upscaler == 3 && s.upscale_quality == 4 ? std::string(" | DLAA") : std::string(" | ") + up[s.upscaler - 1] + " " + quality[std::clamp(s.upscale_quality, 0, 6)];
		t += " | Shadows " + (std::string)level[std::clamp(s.shadow_res, 0, 4)] + " | Draw distance " + level[std::clamp(s.draw_distance, 0, 4)];
		return t + (g_bench_uncap ? " | Uncapped" : " | Frame rate " + (s.fps_limit ? std::to_string(s.fps_limit) : std::string("no limit")));
	}

	void finish()
	{
		s_result.overall = {};
		s_result.overall.id = "overall";
		s_result.overall.name = "All places";
		for (auto& r : s_result.routes)
		{
			s_result.overall.ms.insert(s_result.overall.ms.end(), r.ms.begin(), r.ms.end());
			s_result.overall.vram = std::max(s_result.overall.vram, r.vram);
		}
		s_result.overall.work_out();
		for (auto& r : s_result.routes)
			logf("benchmark: %s %.1f fps, slowest 1%% %.1f, slowest 0.1%% %.1f, stutters %d", r.id.c_str(), r.fps, r.slow_1, r.slow_01, r.stutters);
		s_picked = -1;
		g_bench_uncap = false;
		go(Idle);
		overlay_notify(s_result.cut_short ? "Speed test stopped" : "Speed test finished. See the Tools page", 5000);
	}

	void begin_route()
	{
		if (s_queue[s_at] < 0)
			return go(Settling);
		if (const WorldPlace* p = place_of(s_queue[s_at]))
			play_travel({ p->name, p->x, p->y, p->z, p->from_air });
		go(Travelling);
	}

	void start(int suite)
	{
		s_queue.clear();
		if (suite == 0)
			for (int i = 0; i < kRouteCount; i++)
				s_queue.push_back(i);
		else if (suite == 1)
			s_queue = { 0, 2, 6 };
		else
			s_queue.push_back(suite == 2 ? s_route : -1);
		std::erase_if(s_queue, [](int route) { return route >= 0 && !place_of(route); });
		if (s_queue.empty())
		{
			overlay_notify("The game's list of places is not ready yet", 4000);
			return;
		}
		s_result = {};
		s_note.clear();
		s_at = 0;
		s_cancel = false;
		s_run_sweep = s_sweep && suite != 3;
		go(Waiting);
	}

	void tick()
	{
		if (s_phase == Idle)
			return;
		const PlayStatus st = play_status();
		const double t = now_s() - s_since;
		if (!st.in_world && s_phase != Travelling && s_phase != Returning)
		{
			s_record = false;
			play_bench_view({});
			s_result.cut_short = true;
			return finish();
		}
		const bool spot = s_queue[s_at] < 0;
		BenchView view;
		if (!spot)
		{
			const Route& r = kRoutes[s_queue[s_at]];
			if (const WorldPlace* p = place_of(s_queue[s_at]))
				view = { true, p->x, p->y, p->z, r.yaw, r.pitch };
		}
		if (s_cancel && s_phase != Returning)
		{
			if (s_phase == Waiting)
				return go(Idle);
			s_record = false;
			s_result.cut_short = true;
			if (spot)
				return finish();
			play_bench_view({});
			play_travel(s_home);
			play_hour(s_home_hour);
			return go(Returning);
		}
		switch (s_phase)
		{
		case Waiting:
			if (g_game_menu || overlay_menu_open())
				return;
			s_home = { "where you were", st.x, st.y, st.z, false };
			s_home_hour = st.hour;
			g_bench_uncap = s_uncap;
			s_result.about = about() + (s_run_sweep ? " | Camera sweep" : "");
			begin_route();
			break;
		case Travelling:
			if (t < 0.5 || st.traveling)
			{
				if (t < 60)
					return;
				s_result.routes.push_back({ kRoutes[s_queue[s_at]].place, name_of(s_queue[s_at]) });
				if (++s_at < s_queue.size())
					return begin_route();
				s_at--;
				play_bench_view({});
				play_travel(s_home);
				return go(Returning);
			}
			play_hour(10);
			play_bench_view(view);
			go(Settling);
			break;
		case Settling:
			if (t < kWarmup[s_warmup])
				return;
			{
				std::lock_guard lk(s_mtx);
				s_frames.clear();
			}
			s_now = {};
			s_now.id = spot ? "here" : kRoutes[s_queue[s_at]].place;
			s_now.name = name_of(s_queue[s_at]);
			s_record = true;
			go(Measuring);
			break;
		case Measuring:
		{
			float used = 0, budget = 0, total = 0;
			if (sheikah_video_memory(used, budget, total))
				s_now.vram = std::max(s_now.vram, used * 1024);
			if (s_run_sweep)
			{
				view.yaw += 25 * std::sin((float)(t / kSeconds[s_seconds] * 6.2831853));
				play_bench_view(view);
			}
			if (t < kSeconds[s_seconds])
				return;
			s_record = false;
			{
				std::lock_guard lk(s_mtx);
				s_now.ms.swap(s_frames);
			}
			s_now.work_out();
			s_result.routes.push_back(s_now);
			s_result.w = g_sheikahFullW;
			s_result.h = g_sheikahFullH;
			if (++s_at < s_queue.size())
				return begin_route();
			s_at--;
			if (spot)
				return finish();
			play_bench_view({});
			play_travel(s_home);
			play_hour(s_home_hour);
			go(Returning);
			break;
		}
		case Returning:
			if ((t > 0.5 && !st.traveling) || t > 60)
				finish();
			break;
		default:
			break;
		}
	}

	std::string line(const char* fmt, auto... a)
	{
		char b[400];
		snprintf(b, sizeof b, fmt, a...);
		return b;
	}

	struct Column { const char* title; std::string (*text)(const Stats&); };
	const Column kColumns[] = {
		{ "FPS", [](const Stats& s) { return line("%.1f", s.fps); } },
		{ "1% Low", [](const Stats& s) { return line("%.1f", s.slow_1); } },
		{ "0.1% Low", [](const Stats& s) { return line("%.1f", s.slow_01); } },
		{ "Mean ms", [](const Stats& s) { return line("%.2f", s.mean); } },
		{ "99% under ms", [](const Stats& s) { return line("%.2f", s.high_99); } },
		{ "Longest ms", [](const Stats& s) { return line("%.1f", s.most); } },
		{ "Stutters", [](const Stats& s) { return std::to_string(s.stutters); } },
	};

	std::string band_text(const Stats& s)
	{
		std::string t = "Frames at 120 FPS or more: " + line("%.1f%%", s.share(0));
		for (int b = 1; b + 1 < kBandCount; b++)
			t += line(", %d to %d: %.1f%%", kBands[b], kBands[b - 1], s.share(b));
		return t + line(", under %d: %.1f%%", kBands[kBandCount - 2], s.share(kBandCount - 1));
	}

	std::string machine()
	{
		return sheikah_gpu_name() + (s_result.w ? ", " + std::to_string(s_result.w) + "x" + std::to_string(s_result.h) : "") + ", " + s_result.about;
	}

	std::string report()
	{
		std::string t = "Sheikah Recomp speed test\n" + machine() + "\n\n| Place |", rule = "|---|";
		for (const Column& c : kColumns)
		{
			t += std::string(" ") + c.title + " |";
			rule += "--:|";
		}
		t += "\n" + rule + "\n";
		auto add = [&](const Stats& s) {
			t += "| " + s.name + " |";
			for (const Column& c : kColumns)
				t += " " + (s.good() ? c.text(s) : std::string("no result")) + " |";
			t += "\n";
		};
		for (const Stats& s : s_result.routes)
			add(s);
		if (!s_result.overall.good())
			return t;
		add(s_result.overall);
		return t + "\n" + band_text(s_result.overall) + "\n";
	}

	std::string save_csv()
	{
		const fs::path folder = g_cfg.user_root / "benchmarks";
		std::error_code ec;
		fs::create_directories(folder, ec);
		const time_t now = time(nullptr);
		char name[48];
		strftime(name, sizeof name, "speed %Y-%m-%d %H-%M-%S.csv", localtime(&now));
		std::ofstream out(folder / name);
		out << "# " << machine() << "\nplace,frames,seconds";
		for (const Column& c : kColumns)
			out << ',' << c.title;
		out << ",Median ms,95% under ms,Shortest ms,120 FPS or more,60 to 120,30 to 60,under 30,Video memory MB\n";
		auto add = [&](const Stats& s) {
			if (!s.good())
				return;
			out << '"' << s.name << "\"," << s.ms.size() << ',' << s.seconds;
			for (const Column& c : kColumns)
				out << ',' << c.text(s);
			out << ',' << s.middle << ',' << s.high_95 << ',' << s.least;
			for (int frames : s.bands)
				out << ',' << frames;
			out << ',' << s.vram << '\n';
		};
		for (const Stats& s : s_result.routes)
			add(s);
		add(s_result.overall);
		out.close();
		return out ? "Saved benchmarks/" + std::string(name) : "The table could not be saved.";
	}

	const Stats* baseline_of(const Stats& r)
	{
		if (r.id == s_base.overall.id && s_base.overall.good())
			return &s_base.overall;
		for (auto& b : s_base.routes)
			if (b.id == r.id && b.good())
				return &b;
		return nullptr;
	}

	void graph(const Stats& run, const Stats* before)
	{
		const float fs = ImGui::GetFontSize(), margin = fs * 2.4f, high = fs * 7, full = ImGui::GetContentRegionAvail().x;
		const ImVec2 corner = ImGui::GetCursorScreenPos();
		const ImRect plot(corner.x + margin, corner.y, corner.x + full, corner.y + high);
		ImDrawList* list = ImGui::GetWindowDrawList();
		ImGui::ItemSize(ImVec2(full, high + fs * 0.6f));
		const float roof = std::clamp(1.15f * (float)std::max(run.high_99, before ? before->high_99 : 0.0), 1000.0f / 45, 120.0f);
		const auto level = [&](float ms) { return ImLerp(plot.Max.y, plot.Min.y, ImSaturate(ms / roof)); };

		list->AddRectFilled(plot.Min, plot.Max, kit::col(kit::text_v(0.04f)));
		for (int fps : kBands)
			if (const float ms = 1000.0f / fps; ms < roof)
			{
				const float y = level(ms);
				for (float x = plot.Min.x; x < plot.Max.x; x += fs * 0.6f)
					list->AddLine(ImVec2(x, y), ImVec2(std::min(x + fs * 0.3f, plot.Max.x), y), kit::col(kit::text_v(0.25f)));
				const std::string text = std::to_string(fps);
				list->AddText(ImVec2(plot.Min.x - ImGui::CalcTextSize(text.c_str()).x - fs * 0.3f, y - fs * 0.5f), kit::col(kit::text_v(0.55f)), text.c_str());
			}

		const auto trace = [&](const Stats& s, auto&& draw) {
			const int steps = std::min((int)(plot.GetWidth() / 3), (int)s.ms.size());
			for (int i = 0; i < steps; i++)
			{
				const auto from = s.ms.begin() + s.ms.size() * i / steps, to = s.ms.begin() + s.ms.size() * (i + 1) / steps;
				const auto [low, top] = std::minmax_element(from, to);
				draw(plot.Min.x + plot.GetWidth() * i / steps, plot.GetWidth() / steps, *low, *top);
			}
		};
		const float jolt = (float)std::max(2 * run.middle, 1000.0 / 30);
		trace(run, [&](float x, float w, float low, float top) {
			list->AddRectFilled(ImVec2(x, level(low)), ImVec2(x + w, plot.Max.y), kit::col(kit::accent_v(0.28f)));
			list->AddRectFilled(ImVec2(x, level(top)), ImVec2(x + w, level(low) + 1), kit::col(top > jolt ? kit::warn_v() : kit::accent_v()));
		});
		if (before)
		{
			ImVec2 last;
			trace(*before, [&](float x, float, float, float top) {
				const ImVec2 next(x, level(top));
				if (x > plot.Min.x)
					list->AddLine(last, next, kit::col(kit::text_v(0.7f)), 1);
				last = next;
			});
		}
		kit::wrapped(band_text(run).c_str(), kit::text_v(0.62f));
	}

	bool act(const char* label, const std::string& value)
	{
		const kit::Row r = kit::row_begin(label, label, true, false, ImGui::GetFontSize() * 11);
		kit::row_value(r, value, kit::accent_v(), true);
		return r.activated;
	}

	void pick(const char* label, const std::vector<std::string>& names, int& at, int def)
	{
		const kit::Row r = kit::row_begin(label, label, true, at != def, ImGui::GetFontSize() * 13);
		if (r.reset)
			at = def;
		kit::row_choice(r, names, at);
	}

	void tick_box(const char* label, bool& on, bool def)
	{
		const kit::Row r = kit::row_begin(label, label, true, on != def, ImGui::GetFontSize() * 6);
		if (r.reset)
			on = def;
		else if (kit::row_toggle(r, on))
			on = !on;
	}
}

void benchmark_frame(float ms)
{
	if (!s_record || ms > 2000)
		return;
	std::lock_guard lk(s_mtx);
	s_frames.push_back(ms);
}

void benchmark_start(int suite)
{
	if (s_phase == Idle && play_status().in_world)
		start(suite);
}

bool benchmark_route(const std::string& name)
{
	const auto plain = [](std::string s) {
		std::erase_if(s, [](unsigned char c) { return !isalnum(c); });
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
		return s;
	};
	const std::string want = plain(name);
	for (int i = 0; !want.empty() && i < kRouteCount; i++)
		if (plain(name_of(i)).starts_with(want))
		{
			if (s_phase == Idle)
			{
				s_route = i;
				benchmark_start(2);
			}
			return true;
		}
	return false;
}

void benchmark_stop()
{
	if (s_phase != Idle)
		s_cancel = true;
}

std::string benchmark_state()
{
	static const char* const names[] = { "idle", "waiting for the pause menu to close", "teleporting", "warming up", "measuring", "restoring position" };
	std::string t = std::string("state\t") + names[s_phase];
	if (s_phase != Idle && s_at < s_queue.size())
		t += fmt::format("\nroute\t{} of {}", s_at + 1, s_queue.size());
	if (s_phase == Idle && !s_result.routes.empty())
		t += fmt::format("\naverage\t{:.1f} fps\nslowest 1%\t{:.1f} fps", s_result.overall.fps, s_result.overall.slow_1);
	return t;
}

void benchmark_overlay(ImFont* font, float fs)
{
	tick();
	if (s_phase <= Waiting)
		return;
	const bool back = s_phase == Returning;
	const std::string head = tr(back ? std::string("Speed test") : line("Speed test  %d / %d   %s", (int)s_at + 1, (int)s_queue.size(), name_of(s_queue[s_at]).c_str()));
	const char* what = tr(s_phase == Travelling ? "Travelling..." : s_phase == Settling ? "Letting it settle..." : back ? "Going back..." : "Counting frames...");
	const double whole = s_phase == Settling ? kWarmup[s_warmup] : s_phase == Measuring ? kSeconds[s_seconds] : 0;
	const ImVec2 size = ImGui::GetIO().DisplaySize, a = font->CalcTextSizeA(fs, FLT_MAX, 0, head.c_str()), b = font->CalcTextSizeA(fs * 0.85f, FLT_MAX, 0, what);
	const float pad = fs * 0.8f, w = std::max({ a.x, b.x, fs * 13 }) + pad * 2, h = a.y + b.y + fs * 0.7f + pad * 2;
	const ImVec2 p0((size.x - w) / 2, fs), p1(p0.x + w, fs + h);
	ImDrawList* dl = ImGui::GetForegroundDrawList();
	dl->AddRectFilled(p0, p1, IM_COL32(10, 16, 20, 225), fs * 0.4f);
	dl->AddText(font, fs, ImVec2(p0.x + pad, p0.y + pad), kit::col(kit::accent_v()), head.c_str());
	dl->AddText(font, fs * 0.85f, ImVec2(p0.x + pad, p0.y + pad + a.y + fs * 0.15f), kit::col(kit::text_v(0.8f)), what);
	if (whole > 0)
	{
		const float y = p1.y - pad, k = (float)std::clamp((now_s() - s_since) / whole, 0.0, 1.0);
		dl->AddRectFilled(ImVec2(p0.x + pad, y), ImVec2(p1.x - pad, y + fs * 0.2f), kit::col(kit::text_v(0.15f)), fs * 0.1f);
		dl->AddRectFilled(ImVec2(p0.x + pad, y), ImVec2(p0.x + pad + (w - pad * 2) * k, y + fs * 0.2f), kit::col(kit::accent_v()), fs * 0.1f);
	}
}

void bench_page_draw()
{
	const bool world = play_status().in_world;
	if (!world && s_result.routes.empty())
		return kit::wrapped("The test needs a loaded save with Link in the world.", kit::text_v(0.7f));
	pick("Locations", { "All", "Quick", "Single", "Current" }, s_suite, 0);
	if (s_suite == 2)
	{
		std::vector<std::string> names;
		for (int i = 0; i < kRouteCount; i++)
			names.push_back(name_of(i));
		pick("Location", names, s_route, 0);
	}
	pick("Duration", { "5 s", "10 s", "15 s", "20 s" }, s_seconds, 1);
	pick("Warm-Up", { "3 s", "5 s", "8 s" }, s_warmup, 1);
	tick_box("Unlimited FPS", s_uncap, true);
	if (s_suite != 3)
		tick_box("Rotate Camera", s_sweep, false);
	if (s_phase == Waiting && g_game_menu)
		kit::wrapped("Close the pause menu and the test begins.", kit::warn_v());
	if (s_phase != Idle)
	{
		if (act("Stop Benchmark", "Stop"))
			s_cancel = true;
	}
	else if (act("Start Benchmark", world ? "Start" : "Load a save first") && world)
	{
		start(s_suite);
		if (!g_game_menu)
			overlay_set_menu(false);
	}
	if (s_result.routes.empty() || s_phase != Idle)
		return;

	kit::section(s_result.cut_short ? "Results so far (stopped)" : "Results");
	const Stats& o = s_result.overall;
	const Stats* ob = baseline_of(o);
	if (o.good())
	{
		const std::pair<const char*, std::string> cards[] = {
			{ "Average FPS", ob ? line("%.1f (%+.1f)", o.fps, o.fps - ob->fps) : line("%.1f", o.fps) }, { "1% Low", ob ? line("%.1f (%+.1f)", o.slow_1, o.slow_1 - ob->slow_1) : line("%.1f", o.slow_1) },
			{ "0.1% Low", ob ? line("%.1f (%+.1f)", o.slow_01, o.slow_01 - ob->slow_01) : line("%.1f", o.slow_01) },
			{ "Stutters", ob ? line("%d (%+d)", o.stutters, o.stutters - ob->stutters) : line("%d", o.stutters) }, { "Peak Video Memory", o.vram > 0 ? line("%.0f MB", o.vram) : "-" } };
		const float fs = ImGui::GetFontSize(), gap = fs * 0.4f, w = (ImGui::GetContentRegionAvail().x - gap * 4) / 5, h = fs * 3;
		const ImVec2 p = ImGui::GetCursorScreenPos();
		ImGui::Dummy(ImVec2(1, h));
		for (int i = 0; i < 5; i++)
		{
			const ImVec2 a(p.x + (w + gap) * i, p.y);
			ImGui::GetWindowDrawList()->AddRectFilled(a, ImVec2(a.x + w, a.y + h), kit::col(kit::text_v(0.06f)), fs * 0.3f);
			ImGui::GetWindowDrawList()->AddText(ImVec2(a.x + gap, a.y + gap * 0.8f), kit::col(kit::text_v(0.6f)), kit::fit(tr(cards[i].first), w - gap * 2).c_str());
			ImGui::GetWindowDrawList()->AddText(ImVec2(a.x + gap, a.y + h - fs * 1.35f), kit::col(kit::accent_v()), kit::fit(cards[i].second, w - gap * 2).c_str());
		}
	}
	kit::wrapped(machine().c_str(), kit::text_v(0.62f));
	if (ImGui::BeginTable("results", 1 + (int)std::size(kColumns), ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp))
	{
		ImGui::TableSetupColumn(tr("Place"), ImGuiTableColumnFlags_WidthStretch, 2.2f);
		for (const Column& c : kColumns)
			ImGui::TableSetupColumn(tr(c.title));
		ImGui::TableHeadersRow();
		auto row = [&](const Stats& r, int i) {
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			if (ImGui::Selectable(tr(r.name.c_str()), s_picked == i, ImGuiSelectableFlags_SpanAllColumns))
				s_picked = i;
			for (const Column& c : kColumns)
			{
				ImGui::TableNextColumn();
				ImGui::TextUnformatted(r.good() ? c.text(r).c_str() : "-");
			}
		};
		for (size_t i = 0; i < s_result.routes.size(); i++)
			row(s_result.routes[i], (int)i);
		if (s_result.routes.size() > 1)
			row(o, -1);
		ImGui::EndTable();
	}
	const Stats& g = s_picked >= 0 && s_picked < (int)s_result.routes.size() ? s_result.routes[s_picked] : o;
	if (g.good())
	{
		const Stats* b = baseline_of(g);
		kit::wrapped((g.name + line(": %.1f to %.1f ms per frame, usually %.2f ms.", g.least, g.most, g.middle) + (b ? " The thin line is the saved run." : "")).c_str(), kit::text_v(0.7f));
		graph(g, b);
	}
	const bool has = !s_base.routes.empty();
	if (act("Compare with a saved run", has ? "Replace it" : "Keep this run"))
	{
		s_base = s_result;
		s_note = "Later runs are now compared with this one.";
	}
	if (has && act("Stop comparing", "Forget it"))
		s_base = {};
	if (act("Results as text", "Copy"))
	{
		SDL_SetClipboardText(report().c_str());
		s_note = "Copied.";
	}
	if (act("Results as a table (CSV)", "Save"))
		s_note = save_csv();
	if (!s_note.empty())
		kit::wrapped(s_note.c_str(), kit::text_v(0.7f));
}
