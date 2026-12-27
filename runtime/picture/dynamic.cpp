#include "Cafe/HW/Latte/Core/LatteTexture.h"
#include "dynamic.h"
#include "scene.h"
#include "menu/ui.h"
#include "core/bridge.h"
#include "game/play.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <optional>
#include <unordered_set>

bool sheikah_menu_open();
bool platform_window_shown();
void menu_preset(Settings& s, int level);
extern std::atomic<bool> g_play_live;
extern int g_sheikahFullW, g_sheikahFullH;
bool sheikah_keep_picture(LatteTexture* tex);
void sheikah_rt_forget_scene();
void sheikah_taa_forget_scene();
void scene_world_back();

namespace
{
	using Clock = std::chrono::steady_clock;
	double seconds_since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

	constexpr std::array kHeights = { 1.0, 0.88, 0.77, 0.67, 0.58, 0.5, 0.42, 0.36, 0.3333 };
	constexpr int kLast = (int)kHeights.size() - 1;

	bool watching_the_world()
	{
		return play_status().in_world && boot_seconds_since_done() > 3 && !(g_cutscene || g_game_menu || g_map_framed || sheikah_menu_open());
	}

	class Average
	{
	  public:
		void clear() { m_frames = 0, m_total = 0; }
		std::optional<double> add(double rate, double wanted_seconds)
		{
			if (!m_frames++)
				m_start = Clock::now();
			m_total += rate;
			if (m_frames < 30 || seconds_since(m_start) < wanted_seconds)
				return std::nullopt;
			const double mean = m_total / m_frames;
			clear();
			return mean;
		}

	  private:
		int m_frames = 0;
		double m_total = 0;
		Clock::time_point m_start{};
	};

	class Governor
	{
	  public:
		int step() const { return m_step; }
		double share() const { return kHeights[m_step]; }
		void force(int step) { m_step = std::clamp(step, 0, smallest()); }
		void resized() { m_resized = Clock::now(), m_average.clear(); }
		void pause() { m_average.clear(); }
		void restart() { *this = Governor(); }

		void frame(double rate, double target)
		{
			if (target <= 0 || seconds_since(m_resized) < 2)
				return;
			const std::optional<double> mean = m_average.add(rate, 0.8);
			if (!mean || *mean <= 0)
				return;
			const double cost = 1000 / *mean, room = 1000 / target;
			const bool slow = cost > room * 1.07;
			if (slow)
				m_seen[m_step] = { cost, Clock::now() };
			else
				m_seen[m_step].cost = 0;
			const int next = std::min(slow ? when_slow(cost, room) : when_fast(), smallest());
			if (next == m_step)
				return;
			logf("dynamic: %.0f FPS, target %.0f, height %.0f%% to %.0f%%", *mean, target, share() * 100, kHeights[next] * 100);
			m_grown_from = next < m_step && !m_processor ? m_step : -1;
			m_changed = Clock::now();
			m_step = next;
		}

	  private:
		struct Seen
		{
			double cost = 0;
			Clock::time_point when{};
		};
		struct Cost
		{
			double fixed, per_pixel;
			double at(int step) const { return fixed + per_pixel * kHeights[step] * kHeights[step]; }
		};

		static int smallest()
		{
			const double floor = 100.0 / 3 / (settings().upscaler == 1 ? std::min(settings().render_scale, 100) : 100);
			int last = kLast;
			while (last > 0 && kHeights[last] < floor - 1e-3)
				last--;
			return last;
		}

		std::pair<Cost, bool> cost_from(double cost) const
		{
			const double here = kHeights[m_step] * kHeights[m_step];
			int other = -1;
			for (int i = 0; i <= kLast; i++)
				if (i != m_step && m_seen[i].cost > 0 && seconds_since(m_seen[i].when) < 40 && (other < 0 || std::abs(i - m_step) > std::abs(other - m_step)))
					other = i;
			if (other < 0)
				return { { cost * 0.4, cost * 0.6 / here }, false };
			const double there = kHeights[other] * kHeights[other], slope = std::max(0.0, (cost - m_seen[other].cost) / (here - there));
			return { { std::max(0.0, cost - slope * here), std::min(slope, cost / here) }, true };
		}

