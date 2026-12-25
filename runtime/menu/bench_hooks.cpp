#include "Cafe/HW/Latte/Core/Latte.h"
#include "Cafe/HW/Latte/Core/LattePerformanceMonitor.h"
#include "Cafe/HW/Latte/Renderer/Renderer.h"

#include "bench.h"
#include "core/bridge.h"
#include "ui.h"
#include "dirty.h"

#include <SDL3/SDL_surface.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <cmath>
#include <optional>
#include <vector>

namespace
{
	using Clock = std::chrono::steady_clock;

	enum class State { Off, Title, Loading, Settle, Measure, Shot, Done };

	struct Bench
	{
		std::atomic<State> state{ State::Off };
		double settle = 6, seconds = 12;
		uint32_t min_draws = 600;
		Clock::time_point since{}, last{};
		int busy_frames = 0, quiet_frames = 0;
		uint64_t draws = 0, fast_draws = 0;
		std::vector<float> ms;
		std::vector<ThreadCpu> cpu;
		std::atomic<bool> shot_saved{ false };
	};
	Bench s_bench;
	const Clock::time_point s_start = Clock::now();

	double since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

	void enter(State s)
	{
		s_bench.state = s;
		s_bench.since = Clock::now();
	}

	bool enabled()
	{
		static const bool on = [] {
			const char* spec = getenv("SHEIKAH_BENCH");
			if (!spec)
				return false;
			sscanf(spec, "%lf,%lf,%u", &s_bench.settle, &s_bench.seconds, &s_bench.min_draws);
			enter(State::Title);
			return true;
		}();
		return on;
	}

	void request_shot()
	{
		g_renderer->RequestScreenshot([](const std::vector<uint8>& rgb, int w, int h, bool) -> std::optional<std::string> {
			SDL_Surface* s = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGB24, (void*)rgb.data(), w * 3);
			if (s)
				SDL_SavePNG(s, "bench.png");
			SDL_DestroySurface(s);
			s_bench.shot_saved = true;
			return std::nullopt;
		});
	}

	void report()
	{
		std::vector<float> ms = s_bench.ms;
		if (ms.size() < 2)
		{
			logf("bench: no frames");
			return;
		}
		double total = 0;
		for (float v : ms)
			total += v;
		const double avg = total / ms.size();
		std::sort(ms.begin(), ms.end());
		auto pct = [&](double p) { return ms[std::min(ms.size() - 1, (size_t)(p * ms.size()))]; };
		logf("bench: fps %.1f avg %.3f p50 %.3f p99 %.3f max %.3f frames %zu draws %.0f fast %.0f", 1000.0 / avg, avg,
			pct(0.50), pct(0.99), ms.back(), ms.size(), (double)s_bench.draws / ms.size(), (double)s_bench.fast_draws / ms.size());
		std::vector<ThreadCpu> now = thread_cpu_list();
		std::vector<std::pair<double, std::string>> rows;
		for (auto& t : now)
		{
			double used = t.seconds;
			for (auto& p : s_bench.cpu)
				if (p.tid == t.tid)
					used -= p.seconds;
			rows.emplace_back(used * 1000.0 / ms.size(), t.name);
		}
		std::sort(rows.rbegin(), rows.rend());
		std::string line;
		for (auto& [v, name] : rows)
		{
			if (v < avg * 0.01)
				break;
			char b[96];
			snprintf(b, sizeof b, "%s%s=%.3f", line.empty() ? "" : " | ", name.c_str(), v);
			line += b;
		}
		logf("bench: cpu ms per frame: %s", line.c_str());
		const auto& d = dirty::stats;
		const double n = (double)ms.size();
		logf("bench: gpu cache per frame: hashed %.0f KB, drained %.0f KB, uploads %.1f (%.0f KB), passes %.1f, index hit %.0f miss %.1f (%.0f KB), textures skipped %.0f hashed %.1f reloaded %.2f",
			d.pages_hashed / n, d.drained_pages / n, d.uploads / n, d.upload_bytes / 1024.0 / n, d.passes / n,
			d.index_hits / n, d.index_misses / n, d.index_bytes / 1024.0 / n, d.textures_skipped / n, d.textures_hashed / n, d.textures_reloaded / n);
		logf("bench: gpu cache uploads per frame: pages %.1f streamout-page %.1f create %.1f, copies streamout %.1f node %.1f, flushes %.1f, streamout direct %.1f barriers %.1f", d.up_pages / n, d.up_streamout / n, d.up_create / n, d.copies_streamout / n, d.copies_node / n, d.upload_flushes / n, d.streamout_direct / n, d.streamout_barriers / n);
		if (dirty::verify)
			logf("bench: stale in total: buffer pages %llu, indices %llu, textures %llu", (unsigned long long)d.buffer_stale,
				(unsigned long long)d.index_stale, (unsigned long long)d.textures_stale);
		if (FILE* f = fopen("frames.csv", "w"))
		{
			for (float v : s_bench.ms)
				fprintf(f, "%.4f\n", v);
			fclose(f);
		}
	}
}