		int when_slow(double cost, double room)
		{
			if (m_grown_from >= 0 && seconds_since(m_changed) < 6)
			{
				m_patience = std::min(m_patience * 2, 120.0);
				return m_grown_from;
			}
			if (m_processor)
			{
				if (seconds_since(m_changed) < 45 && cost < m_processor_cost * 1.25)
					return m_step;
				m_processor = false;
				m_seen = {};
			}
			const auto [model, measured] = cost_from(cost);
			if (measured && cost - model.at(smallest()) < cost * 0.05)
			{
				if (++m_doubts < 3)
					return m_step;
				logf("dynamic: fewer pixels do not help here, the processor sets the pace");
				m_processor = true;
				m_processor_cost = cost;
				m_changed = Clock::now();
				return 0;
			}
			m_doubts = 0;
			int next = m_step;
			while (next < smallest() && model.at(next) > room)
				next++;
			return next;
		}

		int when_fast()
		{
			if (m_grown_from >= 0 && seconds_since(m_changed) >= 6)
				m_patience = 4, m_grown_from = -1;
			return m_step > 0 && seconds_since(m_changed) >= m_patience ? m_step - 1 : m_step;
		}

		int m_step = 0, m_grown_from = -1, m_doubts = 0;
		double m_patience = 4, m_processor_cost = 0;
		bool m_processor = false;
		std::array<Seen, kHeights.size()> m_seen{};
		Average m_average;
		Clock::time_point m_resized{}, m_changed{};
	};

	class GeneratedFrames
	{
	  public:
		bool off() const { return m_verdict == Verdict::Off; }
		bool useless() const { return m_verdict == Verdict::Useless; }

		void frame(double rate, double made, bool on, bool dynamic)
		{
			if (m_verdict != Verdict::Open)
				return;
			const bool wanted = settings().frame_gen != 0;
			if (rate <= 0 || on != wanted || on != m_on || !watching_the_world())
			{
				m_on = on;
				m_average.clear();
				return;
			}
			const std::optional<double> mean = m_average.add(on ? rate + made : rate, 2);
			if (!mean)
				return;
			if (!on)
				m_without = *mean;
			else if (m_without > 0 && *mean < m_without * 1.12)
			{
				m_verdict = dynamic ? Verdict::Off : Verdict::Useless;
				logf("dynamic: %.0f FPS with generated frames, %.0f without%s", *mean, m_without, dynamic ? ", turned off" : "");
			}
		}

	  private:
		enum class Verdict { Open, Off, Useless } m_verdict = Verdict::Open;
		bool m_on = false;
		double m_without = 0;
		Average m_average;
	};

	class SlowNotice
	{
	  public:
		void frame(double rate, double made)
		{
			const auto now = Clock::now();
			const double passed = std::min(std::chrono::duration<double>(now - std::exchange(m_last, now)).count(), 0.25);
			if (m_told || rate <= 0)
				return;
			if (rate >= too_slow(rate, made))
			{
				m_slow = std::max(0.0, m_slow - passed * 2);
				return;
			}
			if (!g_play_live || g_bench_uncap || !platform_window_shown() || !watching_the_world() || (m_slow += passed) < 30)
				return;
			m_slow = 0;
			const char* const help = what_helps();
			if (!help)
				return;
			m_told = true;
			logf("slow: %.0f FPS for a while, the player is told what helps", rate);
			overlay_notify(help, 12000);
		}

	  private:
		static double too_slow(double rate, double made)
		{
			const double limit = g_hold_30fps ? 30 : scene_target_fps() * rate / (rate + std::max(0.0, made));
			return std::min(23.0, limit * 0.8);
		}

		static const char* what_helps()
		{
			const Settings now = settings();
			if (now.rt)
				return "The frame rate is low. F1, Ray Tracing: Off raises it.";
			Settings low = now;
			menu_preset(low, 0);
			const bool pixels = now.upscaler ? now.upscale_quality != 3 && now.upscale_quality < 5 : now.render_scale > low.render_scale;
			if (pixels || now.draw_distance > low.draw_distance || now.shadow_res > low.shadow_res || now.anti_aliasing > low.anti_aliasing || now.light_shafts || now.ambient_occlusion)
				return "The frame rate is low. F1, Graphics Preset: Low raises it.";
			return nullptr;
		}

		double m_slow = 0;
		bool m_told = false;
		Clock::time_point m_last{};
	};

	Governor s_governor;
	GeneratedFrames s_generated;
	SlowNotice s_slow_notice;

	SceneSize made_as(const LatteTexture* t)
	{
		SceneSize z = scene_texture(t->width, t->height, t->depth, (uint32)t->format, (int)t->tileMode);
		z.anisotropy = t->isUpdatedOnGPU ? 0 : std::max(z.anisotropy, 0);
		return z;
	}