namespace
{
	std::mutex s_late_mutex;
	LateStats s_late{};
	std::atomic<uint64_t> s_hidden{ 0 };
}

void sheikah_late_hidden() { s_hidden.fetch_add(1, std::memory_order_relaxed); }

void sheikah_late_miss(bool waits, bool shaders_ready)
{
	std::lock_guard lk(s_late_mutex);
	s_late.missed++;
	s_late.waited += waits;
	s_late.no_shader += !shaders_ready;
}

void sheikah_late_ready(double build, double wait)
{
	std::lock_guard lk(s_late_mutex);
	s_late.built++;
	s_late.build_ms += build;
	s_late.wait_ms += wait;
	s_late.longest_ms = std::max(s_late.longest_ms, wait);
}

LateStats late_take()
{
	std::lock_guard lk(s_late_mutex);
	LateStats out = s_late;
	out.hidden = s_hidden.exchange(0);
	s_late = {};
	return out;
}

void latte_grab(const std::string& path)
{
	g_renderer->RequestScreenshot([path](const std::vector<uint8>& rgb, int w, int h, bool) -> std::optional<std::string> {
		SDL_Surface* s = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGB24, (void*)rgb.data(), w * 3);
		if (s)
			SDL_SavePNG(s, path.c_str());
		SDL_DestroySurface(s);
		return std::nullopt;
	});
}

void bench_burst()
{
	static double at = 0;
	static int every = 1, skipped = 0;
	static int left = [] {
		int n = 0;
		if (const char* e = getenv("SHEIKAH_BURST"))
			sscanf(e, "%lf,%d,%d", &at, &n, &every);
		return n;
	}();
	static int index = 0;
	if (left <= 0 || since(s_start) < at || ++skipped < every)
		return;
	left--;
	skipped = 0;
	const int i = index++;
	g_renderer->RequestScreenshot([i](const std::vector<uint8>& rgb, int w, int h, bool) -> std::optional<std::string> {
		const int cw = getenv("SHEIKAH_BURST_FULL") ? w : w / 4, ch = cw == w ? h : h * 2 / 5;
		SDL_Surface* s = SDL_CreateSurfaceFrom(cw, ch, SDL_PIXELFORMAT_RGB24, (void*)(rgb.data() + ((size_t)(h - ch) * w + (w - cw)) * 3), w * 3);
		char name[32];
		snprintf(name, sizeof name, "burst%03d.bmp", i);
		if (s)
			SDL_SaveBMP(s, name);
		SDL_DestroySurface(s);
		return std::nullopt;
	});
}

void bench_note_save(const std::string& rel, bool ok)
{
	if (enabled() && ok && s_bench.state == State::Title && rel.find("game_data.sav") != std::string::npos)
		enter(State::Loading);
}

namespace
{
	void play(double t, uint32_t& hold, float& lx, float& ly, float& rx)
	{
		constexpr uint32_t B = 0x4000, X = 0x2000, Y = 0x1000, ZL = 0x80, ZR = 0x40, Right = 0x400, Plus = 0x8;
		const double c = std::fmod(t, 16.0);
		auto in = [&](double a, double b) { return c >= a && c < b; };
		auto tap = [&](double a, uint32_t button) { if (in(a, a + 0.15)) hold |= button; };
		if (in(0, 9) || in(13.8, 16))
		{
			lx = (float)std::sin(t * 0.7);
			ly = 1.0f;
		}
		if (in(0, 4))
			hold |= B;
		for (double a : { 2.0, 4.3, 14.5 })
			tap(a, X);
		for (double a : { 5.2, 5.6, 6.0, 6.4 })
			tap(a, Y);
		if (in(7, 9))
			hold |= ZL;
		tap(7.8, X);
		if (in(9.2, 10.4))
			hold |= ZR;
		tap(11.0, Plus);
		tap(11.9, Right);
		tap(12.4, Right);
		tap(13.0, B);
		if (in(14, 16))
			rx = 0.7f;
	}
}

void bench_pad(uint32_t& hold, float& lx, float& ly, float& rx, float& ry)
{
	if (!enabled())
		return;
	const State s = s_bench.state;
	const double t = since(s_bench.since);
	if (s == State::Title && boot_loading_done())
	{
		static const auto title = Clock::now();
		const double c = std::fmod(since(title), 14.0);
		if (std::fmod(c, 0.7) < 0.15)
			hold |= c < 3.5 ? 0x4000 : 0x8000;
	}
	static const auto turn = [] {
		std::array<float, 4> v{};
		if (const char* e = getenv("SHEIKAH_BENCH_TURN"))
			sscanf(e, "%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3]);
		return v;
	}();
	static const bool playing = getenv("SHEIKAH_BENCH_PLAY") != nullptr;
	if (playing && s == State::Measure)
		play(t, hold, lx, ly, rx);
	if (s == State::Settle)
	{
		if (t >= 3.0 && t < 3.0 + turn[1])
			rx = turn[0];
		else if (t >= 3.2 + turn[1] && t < 3.2 + turn[1] + turn[3])
			ry = turn[2];
	}
}

void bench_present()
{
	if (!enabled())
		return;
	Bench& b = s_bench;
	const auto now = Clock::now();
	const float ms = (float)(std::chrono::duration<double>(now - b.last).count() * 1000.0);
	b.last = now;
	const auto& cycle = performanceMonitor.cycle[performanceMonitor.cycleIndex];
	const uint32_t draws = cycle.drawCallCounter, fast = cycle.fastDrawCallCounter;
	static uint32_t prev_draws = 0, prev_fast = 0;
	const uint32_t frame_draws = draws >= prev_draws ? draws - prev_draws : draws;
	const uint32_t frame_fast = fast >= prev_fast ? fast - prev_fast : fast;
	prev_draws = draws;
	prev_fast = fast;
	switch (b.state.load())
	{
	case State::Loading:
		if (static double told = 0; getenv("SHEIKAH_BENCH_TRACE") && since(s_start) - told > 0.25)
		{
			told = since(s_start);
			logf("bench: %.2f s draws %u", told, frame_draws);
		}
		b.quiet_frames += frame_draws < b.min_draws;
		b.busy_frames = frame_draws >= b.min_draws ? b.busy_frames + 1 : 0;
		if (b.busy_frames >= 60 && b.quiet_frames >= 10)
		{
			logf("bench: world visible after %.1f s", since(s_start));
			enter(State::Settle);
		}
		break;
	case State::Settle:
		if (since(b.since) >= b.settle)
		{
			b.cpu = thread_cpu_list();
			b.ms.reserve(65536);
			dirty::stats = {};
			profile_window(true);
			enter(State::Measure);
		}
		break;
	case State::Measure:
		b.ms.push_back(ms);
		b.draws += frame_draws;
		b.fast_draws += frame_fast;
		if (since(b.since) >= b.seconds)
		{
			profile_window(false);
			report();
			request_shot();
			enter(State::Shot);
		}
		break;
	case State::Shot:
		if (b.shot_saved || since(b.since) > 5)
		{
			enter(State::Done);
			platform_request_quit();
		}
		break;
	default:
		break;
	}
	if (b.state != State::Done && since(s_start) > (b.state == State::Title ? 60 : 130 + b.settle + b.seconds))
	{
		logf("bench: gave up in state %d, %u draws in the last frame", (int)b.state.load(), frame_draws);
		b.state = State::Done;
		platform_request_quit();
	}
}