	bool finished_picture(const LatteTexture* t) { return t->width == 1280 && t->height == 720 && (uint32)t->format == 0x19; }

	constexpr size_t kFrames = 8;
	std::array<uint64, kFrames> s_events{};
	size_t s_event = 0;

	bool drawn_lately(const LatteTexture* t, size_t frames = kFrames) { return !t->sliceMipInfo || t->sliceMipInfo[0].lastDynamicUpdate >= s_events[(s_event + kFrames - frames) % kFrames]; }

	void remake_scene(bool resized, bool drawing = false)
	{
		const auto t0 = Clock::now();
		std::vector<std::pair<LatteTexture*, SceneSize>> before;
		for (LatteTexture* t : LatteTexture::GetAllTextures())
			if (t)
				before.push_back({ t, made_as(t) });
		const int full_w = g_sheikahFullW, full_h = g_sheikahFullH;
		const size_t shaders = scene_apply();
		const bool full = full_w != g_sheikahFullW || full_h != g_sheikahFullH;
		std::unordered_set<LatteTexture*> stale;
		for (auto& [t, was] : before)
			if (made_as(t) != was || (full && finished_picture(t)))
				stale.insert(t);
		if (resized || !stale.empty())
		{
			sheikah_rt_forget_scene();
			sheikah_taa_forget_scene();
		}
		int textures = 0, kept = 0;
		const auto& all = LatteTexture::GetAllTextures();
		for (size_t i = 0; i < all.size() && !stale.empty(); i++)
		{
			LatteTexture* const t = all[i];
			if (!t || !stale.erase(t))
				continue;
			textures++;
			if ((!drawn_lately(t) || (drawing && drawn_lately(t, 1))) && sheikah_keep_picture(t))
				kept++;
			else
				LatteTexture_Delete(t);
		}
		int w = 0, h = 0;
		scene_next_size(w, h);
		logf("scene: world at %dx%d, %zu shaders and %d pictures made again, %d kept, %.1f ms", w, h, shaders, textures, kept, seconds_since(t0) * 1000);
	}

	bool size_changed()
	{
		static int doneW = 0, doneH = 0, doneStep = -1;
		if (doneStep == s_governor.step())
			return false;
		const bool first = std::exchange(doneStep, s_governor.step()) < 0;
		int w = 0, h = 0;
		if (!scene_next_size(w, h) || (w == doneW && h == doneH))
			return false;
		doneW = w;
		doneH = h;
		return !first || s_governor.step();
	}
}

bool sheikah_dynamic_started() { return true; }
bool sheikah_dynamic_active() { return settings().upscaler && settings().upscale_quality == 6; }
double sheikah_dynamic_factor() { return 1 / s_governor.share(); }
double sheikah_dynamic_target() { return scene_target_fps(); }
bool sheikah_dynamic_frames_off() { return sheikah_dynamic_active() && s_generated.off(); }
bool sheikah_dynamic_frames_useless() { return s_generated.useless(); }

bool sheikah_world_starts(uint32 size, uint32 format)
{
	constexpr uint32 kSurface = 0x7;
	const uint32 width = ((size & 0x3FF) + 1) * 8, height = (((size >> 10) & 0xFFFFF) + 1) * 64 / width;
	return scene_whole() && format == kSurface && width == 1280 && height >= 720 && height < 768;
}

void sheikah_world_back()
{
	scene_world_back();
	if (settings().upscale_quality == 4)
		return;
	if (sheikah_dynamic_active())
		s_governor.resized();
	remake_scene(true, true);
}

void sheikah_dynamic_present(double fps, double made)
{
	static bool was_active = false;
	static const char* const forced = getenv("SHEIKAH_DYNAMIC_STEP");
	const bool active = sheikah_dynamic_active(), generated = made > 1;
	s_generated.frame(fps, made, generated, active);
	s_slow_notice.frame(fps, made);
	s_events[s_event++ % s_events.size()] = LatteTexture_getNextUpdateEventCounter();
	if (std::exchange(was_active, active) && !active)
		s_governor.restart();
	const bool due = scene_due();
	if (!active)
	{
		if (due)
			remake_scene(true);
		return;
	}
	if (forced)
		s_governor.force(atoi(forced));
	else if (fps > 0 && watching_the_world())
		s_governor.frame(generated ? fps + made : fps, sheikah_dynamic_target());
	else
		s_governor.pause();
	if (const bool resized = size_changed(); resized || due)
	{
		s_governor.resized();
		remake_scene(resized);
	}
}
