#define IMGUI_DEFINE_MATH_OPERATORS

#include "config/ActiveSettings.h"
#include "util/helpers/helpers.h"
#include "WindowSystem.h"

#include <SDL3/SDL_cpuinfo.h>
#include <SDL3/SDL_dialog.h>
#include <SDL3/SDL_misc.h>
#include <SDL3/SDL_video.h>

#include "game/play.h"
#include "core/bridge.h"
#include "ui.h"
#include "os/os.h"
#include "ui_kit.h"
#include "game/world_data.h"
#include "menu.h"
#include "picture/dynamic.h"

int sheikah_hdr_state();
std::vector<std::pair<std::string, std::string>> sheikah_luts();
#include "sound/audio.h"
#include "picture/vendor.h"
#include "picture/latency.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>
#include <utility>

namespace kit = sheikah_kit;

void boot_dismiss();
bool scene_memory_changed();

namespace
{
	using Clock = std::chrono::steady_clock;

	enum Page { Graphics, Audio, Controls, Gameplay, Cheats, Saves, Mods, Tools, PageCount };
	const char* const kPageNames[PageCount] = { "Graphics", "Audio", "Controls", "Game", "Cheats", "Saves", "Mods", "Tools" };
	static_assert(Tools == kMenuTools);
	const std::vector<std::string> kLevels = { "Low", "Medium (Default)", "High", "Ultra", "Extreme" };

	enum Kind { Toggle, Choice, Range, Text, Action, Info };
	enum : uint32_t { kGpu = 4, kCpu = 8, kCheat = 16 };

	struct Option
	{
		std::string id;
		Page page = Gameplay;
		std::string section, label, help;
		Kind kind = Toggle;
		uint32_t flags = 0;
		std::vector<std::string> names;
		std::function<void(std::vector<std::string>&)> refresh;
		std::function<float(const Settings&)> get;
		std::function<void(Settings&, float)> set;
		float lo = 0, hi = 1, step = 1;
		std::string fmt;
		std::string Settings::* text = nullptr;
		std::function<void()> action;
		std::function<std::string()> status;
		std::function<bool()> visible, enabled;
		std::function<bool(int)> offered;
	};

	std::vector<Option> s_options;
	int s_page = Graphics, s_page_request = -1;
	std::vector<std::string> s_sections, s_sections_next;
	std::string s_section_now, s_jump, s_jumped;
	bool s_by_keys = false;
	bool s_dirty = false, s_focus_first = false, s_focus_search = false, s_open_keys = false;
	bool s_popup_before = false, s_active_before = false;
	Clock::time_point s_dirty_since{};
	char s_search[64] = {};
	bool s_ask_quit = false;
	std::filesystem::path s_picture_next;
	bool s_picture_low = false;

	std::string play_time(int seconds)
	{
		return seconds < 0 ? std::string() : fmt::format("{} h {:02} min", seconds / 3600, seconds % 3600 / 60);
	}
	const Option* s_help = nullptr;
	const Option* s_help_next = nullptr;
	float s_anim = 0, s_scale = 1;
	int s_capture_btn = -1, s_capture_slot = 0;

	std::mutex s_status_mtx;
	std::string s_save_status, s_steam_status, s_report_status;

	const Settings& defaults()
	{
		static const Settings d = [] { Settings s; s.reset_input_defaults(); return s; }();
		return d;
	}

	void mark_dirty()
	{
		if (!s_dirty)
			s_dirty_since = Clock::now();
		s_dirty = true;
	}

	void set_status(std::string& where, const std::string& text)
	{
		std::lock_guard lk(s_status_mtx);
		where = text;
	}

	std::string get_status(const std::string& where, const char* fallback)
	{
		std::lock_guard lk(s_status_mtx);
		return where.empty() ? fallback : where;
	}

	void open_file(const std::filesystem::path& p)
	{
		SDL_OpenURL(os::file_url(p).c_str());
	}

	void open_folder(const std::filesystem::path& p)
	{
		std::error_code ec;
		std::filesystem::create_directories(p, ec);
		SDL_OpenURL(os::file_url(p).c_str());
	}

	void SDLCALL import_picked(void*, const char* const* files, int)
	{
		if (files && files[0])
			set_status(s_save_status, saves_stage_import(_utf8ToPath(files[0])));
	}

	void SDLCALL save_dir_picked(void*, const char* const* files, int)
	{
		if (files && files[0])
			set_status(s_save_status, saves_change_folder(_utf8ToPath(files[0])));
	}

	void SDLCALL export_picked(void*, const char* const* files, int)
	{
		if (files && files[0])
			set_status(s_save_status, saves_export(_utf8ToPath(files[0])));
	}

	void SDLCALL mod_picked(void*, const char* const* files, int)
	{
		if (files && files[0])
			mods_add(_utf8ToPath(files[0]));
	}

	void pick_mod_file()
	{
		static std::string mods, all;
		static SDL_DialogFileFilter filters[2];
		mods = tr("Mods");
		all = tr("All files");
		filters[0] = { mods.c_str(), "zip;7z;rar;bnp" };
		filters[1] = { all.c_str(), "*" };
		SDL_ShowOpenFileDialog(mod_picked, nullptr, nullptr, filters, (int)std::size(filters), nullptr, false);
	}

	struct Preset { const char* name; int dd, shadow, bloom, af, aa, upscaler, scale; bool dof, lens, extras; int quality = 1; };
	const Preset kPresets[] = {
		{ "Low", 0, 0, 0, 0, 1, 1, 50, false, false, false, 6 },
		{ "Medium", 1, 1, 100, 1, 1, 0, 100, true, true, true },
		{ "High", 2, 2, 100, 3, 2, 0, 125, true, true, true },
		{ "Ultra", 3, 3, 100, 4, 3, 0, 125, true, true, true },
		{ "Extreme", 4, 4, 100, 4, 3, 0, 150, true, true, true },
		{ "Handheld", 1, 1, 100, 1, 1, 1, 100, true, true, true, 0 },
	};
	constexpr int kPresetCount = (int)std::size(kPresets);

	bool is_dlaa(const Settings& s) { return s.upscaler == 3 && s.upscale_quality == 4; }

	bool preset_offered(int i) { return i != kPresetCount - 1 || platform_handheld(); }

	int current_preset(const Settings& s)
	{
		for (int i = 0; i < kPresetCount; i++)
		{
			const Preset& p = kPresets[i];
			const bool dlss = !p.upscaler && s.upscaler == 3 && s.anti_aliasing == 3;
			const bool size = s.anti_aliasing == p.aa && s.upscaler == p.upscaler && (!p.upscaler || s.upscale_quality == p.quality) && s.render_scale == p.scale;
			if (s.legacy_res < 0 && s.draw_distance == p.dd && s.shadow_res == p.shadow && s.bloom == p.bloom && s.anisotropy == p.af && (size || dlss) && s.depth_of_field == p.dof && s.lens_flare == p.lens &&
				s.light_shafts == p.extras && s.ambient_occlusion == p.extras && s.local_lights == p.extras && s.tone_mapper)
				return i;
		}
		return kPresetCount;
	}

	void apply_preset(Settings& s, int i)
	{
		if (i < 0 || i >= kPresetCount || !preset_offered(i))
			return;
		const Preset& p = kPresets[i];
		s.legacy_res = -1;
		s.draw_distance = p.dd;
		s.grass_distance = 0;
		s.shadow_res = p.shadow;
		s.bloom = p.bloom;
		s.anisotropy = p.af;
		s.anti_aliasing = p.aa;
		s.upscaler = p.upscaler;
		if (p.upscaler)
			s.upscale_quality = p.quality;
		s.render_scale = p.scale;
		s.depth_of_field = p.dof;
		s.lens_flare = p.lens;
		s.async_shaders = true;
		s.light_shafts = s.ambient_occlusion = s.local_lights = p.extras;
		s.tone_mapper = true;
		if (i == 0)
			s.sharpening = 80;
		if (i == kPresetCount - 1)
		{
			s.sharpening = 70;
			s.tex_sharpness = 1;
		}
	}

	struct ColorPreset { const char* name; int exposure, contrast, saturation, temperature, tint; };
	const ColorPreset kColors[] = { { "Neutral", 0, 0, 0, 0, 0 }, { "Sunset", -1, 10, 0, 25, 10 }, { "Moonlight", 0, 10, -5, -25, 0 }, { "Vibrant", 0, 15, 15, 0, 0 },
		{ "Film", -1, 35, -10, 5, -5 }, { "Faded", 1, -15, -15, 5, 0 } };

	int Settings::* const kLookFields[] = { &Settings::hdr_tonemapper, &Settings::hdr_exposure, &Settings::hdr_highlights, &Settings::hdr_shadows, &Settings::hdr_contrast,
		&Settings::hdr_saturation, &Settings::hdr_highlight_saturation, &Settings::hdr_flare, &Settings::hdr_hue, &Settings::hdr_blowout, &Settings::hdr_sdr_blend,
		&Settings::hdr_vanilla_saturation, &Settings::hdr_bloom, &Settings::hdr_gamut, &Settings::hdr_gamma };
	int s_look_slot = 1;

	std::string look_text(const Settings& s)
	{
		std::string t;
		for (auto f : kLookFields)
			t += (t.empty() ? "" : ",") + std::to_string(s.*f);
		return t;
	}

	void look_apply(Settings& s, const std::string& text)
	{
		size_t at = 0;
		for (auto f : kLookFields)
		{
			s.*f = at < text.size() ? atoi(text.c_str() + at) : defaults().*f;
			const size_t comma = at < text.size() ? text.find(',', at) : std::string::npos;
			at = comma == std::string::npos ? text.size() : comma + 1;
		}
	}

	std::string look_slot(const Settings& s, int slot) { return s.hdr_look[slot - 1].empty() ? look_text(defaults()) : s.hdr_look[slot - 1]; }

	std::string look_off()
	{
		Settings s;
		s.hdr_tonemapper = 0;
		s.hdr_hue = s.hdr_blowout = 0;
		return look_text(s);
	}

	int look_current(const Settings& s)
	{
		const std::string now = look_text(s);
		if (s_look_slot && now == look_slot(s, s_look_slot))
			return s_look_slot;
		for (int i = 1; i <= 3; i++)
			if (now == look_slot(s, i))
				return i;
		return now == look_off() ? 0 : 4;
	}

	Option& add(const char* id, Page page, const char* section, const char* label, const char* help, Kind kind, uint32_t flags = 0)
	{
		Option o;
		o.id = id;
		o.page = page;
		o.section = section;
		o.label = label;
		o.help = help;
		o.kind = kind;
		o.flags = flags;
		s_options.push_back(std::move(o));
		return s_options.back();
	}

	Option& toggle(const char* id, Page page, const char* section, const char* label, const char* help, bool Settings::* m, uint32_t flags = 0)
	{
		Option& o = add(id, page, section, label, help, Toggle, flags);
		o.get = [m](const Settings& s) { return s.*m ? 1.0f : 0.0f; };
		o.set = [m](Settings& s, float v) { s.*m = v > 0.5f; };
		return o;
	}

	Option& choice(const char* id, Page page, const char* section, const char* label, const char* help, int Settings::* m,
		std::vector<std::string> names, uint32_t flags = 0, std::vector<int> values = {})
	{
		Option& o = add(id, page, section, label, help, Choice, flags);
		o.names = std::move(names);
		o.get = [m, values](const Settings& s) {
			if (values.empty())
				return (float)(s.*m);
			size_t best = 0;
			for (size_t i = 0; i < values.size(); i++)
				if (std::abs(values[i] - s.*m) < std::abs(values[best] - s.*m))
					best = i;
			return (float)best;
		};
		o.set = [m, values](Settings& s, float v) { s.*m = values.empty() ? (int)v : values[(size_t)v]; };
		return o;
	}

	Option& percent(const char* id, Page page, const char* section, const char* label, const char* help, int Settings::* m, std::vector<int> values, uint32_t flags = 0)
	{
		std::vector<std::string> names;
		for (int v : values)
			names.push_back(std::to_string(v) + "%");
		return choice(id, page, section, label, help, m, std::move(names), flags, std::move(values));
	}

	Option& range(const char* id, Page page, const char* section, const char* label, const char* help, int Settings::* m, float lo, float hi,
		float step, const char* fmt, uint32_t flags = 0)
	{
		Option& o = add(id, page, section, label, help, Range, flags);
		o.lo = lo;
		o.hi = hi;
		o.step = step;
		o.fmt = fmt;
		o.get = [m](const Settings& s) { return (float)(s.*m); };
		o.set = [m](Settings& s, float v) { s.*m = (int)std::lround(v); };
		return o;
	}

	Option& action(const char* id, Page page, const char* section, const char* label, const char* help, const char* button, std::function<void()> fn)
	{
		Option& o = add(id, page, section, label, help, Action);
		o.names = { button };
		o.action = std::move(fn);
		return o;
	}

	bool in_world() { return play_status().in_world; }

	void build_gameplay()
	{
		const char* go = "Game Options";
		auto own = [&](const char* id, const char* label, const char* help, int which, std::vector<std::string> names, int first = 0) -> Option& {
			Option& o = add(id, Gameplay, go, label, help, names.empty() ? Toggle : Choice);
			o.names = std::move(names);
			o.get = [which, first](const Settings& s) { return (float)((&s == &defaults() ? game_option_default(which) : game_option(which)) - first); };
			o.set = [which, first](Settings&, float v) { game_option_set(which, (int)v + first); };
			return o;
		};
		own("game.invert_y", "Invert Camera Y", "Push up to look down, like flight controls. Works for stick and mouse.", kCameraInvertY, {});
		own("game.invert_x", "Invert Camera X", "Push left to look right. Works for stick and mouse.", kCameraInvertX, {});
		own("game.camera", "Camera Speed", "Speed of the camera on the right stick.", kCameraSpeed, { "Slowest", "Slow", "Normal", "Fast", "Fastest" });
		own("game.jump", "Swap Jump Button", "Swaps jump and cancel.", kJumpSwap, {});
		own("game.motion_aim", "Motion Aiming", "Move the controller to fine-tune bow and rune aim. Needs a controller with a gyro.", kMotionAim, {});
		own("game.map_north", "Lock Minimap to North", "The minimap no longer spins with the camera.", kMapNorth, {});
		own("game.hud", "HUD Mode", "Minimal drops the minimap, clock, weather, temperature and noise meter.", kHudPro, { "Normal", "Pro" });
		own("game.text", "Text Box Style", "Solid is easier to read over a busy scene.", kTextOpaque, { "Transparent", "Solid" }, 1);
		own("game.amiibo", "amiibo Rune", "Shows the amiibo rune next to the other runes.", kAmiiboRune, {});
		own("game.furigana", "Furigana", "Small kana above kanji in Japanese text.", kFurigana, {}).visible = [] { return game_language().rfind("JP", 0) == 0; };
		action("game.defaults", Gameplay, go, "Reset Game Options", "Puts this section back to how the game ships.", "Restore", [] {
			for (int i = 0; i < kGameOptions; i++)
				game_option_set(i, game_option_default(i));
		});
		const char* d = "General";
		toggle("auto_continue", Gameplay, d, "Skip Title Screen", "Skips the title screen when the game opens. Press anything to stay on the title.",
			&Settings::auto_continue);
		choice("text_speed", Gameplay, d, "Text Speed", "How quickly lines are written out when someone talks.", &Settings::text_speed, { "Normal", "Fast", "Instant" });

		const char* h = "HUD";
		std::vector<int> sizes = { 0 };
		std::vector<std::string> names = { "Off" };
		for (int v = 50; v <= 150; v += 5)
		{
			sizes.push_back(v);
			names.push_back(std::to_string(v) + "%");
		}
		toggle("hud_edges", Gameplay, h, "Ultrawide HUD", "On ultrawide or tall screens, moves hearts, map and prompts out to the real corners.", &Settings::hud_edges).enabled = [] { return settings().wide_view; };
		choice("hud_size", Gameplay, h, "HUD Scale", "Grows or shrinks everything drawn over the world. Off hides it all.", &Settings::hud_size, names, 0, sizes);
		toggle("hud_dynamic", Gameplay, h, "Dynamic HUD", "Fades the HUD away while you roam and brings it back for 5 seconds after a hit.", &Settings::hud_dynamic);
		percent("menu_speed", Gameplay, h, "Menu Cursor Speed", "Cursor speed on the inventory, map and system screens.", &Settings::menu_speed,
			{ 70, 80, 90, 100, 125, 150, 175, 200, 250, 300 });

		choice("sharper_menus", Gameplay, h, "HD Menu Icons", "Redraws menu frames and icons larger and cleaner for big screens.", &Settings::sharper_menus, { "Off", "2x", "4x" }, 0, { 0, 2, 4 });

		static const struct { const char *id, *label, *help; } parts[HUD_COUNT] = {
			{ "hide_hearts", "Hearts", "The heart row at the top left." },
			{ "hide_stamina", "Stamina Wheel", "The green wheel beside Link." },
			{ "hide_abilities", "Champion Abilities", "The small icons below the hearts." },
			{ "hide_minimap", "Minimap", "The round map. The full map always works." },
			{ "hide_sensors", "Sensors", "The gauges around the minimap: sensor, noise, temperature, forecast and time." },
			{ "hide_enemy_bars", "Enemy Health Bars", "The bar above an enemy you fight." },
			{ "hide_awareness", "Enemy Alerts", "The ? and ! when an enemy hears or sees Link." },
			{ "hide_prompts", "Button Prompts", "Hints such as Talk or Climb down." },
			{ "hide_master", "Master Mode Icon", "The mark beside the hearts in Master Mode." } };
		for (int i = 0; i < HUD_COUNT; i++)
		{
			Option& o = add(parts[i].id, Gameplay, "HUD Elements", parts[i].label, parts[i].help, Toggle);
			o.get = [i](const Settings& s) { return s.hud_hide[i] ? 0.0f : 1.0f; };
			o.set = [i](Settings& s, float v) { s.hud_hide[i] = v < 0.5f; };
		}

		const char* w = "World";
		toggle("keep_crouch", Gameplay, w, "Keep Crouch After Camera", "If Link was crouching when you opened the Camera rune, he still is when you close it.", &Settings::keep_crouch);
		choice("day_length", Gameplay, w, "Day Length", "Real minutes from one sunrise to the next. The Wii U takes 24.", &Settings::day_length,
			{ "24 minutes", "48 minutes", "72 minutes", "96 minutes" }, 0, { 24, 48, 72, 96 });
		toggle("mirror", Gameplay, w, "Mirror Mode", "East becomes west. Controls flip along; menus and text do not.", &Settings::mirror);
		const std::vector<std::string> often = { "Normal", "Low", "High", "Never", "Always" };
		choice("rain", Gameplay, w, "Rain Frequency", "How likely rain is in places that get rain. Weather set by the story is left alone.", &Settings::rain_frequency, often);
		choice("storms", Gameplay, w, "Storm Frequency", "How likely thunderstorms are in places that get them.", &Settings::storm_frequency, often);
		choice("rain_intensity", Gameplay, w, "Rain Intensity", "Shifts rain toward drizzle or downpour. Does not touch thunderstorms.", &Settings::rain_intensity,
			{ "Normal", "Light", "Heavy" });

		const char* g = "Equipment";
		toggle("equip_sets", Gameplay, g, "Equip Full Sets", "Pick one piece of armour and Link changes into all matching pieces you have. Hold lock-on for just the one.",
			&Settings::equip_sets);
		toggle("quick_sort", Gameplay, g, "Quick Menu Sorting", "Press Y while choosing a weapon, bow or shield to put them in order.", &Settings::quick_sort);
		toggle("quick_drop", Gameplay, g, "Quick Menu Drop", "Press X while choosing gear to throw it away. B leaves without swapping.", &Settings::quick_drop);
		toggle("replace_chest", Gameplay, g, "Chest Item Swap", "With a full pouch, pick something to trade for what is in the chest.", &Settings::replace_chest);
		toggle("replace_ground", Gameplay, g, "Ground Item Swap", "With a full pouch, pick something to trade for the gear on the ground.", &Settings::replace_ground);
		toggle("durability", Gameplay, g, "Show Durability", "Shows the remaining uses on every weapon, bow and shield.", &Settings::show_durability);
		toggle("map_rate", Gameplay, g, "Show Map Completion", "The game normally hides this number until Ganon is beaten.", &Settings::map_rate);
	}

	std::string size_name(WindowSize z, WindowSize desk)
	{
		const double r = (double)z.w / z.h;
		const struct { double lo, hi; const char* name; } shapes[] = { { 1.757, 1.797, "16:9" }, { 2.3, 2.45, "21:9" }, { 1.58, 1.62, "16:10" }, { 1.313, 1.353, "4:3" },
			{ 1.23, 1.27, "5:4" }, { 3.5, 3.62, "32:9" } };
		std::string note;
		for (auto& s : shapes)
			if (r >= s.lo && r <= s.hi)
				note = s.name;
		if (z.w == desk.w && z.h == desk.h)
			note += note.empty() ? "display" : ", display";
		return std::to_string(z.w) + " x " + std::to_string(z.h) + (note.empty() ? "" : "  (" + note + ")");
	}

	void build_video()
	{
		const char* b = "Display";
		Option& preset = add("preset", Graphics, b, "Graphics Preset", "Sets the graphics options on this page in one go, except ray tracing. Low is for weak PCs, Medium matches the Wii U, Ultra and Extreme want a strong card.", Choice, kGpu);
		preset.offered = preset_offered;
		for (auto& p : kPresets)
			preset.names.push_back(p.name);
		preset.names.push_back("Custom");
		preset.get = [](const Settings& s) { return (float)current_preset(s); };
		preset.set = [](Settings& s, float v) { apply_preset(s, (int)v); };
		action("recommended", Graphics, b, "Auto-Detect Settings", "Picks the graphics preset, anti-aliasing and FPS limit that suit your graphics card, processor and monitor.", "Use",
			[] { hardware_recommend(settings()); mark_dirty(); }).status = [] { static const std::string t = hardware_summary(); return t; };
		toggle("transparent_menu", Graphics, b, "Transparent Menu", "On the Graphics page, so you can judge a change right away.", &Settings::transparent_menu);
		toggle("fullscreen", Graphics, b, "Fullscreen", "Same as pressing F11 or Alt+Enter.", &Settings::fullscreen);
		choice("fullscreen_mode", Graphics, b, "Fullscreen Mode", "Borderless leaves the monitor alone. Exclusive switches it to the size below.", &Settings::fullscreen_mode,
			{ "Automatic", "Borderless", "Exclusive" });
		Option& mon = choice("monitor", Graphics, b, "Monitor", "Where the game window appears.", &Settings::monitor, { "Automatic" });
		int count = 0;
		if (SDL_DisplayID* ids = SDL_GetDisplays(&count))
		{
			for (int i = 0; i < count; i++)
			{
				const char* n = SDL_GetDisplayName(ids[i]);
				mon.names.push_back(std::to_string(i + 1) + ": " + (n ? n : "Display"));
			}
			SDL_free(ids);
		}
		mon.get = [](const Settings& s) { return (float)s.monitor; };
		static std::vector<std::string> cards;
		cards = cards_found();
		Option& card = add("graphics_card", Graphics, b, "Graphics Card", "Automatic takes the fastest one in this PC.", Choice);
		card.names = { "Automatic" };
		card.names.insert(card.names.end(), cards.begin(), cards.end());
		card.visible = [] { return cards.size() > 1; };
		card.get = [](const Settings& s) { return (float)((std::find(cards.begin(), cards.end(), s.graphics_card) - cards.begin() + 1) % (cards.size() + 1)); };
		card.set = [](Settings& s, float v) { s.graphics_card = v < 1 ? "" : cards[(size_t)v - 1]; };
		static std::vector<WindowSize> sizes;
		Option& size = add("window_size", Graphics, b, "Resolution", "The size of the window, or of the picture in fullscreen.", Choice, kGpu);
		size.refresh = [](std::vector<std::string>& names) {
			sizes = platform_window_sizes();
			const WindowSize desk = platform_desktop_size();
			names.clear();
			for (auto& z : sizes)
				names.push_back(size_name(z, desk));
		};
		size.refresh(size.names);
		size.get = [](const Settings& s) {
			const WindowSize now = s.fullscreen && !s.fullscreen_size ? platform_desktop_size() : WindowSize{ s.window_w, s.window_h };
			for (size_t i = 0; i < sizes.size(); i++)
				if (sizes[i].w == now.w && sizes[i].h == now.h)
					return (float)i;
			return -1.0f;
		};
		size.set = [](Settings& s, float v) {
			if (v < 0 || (size_t)v >= sizes.size())
				return;
			const WindowSize z = sizes[(size_t)v], desk = platform_desktop_size();
			s.window_w = z.w;
			s.window_h = z.h;
			s.fullscreen_size = s.fullscreen && (z.w != desk.w || z.h != desk.h);
		};
		toggle("wide_view", Graphics, b, "Ultrawide Support", "Fills screens that are not 16:9 with a wider view. Off adds black bars.", &Settings::wide_view);
		toggle("cutscenes_16_9", Graphics, b, "16:9 Cutscenes", "Shows cutscenes framed at 16:9, as they were made.", &Settings::cutscenes_16_9).enabled = [] { return settings().wide_view; };
		range("fov", Graphics, b, "Field of View", "Higher shows more around Link; 100% is the Wii U's.", &Settings::fov, 70, 150, 10, "%.0f%%");
		Option& rate = choice("fps_limit", Graphics, b, "FPS Limit", "Frames per second. Game speed stays right at every value.", &Settings::fps_limit,
			{ "30", "40", "45", "60", "72", "80", "90", "120", "144", "165", "240", "360", "Monitor Refresh Rate", "Off" }, kCpu, { 30, 40, 45, 60, 72, 80, 90, 120, 144, 165, 240, 360, -1, 0 });
		choice("vsync", Graphics, b, "VSync", "On: no tearing. Fast: no tearing, less delay. Adaptive: like On, but late frames are not held back. Off: least delay, may tear.",
			&Settings::vsync, { "On", "Fast", "Adaptive", "Off" }, 0, { 1, 2, 3, 0 });
		rate.offered = [](int i) {
			if (!platform_handheld())
				return i != 1 && i != 2;
			static const int fast[] = { 72, 0, 90, 120, 144 };
			if (i < 4)
				return true;
			const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
			return i < 9 && fast[i - 4] && (!m || m->refresh_rate <= 0 || fast[i - 4] <= m->refresh_rate + 0.5f);
		};
		Option& perf = add("perf_overlay", Graphics, b, "FPS Counter", "Same as pressing F10.", Choice);
		perf.names = { "Off", "FPS", "Detailed" };
		perf.get = [](const Settings& s) { return !s.show_fps ? 0.0f : s.perf_full ? 2.0f : 1.0f; };
		perf.set = [](Settings& s, float v) { s.show_fps = v > 0; s.perf_full = v > 1; };
	}

	void build_hdr()
	{
		const char* h = "HDR";
		choice("hdr", Graphics, h, "HDR", "Auto follows the HDR switch in Windows.", &Settings::hdr, { "Auto", "On", "Off" }).status = [] {
			return std::string(settings().hdr == 1 && sheikah_hdr_state() < 0 ? "This monitor offers no HDR right now. Switch HDR on in Windows display settings first." : "");
		};
		auto shown = [] { return settings().hdr != 2; };
		auto extended = [] { return settings().hdr_tonemapper == 1; };
		Option& look = add("hdr_preset", Graphics, h, "HDR Preset", "Three sets of the values below. Off is the plain picture.", Choice);
		look.names = { "Off", "Preset 1", "Preset 2", "Preset 3", "Custom" };
		look.get = [](const Settings& s) { return (float)look_current(s); };
		look.set = [](Settings& s, float v) {
			const int i = (int)v;
			if (i > 3)
				return;
			s_look_slot = i;
			look_apply(s, i ? look_slot(s, i) : look_off());
		};
		look.visible = shown;
		action("hdr_save", Graphics, h, "Save HDR Preset", "Stores the values below in the preset you chose last.", "Save", [] {
			const int slot = std::max(1, s_look_slot);
			settings().hdr_look[slot - 1] = look_text(settings());
			s_look_slot = slot;
			mark_dirty();
		}).visible = shown;
		choice("hdr_tonemapper", Graphics, h, "HDR Tone Mapping", "How bright light is squeezed onto your screen. Extended holds more detail and colour in it than the game does.", &Settings::hdr_tonemapper,
			{ "Original", "Extended" }).visible = shown;
		range("hdr_peak", Graphics, h, "Peak Brightness", "Set this to your monitor's peak brightness.", &Settings::hdr_peak, 400, 4000, 50, "%.0f nits").visible = shown;
		range("hdr_game", Graphics, h, "Game Brightness", "Level of plain white in the world.", &Settings::hdr_game, 80, 500, 1, "%.0f nits").visible = shown;
		range("hdr_ui", Graphics, h, "HUD Brightness", "Level of plain white in menus and on the HUD.", &Settings::hdr_ui, 80, 500, 1, "%.0f nits").visible = shown;
		choice("hdr_gamma", Graphics, h, "SDR Gamma", "Makes dark areas look as deep as on an ordinary screen.", &Settings::hdr_gamma, { "None", "2.2", "BT.1886" }).visible = shown;
		choice("hdr_gamut", Graphics, h, "Colour Gamut", "BT.2020 allows stronger colours than BT.709.", &Settings::hdr_gamut, { "BT.709", "BT.2020" }).visible = shown;
		struct Row { const char *id, *label, *help; int Settings::* m; int lo, hi, step; bool all; };
		static const Row rows[] = {
			{ "hdr_exposure", "Exposure", "Overall lightness of the world.", &Settings::hdr_exposure, 50, 200, 5, false },
			{ "hdr_highlights", "Highlights", "50% is neutral.", &Settings::hdr_highlights, 0, 100, 1, false },
			{ "hdr_shadows", "Shadows", "50% is neutral.", &Settings::hdr_shadows, 0, 100, 1, false },
			{ "hdr_contrast", "Contrast", "50% is neutral.", &Settings::hdr_contrast, 0, 100, 1, false },
			{ "hdr_saturation", "Saturation", "50% is neutral.", &Settings::hdr_saturation, 0, 100, 1, false },
			{ "hdr_bright_colour", "Highlight Saturation", "50% is neutral.", &Settings::hdr_highlight_saturation, 0, 100, 1, false },
			{ "hdr_flare", "Flare Reduction", "Deepens washed-out dark places. 0% changes nothing.", &Settings::hdr_flare, 0, 100, 1, false },
			{ "hdr_hue", "Hue Correction", "Pulls the tint of bright colours back toward the normal picture.", &Settings::hdr_hue, 0, 100, 1, true },
			{ "hdr_blowout", "Highlight Blowout", "How much very bright colours bleach out, as they do without HDR.", &Settings::hdr_blowout, 0, 100, 1, true },
			{ "hdr_sdr_blend", "SDR Blend", "Below this level the picture is the normal one.", &Settings::hdr_sdr_blend, 0, 60, 1, true },
			{ "hdr_game_tint", "Original Colour Grading", "How strongly the game's colour styling is applied.", &Settings::hdr_vanilla_saturation, 0, 100, 1, true },
			{ "hdr_bloom", "HDR Bloom", "Strength of the glow around bright things while HDR is on.", &Settings::hdr_bloom, 0, 200, 5, true } };
		for (auto& r : rows)
		{
			Option& o = range(r.id, Graphics, h, r.label, r.help, r.m, (float)r.lo, (float)r.hi, (float)r.step, "%.0f%%");
			o.visible = shown;
			if (!r.all)
				o.enabled = extended;
		}
	}

	void build_rays()
	{
		const char* r = "Ray Tracing";
		auto rule = [](Option& o) { o.enabled = [] { return sheikah_rt_supported() && settings().rt; }; };
		Option& on = toggle("rt", Graphics, r, "Ray Tracing", "Real light paths for the effects below. Demanding, and needs a card built for it.", &Settings::rt, kGpu);
		on.enabled = sheikah_rt_supported;
		on.status = [] {
			return std::string(!sheikah_rt_supported() ? "This graphics card cannot do ray tracing." : settings().rt ? "Ray tracing is heavy: around half the frame rate on mid-range cards. Too slow? Turn it off here." : "");
		};
		rule(toggle("rt_shadows", Graphics, r, "RT Shadows", "Crisp near the object, softer with distance, like outdoors.", &Settings::rt_shadows, kGpu));
		rule(toggle("rt_reflections", Graphics, r, "RT Water Reflections", "Lakes and rivers mirror Link and what surrounds them.", &Settings::rt_reflections, kGpu));
		rule(toggle("rt_opaque", Graphics, r, "RT Surface Reflections", "Armour, blades and other shiny things pick up their surroundings.",
			&Settings::rt_opaque, kGpu));
		rule(toggle("rt_indirect", Graphics, r, "RT Global Illumination", "Sunlit ground and walls pass light and colour on to the shade beside them.",
			&Settings::rt_indirect, kGpu));
		rule(toggle("rt_offscreen", Graphics, r, "RT Off-Screen Reflections", "Reflections can show things you just turned away from. Takes around 170 MB of video memory.", &Settings::rt_offscreen, kGpu));
		rule(choice("rt_samples", Graphics, r, "RT Samples", "Higher is cleaner and costs more.", &Settings::rt_samples, { "1", "2", "4", "8" }, kGpu));
		rule(choice("rt_resolution", Graphics, r, "RT Resolution", "Full uses four times as many rays as Half.", &Settings::rt_resolution,
			{ "Half", "Full" }, kGpu));
		rule(choice("rt_distance", Graphics, r, "RT Distance", "Past this distance the ordinary shadows and reflections take over.",
			&Settings::rt_distance, { "Short", "Medium", "Long" }, kGpu));
	}

	void build_advanced()
	{
		const char* u = "Image Quality";
		Option& aa = choice("anti_aliasing", Graphics, u, "Anti-Aliasing", "Smooths jagged edges. FXAA is what the Wii U uses, SMAA is crisper, TAA is calmer in motion. DLAA is the best and needs a GeForce RTX.",
			&Settings::anti_aliasing, { "Off", "FXAA", "SMAA", "TAA", "NVIDIA DLAA" }, kGpu);
		aa.get = [](const Settings& s) { return is_dlaa(s) ? 4.f : (float)s.anti_aliasing; };
		aa.set = [](Settings& s, float v) {
			if (v > 3.5f)
				s.upscaler = 3, s.upscale_quality = 4, s.anti_aliasing = 3;
			else
			{
				if (is_dlaa(s))
					s.upscaler = 0;
				s.anti_aliasing = (int)v;
			}
		};
		aa.status = [] {
			const std::string why = is_dlaa(settings()) ? sheikah_vendor_problem(3) : std::string();
			return why.empty() ? why : "DLAA is off. " + why;
		};
		Option& up = choice("upscaler", Graphics, u, "Upscaling", "Renders fewer pixels and rebuilds the rest for more FPS. The HUD is not affected.", &Settings::upscaler,
			{ "Off", "AMD FSR 1", "AMD FSR 3", "NVIDIA DLSS", "Intel XeSS" }, kGpu);
		up.status = [] {
			const std::string why = sheikah_vendor_problem(settings().upscaler);
			return why.empty() ? std::string() : "This upscaler is off. " + why;
		};
		choice("upscale_quality", Graphics, u, "Upscaling Quality", "Quality looks best, Performance runs best. Native rebuilds at full size, for looks only. Dynamic adjusts itself while you play.", &Settings::upscale_quality,
			{ "Ultra Quality", "Quality", "Balanced", "Performance", "Ultra Performance", "Native", "Dynamic" }, kGpu, { 0, 1, 2, 3, 5, 4, 6 }).visible =
			[] { return settings().upscaler != 0; };
		choice("dlss_model", Graphics, u, "DLSS Model", "The network behind DLSS and DLAA. K has the best picture. J smears less but shimmers more. M and L are newer: sharper at low levels, slower on RTX 20 and 30 cards.",
			&Settings::dlss_model, { "Automatic", "Preset J", "Preset K", "Preset L", "Preset M" }, kGpu).visible = [] { return settings().upscaler == 3; };
		percent("render_scale", Graphics, u, "Resolution Scale", "Size of the world compared with your window. Lower is faster, higher is finer.", &Settings::render_scale,
			{ 50, 75, 100, 125, 150, 200 }, kGpu).visible = [] { return settings().upscaler == 0; };
		range("sharpening", Graphics, u, "Sharpening", "Brings out fine detail in the world with AMD CAS.", &Settings::sharpening, 0, 100, 10, "%.0f%%");

		const char* f = "Performance";
		Option& fg = choice("frame_gen", Graphics, f, "Frame Generation", "Adds generated frames between the real ones. Controls react slightly later.", &Settings::frame_gen,
			{ "Off", "AMD FSR 3", "NVIDIA DLSS" }, kGpu);
		fg.offered = [](int i) { return i != 1 ? i != 2 || sheikah_dlss_frames_ready() : sheikah_fsr_offered(); };
		fg.status = [] {
			if (sheikah_dynamic_frames_off())
				return std::string("Dynamic upscaling turned this off, because it did not raise the FPS here.");
			if (sheikah_dynamic_frames_useless() && settings().frame_gen)
				return std::string("This does not raise the FPS here. Dynamic upscaling would turn it off.");
			if (!settings().frame_gen)
				return sheikah_fsr_offered() || sheikah_dlss_frames_ready() ? std::string() : sheikah_vendor_problem(kVendorFsr);
			const std::string why = settings().frame_gen == 2 ? sheikah_dlss_frames_problem() : sheikah_vendor_problem(kVendorFsr);
			return why.empty() ? why : settings().frame_gen == 2 ? "AMD FSR 3 runs instead. " + why : "It is off. " + why;
		};
		Option& times = choice("frame_gen_times", Graphics, f, "Frame Generation Multiplier", "2x adds one frame after each real one. 3x and 4x are for the GeForce RTX 50 series with DLSS.",
			&Settings::frame_gen_times, { "2x", "3x", "4x" }, kGpu, { 2, 3, 4 });
		times.visible = [] { return settings().frame_gen == 2; };
		times.offered = [](int i) { return i < std::max(1, sheikah_dlss_frames_max()); };
		choice("fg_base", Graphics, f, "Base FPS Limit", "Limit for the frames the game makes itself. Automatic works it out from your FPS limit.", &Settings::fg_base_fps,
			{ "Automatic", "30", "40", "45", "60", "72", "90", "120" }, 0, { 0, 30, 40, 45, 60, 72, 90, 120 }).visible = [] { return settings().frame_gen != 0; };
		Option& reflex = choice("reflex", Graphics, f, "NVIDIA Reflex", "Shortens the time from pressing a button to seeing it.", &Settings::reflex, { "Off", "On", "On + Boost" });
		reflex.enabled = sheikah_reflex_offered;
		reflex.status = [] {
			char t[96] = "";
			if (!sheikah_reflex_offered())
				return std::string("Your graphics card or driver does not offer it.");
			if (const float ms = sheikah_reflex_delay_ms(); ms > 0)
				snprintf(t, sizeof t, "Button to finished picture: %.1f ms.", ms);
			return std::string(t);
		};
		toggle("async_shaders", Graphics, f, "Async Shaders", "Keeps the game moving when it meets a new effect, which may pop in slightly late once. Off waits for it and hitches.", &Settings::async_shaders);

		const char* d = "World";
		choice("draw_distance", Graphics, d, "Draw Distance", "How far away plants, rocks, buildings and enemies are still shown.", &Settings::draw_distance,
			kLevels, kCpu | kGpu);
		toggle("grass_on", Graphics, d, "Grass", "Off leaves the ground bare and saves a lot of work.", &Settings::grass_on, kGpu);
		toggle("ground_cover", Graphics, d, "Distant Grass", "The flat grass beyond the detailed blades.", &Settings::ground_cover, kGpu).enabled = [] { return settings().grass_on; };
		choice("grass_distance", Graphics, d, "Grass Distance", "How far from Link grass grows.", &Settings::grass_distance,
			{ "Same as Draw Distance", "Low", "Medium", "High", "Ultra", "Extreme" }, kCpu | kGpu);
		choice("stars", Graphics, d, "Stars", "Makes the night sky richer.", &Settings::stars, { kLevels.begin() + 1, kLevels.end() });
		choice("anisotropy", Graphics, d, "Anisotropic Filtering", "Keeps roads and floors crisp when seen at an angle.", &Settings::anisotropy, { "Off", "2x", "4x", "8x", "16x" }, kGpu);
		choice("tex_sharpness", Graphics, d, "Texture Quality", "Swaps in finer textures sooner.", &Settings::tex_sharpness, { kLevels.begin() + 1, kLevels.end() });
		percent("haze", Graphics, d, "Fog", "Haze over far hills. Lower lets you see them better.", &Settings::haze, { 75, 90, 100, 125, 150 });

		const char* l = "Lighting";
		choice("shadow_res", Graphics, l, "Shadow Quality", "Finer edges on sun shadows. Extreme slows down even fast cards.", &Settings::shadow_res,
			kLevels, kGpu);
		range("bloom", Graphics, l, "Bloom", "Glow around bright things. 100% is the Wii U's amount.", &Settings::bloom, 0, 200, 10, "%.0f%%");
		toggle("depth_of_field", Graphics, l, "Depth of Field", "Softens what is far away.", &Settings::depth_of_field);
		toggle("map_blur", Graphics, l, "Map Blur", "The short blur when you open or zoom the map.", &Settings::map_blur);
		toggle("ao", Graphics, l, "Ambient Occlusion", "Gentle darkness where surfaces meet and under leaves.", &Settings::ambient_occlusion, kGpu);
		toggle("finer_ao", Graphics, l, "Enhanced Ambient Occlusion", "A second, more detailed pass for grass and small objects.", &Settings::finer_ao, kGpu);
		choice("contact_shadows", Graphics, l, "Contact Shadows", "Fills in the small shadows that the big shadow map misses.", &Settings::contact_shadows, { "Off", "50%", "100%" }, kGpu, { 0, 50, 100 });
		toggle("lens_flare", Graphics, l, "Lens Flare", "Glare when you look toward the sun.", &Settings::lens_flare);
		toggle("light_shafts", Graphics, l, "Light Shafts", "Visible rays between trees and through windows.", &Settings::light_shafts);
		toggle("local_lights", Graphics, l, "Local Lights", "Off keeps flames visible but they no longer light their surroundings.", &Settings::local_lights, kGpu);
		toggle("tone_mapper", Graphics, l, "Tone Mapping", "The tone mapping that gives the game its look. Off is harsher.", &Settings::tone_mapper);
		build_rays();
	}

	void build_color()
	{
		const char* c = "Colour";
		Option& p = add("color_preset", Graphics, c, "Colour Preset", "Fills in the five sliders under it.", Choice);
		for (auto& k : kColors)
			p.names.push_back(k.name);
		p.names.push_back("Custom");
		p.get = [](const Settings& s) {
			for (size_t i = 0; i < std::size(kColors); i++)
				if (kColors[i].exposure == s.color_exposure && kColors[i].contrast == s.color_contrast && kColors[i].saturation == s.color_saturation &&
					kColors[i].temperature == s.color_temperature && kColors[i].tint == s.color_tint)
					return (float)i;
			return (float)std::size(kColors);
		};
		p.set = [](Settings& s, float v) {
			if ((size_t)v >= std::size(kColors))
				return;
			const ColorPreset& k = kColors[(size_t)v];
			s.color_exposure = k.exposure;
			s.color_contrast = k.contrast;
			s.color_saturation = k.saturation;
			s.color_temperature = k.temperature;
			s.color_tint = k.tint;
		};
		Option& ev = range("exposure", Graphics, c, "Exposure", "Overall lightness of the world.", &Settings::color_exposure, -2, 2, 0.1f, "%+.1f EV");
		ev.get = [](const Settings& s) { return s.color_exposure / 10.0f; };
		ev.set = [](Settings& s, float v) { s.color_exposure = (int)std::lround(v * 10); };
		range("contrast", Graphics, c, "Contrast", "", &Settings::color_contrast, -50, 50, 5, "%+.0f");
		range("saturation", Graphics, c, "Saturation", "All the way down is black and white.", &Settings::color_saturation, -100, 100, 5, "%+.0f");
		range("temperature", Graphics, c, "Temperature", "Left for colder blue, right for warmer orange.", &Settings::color_temperature, -100, 100, 5, "%+.0f");
		range("tint", Graphics, c, "Tint", "Left for green, right for pink.", &Settings::color_tint, -100, 100, 5, "%+.0f");
		static std::vector<std::pair<std::string, std::string>> luts;
		Option& lut = add("lut", Graphics, c, "LUT", "A colour table that recolours the picture. Yours go in the luts folder as .cube or .png.", Choice);
		lut.refresh = [](std::vector<std::string>& names) {
			static Clock::time_point read{};
			if (!names.empty() && Clock::now() - read < std::chrono::seconds(2))
				return;
			read = Clock::now();
			luts = sheikah_luts();
			names = { "None" };
			for (auto& l : luts)
				names.push_back(l.second);
		};
		lut.refresh(lut.names);
		lut.get = [](const Settings& s) {
			for (size_t i = 0; i < luts.size(); i++)
				if (luts[i].first == s.color_lut)
					return (float)i + 1;
			return 0.0f;
		};
		lut.set = [](Settings& s, float v) { s.color_lut = v < 1 || v > luts.size() ? "" : luts[(size_t)v - 1].first; };
		range("lut_strength", Graphics, c, "LUT Strength", "Mix between the plain and the recoloured picture.", &Settings::color_lut_strength, 0, 100, 10, "%.0f%%").enabled = [] { return !settings().color_lut.empty(); };
		action("lut_folder", Graphics, c, "LUT Folder", "Put your .cube and .png files here. They are listed right away.", "Open", [] { open_folder(ActiveSettings::GetUserDataPath() / "luts"); });
		choice("color_vision", Graphics, c, "Colour Blind Mode", "Moves problem colours apart so they are easier to tell from each other.", &Settings::color_vision, { "Off", "Protanopia", "Deuteranopia", "Tritanopia" });
		range("color_vision_strength", Graphics, c, "Colour Blind Strength", "How far those colours are moved.", &Settings::color_vision_strength, 10, 100, 10, "%.0f%%").enabled =
			[] { return settings().color_vision != 0; };
	}

	void build_audio()
	{
		const char* a = "Volume";
		range("volume", Audio, a, "Master Volume", "Everything together. 100% is the Wii U's level.", &Settings::master_volume, 0, 200, 5, "%.0f%%");
		range("sensor_volume", Audio, a, "Sensor Volume", "How loud the Sheikah Sensor is.", &Settings::sensor_volume, 0, 100, 5, "%.0f%%");
		range("music_volume", Audio, a, "Music Volume", "Only the music, not effects or voices.", &Settings::music_volume, 0, 100, 5, "%.0f%%");
		choice("audio_output", Audio, a, "Audio Output", "Pick what you listen on. 5.1 must also be set up in Windows; 3D headphones suits any pair.", &Settings::audio_output,
			{ "Stereo", "5.1 surround", "3D headphones" });
		toggle("reverb", Audio, a, "Reverb", "Echoes inside shrines, caves and halls.", &Settings::reverb);
		toggle("movie_audio", Audio, a, "Movie Audio", "Off plays the recorded movies silently.", &Settings::movie_audio);
		toggle("mute_unfocused", Audio, a, "Mute in Background", "No sound while you use another program.", &Settings::mute_unfocused);
	}

	void build_controls()
	{
		const char* c = "Controller";
		toggle("rumble", Controls, c, "Rumble", "The controller shakes along with the action.", &Settings::rumble);
		range("rumble_strength", Controls, c, "Rumble Strength", "100% is normal.", &Settings::rumble_strength, 10, 100, 10, "%.0f%%").enabled = [] { return settings().rumble; };
		toggle("freecam_sticks", Controls, c, "Free Camera Shortcut", "Click both sticks together to turn the free camera on and off. Home on the keyboard always does. While it is on, F8 or d-pad up "
			"changes the filter, [ and ] or d-pad left and right the hour, F7 or d-pad down saves a picture.", &Settings::freecam_sticks);
		toggle("guide_menu", Controls, c, "Guide Button Menu", "The Guide button opens this menu. Turn it off if Steam's menu opens at the same time. F1 and holding - and + still open this menu.", &Settings::guide_menu);
		toggle("background_input", Controls, c, "Background Input", "Keep playing by controller while you use another window.", &Settings::background_input);
		toggle("keyboard_off", Controls, c, "Disable Keyboard", "Only the F keys still respond.", &Settings::keyboard_off);
		toggle("dpad_move", Controls, c, "D-Pad Movement", "The d-pad steers Link as well as the stick.", &Settings::dpad_move);
		toggle("menu_wrap", Controls, c, "Menu Wraparound", "Going past the end of a game menu brings you to its other side.", &Settings::menu_wrap);
		toggle("xbox_menu", Controls, c, "Xbox Menu Controls", "For this menu only: confirm at the bottom, back on the right, as on Xbox.", &Settings::xbox_menu);
		toggle("prompts_follow", Controls, c, "Dynamic Button Prompts", "On-screen prompts change with the buttons you assign.", &Settings::prompts_follow);
		choice("button_icons", Controls, c, "Button Icons", "The buttons the game's prompts show. Automatic: Nintendo buttons for every controller, keys for the keyboard. Match Controller: the buttons printed on yours.",
			&Settings::button_icons, { "Automatic", "Match Controller", "Keyboard", "Nintendo", "Xbox", "PlayStation", "Steam Deck" }, 0, { 0, 6, 1, 4, 2, 3, 5 });
		choice("button_layout", Controls, c, "Button Layout", "Where the four face buttons sit on the HUD diamond. Automatic: follows your bindings.", &Settings::button_layout,
			{ "Automatic", "Nintendo", "Swap A/B", "Xbox", "Swap X/Y", "GameCube" });

		const char* s = "Sticks";
		const std::vector<int> dz = { 0, 3, 5, 8, 10, 12, 15, 20, 25, 30, 40 };
		percent("deadzone_left", Controls, s, "Left Stick Deadzone", "The dead zone. More stops Link from drifting by himself.", &Settings::deadzone_left, dz);
		percent("deadzone_right", Controls, s, "Right Stick Deadzone", "The dead zone. More stops the camera from drifting by itself.", &Settings::deadzone_right, dz);
		choice("stick_rotation", Controls, s, "Right Stick Rotation", "Corrects a right stick that is mounted sideways.", &Settings::stick_rotation,
			{ "Off", "90 degrees clockwise", "180 degrees", "90 degrees counter-clockwise" });
		toggle("stick_debounce", Controls, s, "Right Stick Debounce", "In menus, letting go of the stick no longer flips a page back.", &Settings::stick_debounce);
		toggle("stick_camera", Controls, s, "Camera Speed Override", "Sets your own right stick speed, beyond the game's fastest setting.", &Settings::stick_camera);
		range("stick_camera_x", Controls, s, "Horizontal Camera Speed", "", &Settings::stick_camera_x, 100, 600, 25, "%.0f%%").visible = [] { return settings().stick_camera; };
		range("stick_camera_y", Controls, s, "Vertical Camera Speed", "", &Settings::stick_camera_y, 100, 600, 25, "%.0f%%").visible = [] { return settings().stick_camera; };

		const char* m = "Mouse";
		toggle("mouse_look", Controls, m, "Mouse Look", "F2 releases the pointer, and so does holding Left Alt.", &Settings::mouse_look);
		auto mouse = [] { return settings().mouse_look; };
		percent("mouse_sens", Controls, m, "Mouse Sensitivity", "The camera turns exactly as far as the mouse moves, at any frame rate.", &Settings::mouse_sens,
			{ 10, 25, 50, 75, 100, 125, 150, 175, 200, 225, 250, 275, 300, 325, 350, 375, 400, 500, 600, 700, 800, 1000 }).enabled = mouse;
		percent("mouse_sens_y", Controls, m, "Vertical Mouse Sensitivity", "Compared with the speed above.", &Settings::mouse_sens_y,
			{ 50, 60, 70, 80, 90, 100, 110, 125, 150, 175, 200 }).enabled = mouse;
		percent("mouse_sens_aim", Controls, m, "Aiming Mouse Sensitivity", "With the bow drawn, compared with the speed above.", &Settings::mouse_sens_aim,
			{ 25, 40, 50, 60, 70, 80, 90, 100, 125, 150, 200 }).enabled = mouse;
		toggle("mouse_invert_y", Controls, m, "Invert Mouse Y", "Leaves the stick as it is.", &Settings::mouse_invert_y).enabled = mouse;
		toggle("mouse_bow", Controls, m, "Mouse Bow Controls", "Right button draws, left button shoots. The shield then needs another key.", &Settings::mouse_bow);
		toggle("menu_mouse", Controls, m, "Mouse in Menus", "Point and click in the inventory, map and talks. When off, you use the movement keys there.", &Settings::menu_mouse);

		const char* o = "Motion";
		choice("motion_from", Controls, o, "Motion Source", "What supplies motion for aiming and tilting. DSU is for apps like BetterJoy and DS4Windows.", &Settings::motion_from,
			{ "Automatic", "Controller", "DSU address", "Off" });
		action("motion_device", Controls, o, "Motion Device", "What is sending motion at the moment.", "", [] {}).status = sheikah_motion_status;
		Option& dsu = add("dsu_server", Controls, o, "DSU Server", "Usually 127.0.0.1:26760.", Text);
		dsu.text = &Settings::dsu_server;
		dsu.visible = [] { return settings().motion_from == 0 || settings().motion_from == 2; };
		percent("motion_sens", Controls, o, "Gyro Sensitivity", "Aim movement per controller movement.", &Settings::motion_sens, { 25, 50, 75, 100, 125, 150, 200, 250, 300, 400 });
		percent("motion_sens_y", Controls, o, "Vertical Gyro Sensitivity", "Compared with the speed above.", &Settings::motion_sens_y,
			{ 50, 60, 70, 80, 90, 100, 110, 125, 150, 175, 200 });
		const std::vector<std::string> inv = { "Off", "Vertical", "Horizontal", "Both" };
		choice("motion_invert", Controls, o, "Invert Gyro", "Reverses the chosen direction.", &Settings::motion_invert, inv);
		toggle("motion_lean", Controls, o, "Gyro Roll", "Rolling the controller like a wheel counts as turning it.", &Settings::motion_lean);
		toggle("shrine_keys", Controls, o, "Keyboard Shrine Tilt", "The tilt keys stand in for the gyro at tilting shrine devices.", &Settings::shrine_keys);
		toggle("shrine_drag", Controls, o, "Mouse Shrine Tilt", "Hold the tilt key and drag to turn a tilting device.", &Settings::shrine_drag);
		percent("shrine_stick_speed", Controls, o, "Stick Shrine Tilt Speed", "For controllers without a gyro.", &Settings::shrine_stick_speed,
			{ 25, 50, 75, 100, 125, 150, 200, 250, 300, 400 });
		choice("shrine_stick_flip", Controls, o, "Invert Stick Shrine Tilt", "Reverses the chosen direction for tilting devices.", &Settings::shrine_stick_invert, inv);
	}

	void build_language()
	{
		Option& lang = add("language", Gameplay, "Language", "Text Language", "Limited to what your game files contain.", Choice);
		lang.names.push_back("Automatic");
		std::vector<std::string> codes = { "" };
		for (auto& l : game_languages())
		{
			lang.names.push_back(game_language_name(l));
			codes.push_back(l.substr(2));
		}
		lang.get = [codes](const Settings& s) {
			for (size_t i = 0; i < codes.size(); i++)
				if (codes[i] == s.language)
					return (float)i;
			return 0.0f;
		};
		lang.set = [codes](Settings& s, float v) { s.language = codes[(size_t)v]; };
		const auto folders = voice_folders();
		Option& voice = add("voice_language", Gameplay, "Language", "Voice Language", "Limited to the voice files you have.", Choice);
		voice.names.push_back("Same as Text");
		std::vector<std::string> spoken = { "" };
		for (auto& l : folders)
		{
			std::string name = game_language_name(l);
			if (l == "EUfr")
				name = "French";
			voice.names.push_back(name);
			spoken.push_back(l);
		}
		voice.get = [spoken](const Settings& s) {
			const auto it = std::find(spoken.begin(), spoken.end(), s.voice_language);
			return it == spoken.end() ? 0.0f : (float)(it - spoken.begin());
		};
		voice.set = [spoken](Settings& s, float v) { s.voice_language = spoken[(size_t)v]; };
		static const std::vector<std::string> menu_codes = { "", "en", "fr", "es", "de", "it", "nl", "ru", "ja" };
		Option& menu = add("menu_language", Gameplay, "Language", "Menu Language", "The language of this menu and its notes.", Choice);
		menu.names = { "Same as Text", "English", "Français", "Español", "Deutsch", "Italiano", "Nederlands", "Русский", "日本語" };
		menu.get = [](const Settings& s) {
			const auto it = std::find(menu_codes.begin(), menu_codes.end(), s.menu_language);
			return it == menu_codes.end() ? 0.0f : (float)(it - menu_codes.begin());
		};
		menu.set = [](Settings& s, float v) { s.menu_language = menu_codes[(size_t)v]; };
	}

	void build_access()
	{
		const char* v = "Accessibility";
		percent("text_size", Gameplay, v, "Text Size", "Enlarges speech and sign boxes together with their words.", &Settings::text_size, { 85, 100, 115, 130, 150 });
		range("ui_size", Gameplay, v, "Menu Scale", "Also changes the notes this program shows.", &Settings::ui_size, 80, 150, 5, "%.0f%%");
		toggle("menu_remember", Gameplay, v, "Remember Last Page", "Off always starts on the first page.", &Settings::menu_remember);

		const char* s = "Information";
		toggle("enemy_health", Gameplay, s, "Enemy Health Numbers", "A counter for the enemy in front of you.", &Settings::enemy_health);
		toggle("link_health", Gameplay, s, "Link Health Numbers", "Counted in quarter hearts.", &Settings::link_health);
		toggle("korok_sensor", Gameplay, s, "Korok Sensor", "Lets you set the Sheikah Sensor to Koroks you have not met.", &Settings::korok_sensor);

		const char* t = "Toggle Controls";
		toggle("toggle_zl", Gameplay, t, "Toggle ZL", "Shield and lock-on: one press raises it, another lowers it.", &Settings::toggle_zl);
		toggle("toggle_zr", Gameplay, t, "Toggle ZR", "Bow: one press draws, another fires.", &Settings::toggle_zr);
		toggle("toggle_run", Gameplay, t, "Toggle Sprint", "One press keeps Link running until he stops or you press again.", &Settings::toggle_run);
		const std::vector<std::string> modes = { "On", "Off", "Hold" };
		choice("guard_crouch", Gameplay, t, "Crouch While Guarding", "What the crouch button does behind a raised shield. Hold asks for a longer press.", &Settings::guard_crouch, modes);
		choice("guard_scope", Gameplay, t, "Scope While Guarding", "What the scope button does behind a raised shield. Hold asks for a longer press.", &Settings::guard_scope, modes);
	}

	void build_cheats()
	{
		const char* l = "Link";
		toggle("infinite_hearts", Cheats, l, "Infinite Hearts", "Link takes no damage. Your number of hearts stays the same.", &Settings::infinite_hearts, kCheat);
		toggle("infinite_stamina", Cheats, l, "Infinite Stamina", "Climb, swim and run without using stamina.", &Settings::infinite_stamina, kCheat);
		toggle("infinite_arrows", Cheats, l, "Infinite Arrows", "Shooting does not use up arrows.", &Settings::infinite_arrows, kCheat);
		choice("arrow_speed", Cheats, l, "Arrow Draw Speed", "How fast Link draws the bow.", &Settings::arrow_speed,
			{ "Disable Bow", "0.5x", "0.75x", "1x (Default)", "1.5x", "2x", "3x", "10x", "20x", "40x" }, kCheat, { 0, 50, 75, 100, 150, 200, 300, 1000, 2000, 4000 });
		choice("weapon_wear", Cheats, l, "Durability", "How long weapons, bows and shields last. Burning and throwing them still breaks them.", &Settings::durability,
			{ "One Hit", "x1 (Default)", "x1.5", "x2", "x3", "x4", "x5", "x10", "Unbreakable" }, kCheat, { 100000, 100, 67, 50, 33, 25, 20, 10, 0 });

		const char* a = "Champion Abilities";
		const char* ah = "Use it as often as you like, once you have the ability.";
		toggle("infinite_urbosa", Cheats, a, "Infinite Urbosa's Fury", ah, &Settings::infinite_urbosa, kCheat);
		toggle("infinite_revali", Cheats, a, "Infinite Revali's Gale", ah, &Settings::infinite_revali, kCheat);
		toggle("infinite_daruk", Cheats, a, "Infinite Daruk's Protection", ah, &Settings::infinite_daruk, kCheat);
		toggle("infinite_mipha", Cheats, a, "Infinite Mipha's Grace", ah, &Settings::infinite_mipha, kCheat);

		const char* c = "Motorcycle";
		toggle("infinite_motorcycle", Cheats, c, "Infinite Motorcycle Energy", "The Master Cycle Zero never runs out of fuel.", &Settings::infinite_motorcycle, kCheat);
		toggle("motorcycle_everywhere", Cheats, c, "Spawn Motorcycle in All Regions", "Also call the Master Cycle Zero in the Gerudo Desert and in Eldin.", &Settings::motorcycle_everywhere, kCheat);

		const char* o = "Other";
		toggle("infinite_amiibo", Cheats, o, "Infinite amiibo", "Scan the same amiibo more than once a day.", &Settings::infinite_amiibo, kCheat);
		toggle("stamps", Cheats, o, "9999 Map Stamps Limit", "Raises the limit of 100 stamps on the map. The original game may refuse a save that holds more than 100.", &Settings::more_stamps, kCheat);

		const char* m = "Master Mode Options";
		toggle("master_no_one_hit", Cheats, m, "1-Hit-Kill Protection", "Strong attacks leave Link a sliver of health, as in Normal Mode.", &Settings::master_no_one_hit, kCheat);
		toggle("master_no_stun_lock", Cheats, m, "No Ganon Stun Lock", "Ganon cannot be stunned over and over.", &Settings::master_no_stun_lock, kCheat);
		toggle("master_regen", Cheats, m, "Health Regeneration", "Enemies heal when you leave them alone.", &Settings::master_regen, kCheat);
		toggle("master_random_fire", Cheats, m, "Randomized Guardian Fire Timing", "Guardians vary the moment they fire.", &Settings::master_random_fire, kCheat);
		choice("master_damage", Cheats, m, "1.5x Damage Multiplier", "Who hits Link harder in Master Mode. Bosses includes Tests of Strength.", &Settings::master_damage,
			{ "Bosses (Default)", "All Enemies", "Disabled" }, kCheat);
		toggle("master_short_notice", Cheats, m, "Shorter Enemy Notice", "Enemies notice Link sooner.", &Settings::master_short_notice, kCheat);

		const char* p = "Prevent Random Spawns";
		toggle("no_yiga", Cheats, p, "Prevent Yiga Clan Spawns", "Yiga members no longer appear at random.", &Settings::no_yiga, kCheat);
		toggle("no_skeletons", Cheats, p, "Prevent Skeleton Spawns", "Stalkoblins, Stalmoblins and Stalizalfos no longer rise at night.", &Settings::no_skeletons, kCheat);
		toggle("no_keese", Cheats, p, "Prevent Keese Spawns", "Keese no longer appear at random.", &Settings::no_keese, kCheat);
		toggle("no_chuchus", Cheats, p, "Prevent Chuchu Spawns", "Chuchus no longer appear at random.", &Settings::no_chuchus, kCheat);
		toggle("no_octoroks", Cheats, p, "Prevent Octorok Spawns", "Octoroks no longer appear at random.", &Settings::no_octoroks, kCheat);
		toggle("no_lizalfos", Cheats, p, "Prevent Lizalfos Spawns", "Lizalfos no longer appear at random.", &Settings::no_lizalfos, kCheat);
		toggle("no_animals", Cheats, p, "Prevent Animal Spawns", "Animals, insects and fish no longer appear at random.", &Settings::no_animals, kCheat);
	}

	void build_rest()
	{
		const char* sv = "Save Data";
		action("save_backup", Saves, sv, "Create Backup", "Copies the save folder.", "Back up", [] {
			const std::string name = saves_backup("manual");
			set_status(s_save_status, name.empty() ? "Nothing to back up yet." : "Backed up as " + name + ".");
		}).status = [] { return get_status(s_save_status, ""); };
		toggle("save_backups", Saves, sv, "Automatic Backups", "One at every start of the game. The last 5 stay.", &Settings::save_backups);
		toggle("archive_manual_saves", Saves, sv, "Archive Manual Saves", "Each save you make yourself is archived instead of overwritten. Autosaves are not.", &Settings::retain_saves);
		toggle("archive_on_load_screen", Saves, sv, "Show Archived Saves", "Lists the archived ones next to the normal slots.", &Settings::native_save_history);
		action("save_import", Saves, sv, "Import Save", "Pick a Cemu save folder or a SaveMii dump. The save you have now is backed up first. It takes its place when the game loads.",
			"Choose folder...", [] { SDL_ShowOpenFolderDialog(import_picked, nullptr, nullptr, nullptr, false); });
		action("save_other", Saves, sv, "Use Other Copy's Save", "Another copy of Sheikah Recomp on this PC has a save. This brings it here with its settings. The save you have now is backed up first.",
			"Bring over", [] { set_status(s_save_status, saves_take_other_copy()); }).visible = [] {
				static const bool found = !saves_other_copy().empty();
				return found;
			};
		action("save_export", Saves, sv, "Export Save", "Copies your save to a folder, laid out for Cemu and SaveMii.", "Choose folder...",
			[] { SDL_ShowOpenFolderDialog(export_picked, nullptr, nullptr, nullptr, false); });
		action("save_folder", Saves, sv, "Save Folder", "Opens the folder with your save files.", "Open", [] { open_folder(saves_folder()); });
		action("save_dir", Saves, sv, "Custom Save Folder", "Keeps the saves of the Main profile in a folder of your choice, such as one on another drive. A save already in that folder is loaded. Your saves are not moved.",
			"Choose folder...", [] { SDL_ShowOpenFolderDialog(save_dir_picked, nullptr, nullptr, nullptr, false); }).status = [] { return settings().save_dir; };
		s_options.back().enabled = [] { return saves_profile().empty(); };
		action("save_dir_reset", Saves, sv, "Reset Save Folder", "Goes back to the save folder inside the data folder.", "Reset", [] {
			set_status(s_save_status, saves_change_folder({}));
		}).visible = [] { return !settings().save_dir.empty(); };
		action("backup_folder", Saves, sv, "Backup Folder", "Opens the folder with your backups.", "Open", [] { open_folder(saves_backup_root()); });

		choice("extended_memory", Mods, "Memory", "Extended Memory", "Gives the game about 3 GB of memory instead of its own 1 GB, for HD textures, big mods and long draw distances. Automatic turns it on with 12 GB of RAM or more.",
			&Settings::more_memory, { "Automatic", "On", "Off" });

		action("mod_add", Mods, "Add Mods", "Add Mod", "A zip, 7z, rar or bnp file. You can also drop a file or folder on the game window.", "Choose file...",
			pick_mod_file).status = mods_said;
		action("mod_fetch", Mods, "Add Mods", "Download UKMM File", "Downloads the file named above from github.com and then adds the mod. It is kept for the next UKMM package.", "Download", mods_add_allow)
			.visible = mods_add_waits;
		action("mod_add_folder", Mods, "Add Mods", "Add Mod Folder", "For mods you have already unpacked. The folder is copied.", "Choose folder...",
			[] { SDL_ShowOpenFolderDialog(mod_picked, nullptr, nullptr, nullptr, false); });
		action("mods_folder", Mods, "Add Mods", "Mods Folder", "One folder per mod. Game files go in content, DLC files in aoc. .ips and .pchtxt patches and code mods made for Cemu work as they are.",
			"Open", mods_open_folder);
		action("mods_refresh", Mods, "Add Mods", "Refresh Mods", "For mods you put in the folder yourself. The list is read again.", "Refresh", mods_refresh);

		const char* g = "General";
		toggle("console", Tools, g, "Console", "The key below Esc opens it in the game. Type help for the commands.", &Settings::console);
		toggle("companion", Tools, g, "Map App Server", "Programs on this PC can follow Link's position. Read-only, and closed to other devices.",
			&Settings::companion).status = [] {
			return settings().companion ? "127.0.0.1:" + std::to_string(settings().companion_port) : std::string();
		};
		action("steam", Tools, g, "Add to Steam", "Puts the game in your Steam library. Close Steam first. Steam's own list is backed up.", "Add", [] {
			std::string said;
			steam_add(said);
			set_status(s_steam_status, said);
		}).status = [] { return get_status(s_steam_status, ""); };
		action("report", Tools, g, "Create Bug Report", "Makes a zip with the log, your settings and your PC's details for a bug report. Your saves and game files are not in it.", "Create", [] {
			std::string said;
			problem_report(said);
			set_status(s_report_status, said);
		}).status = [] { return get_status(s_report_status, ""); };
		action("shot_folder", Tools, g, "Screenshots Folder", "Pictures from F12 and the free camera.", "Open", [] { open_folder(ActiveSettings::GetUserDataPath() / "screenshots"); });
		action("user_folder", Tools, g, "Data Folder", "Settings, saves, screenshots, shader cache and log.", "Open", [] { open_folder(ActiveSettings::GetUserDataPath()); });
		action("hide_loading", Tools, g, "Hide Loading Screen", "Shows the game now.", "Hide now", boot_dismiss).visible = [] { return !boot_loading_done() && !start_screen_open(); };

		const char* st = "Start Screen";
		toggle("start_first", Tools, st, "Show Start Screen", "Off starts the game directly.", &Settings::start_first);
		choice("start_picture", Tools, st, "Start Screen Background", "The picture behind the start screen and while the game loads, from the next start. A splash.png or splash.jpg of yours in the data folder always comes first.",
			&Settings::start_picture, { "Sheikah Recomp", "Random Screenshot", "Last Save" });
		toggle("boot_picture", Tools, st, "Loading Screen Picture", "Off keeps the loading screen plain.", &Settings::loading_screen);

		const char* sh = "Shaders";
		toggle("precompile", Tools, sh, "Precompile Shaders", "At a start when some are missing, translates and compiles every shader of the game, so none stutters the first time it is drawn.",
			&Settings::precompile);
		static bool again = false;
		Option& pre = action("precompile_now", Tools, sh, "Rebuild Shaders", "Makes every shader again at the next start. Use it if the picture has shader errors.", "", [] { again = shaders_ask_again(); });
		pre.refresh = [](std::vector<std::string>& names) { names = { again ? "At the next start" : shaders_precompiled().empty() ? "Never done" : "Do it again" }; };
		pre.status = [] { const std::string t = shaders_precompiled(); return t.empty() ? t : "Done: " + t; };
	}

	void note_words()
	{
		const char* file = getenv("SHEIKAH_WORDS_DUMP");
		if (!file)
			return;
		std::ofstream f(file, std::ios::app | std::ios::binary);
		for (auto& o : s_options)
		{
			f << o.section << '\n' << o.label << '\n' << o.help << '\n';
			for (auto& n : o.names)
				f << n << '\n';
		}
	}

	void build()
	{
		if (!s_options.empty())
			return;
		s_options.reserve(240);
		build_video();
		build_advanced();
		build_color();
		build_hdr();
		build_audio();
		build_controls();
		build_gameplay();
		build_language();
		build_access();
		build_cheats();
		build_rest();
		note_words();
	}

	bool matches(const Option& o, const std::string& q)
	{
		const std::string hay = words_lower(o.label + " " + o.section + " " + kPageNames[o.page] + " " + o.help + " " + tr(o.label) + " " + tr(o.section) + " " + tr(o.help));
		for (size_t p = 0; p < q.size();)
		{
			size_t e = q.find(' ', p);
			if (e == std::string::npos)
				e = q.size();
			if (e > p && hay.find(q.substr(p, e - p)) == std::string::npos)
				return false;
			p = e + 1;
		}
		return true;
	}

	bool changed_from_default(const Option& o)
	{
		if (o.text)
			return settings().*o.text != defaults().*o.text;
		if (!o.get || o.id == "preset" || o.id == "color_preset" || o.id == "hdr_preset")
			return false;
		return std::abs(o.get(settings()) - o.get(defaults())) > 0.001f;
	}

	std::string value_name(const Option& o, const Settings& s)
	{
		if (o.text)
			return s.*o.text;
		if (!o.get)
			return {};
		const float v = o.get(s);
		if (o.kind == Toggle)
			return v > 0.5f ? "On" : "Off";
		if (o.kind == Choice)
			return v >= 0 && (size_t)v < o.names.size() ? o.names[(size_t)v] : "Custom";
		char b[32];
		snprintf(b, sizeof b, o.fmt.c_str(), v);
		return b;
	}

	void reset_option(const Option& o)
	{
		if (o.text)
			settings().*o.text = defaults().*o.text;
		else if (o.set)
			o.set(settings(), o.get(defaults()));
		mark_dirty();
	}

	void first_row_focus()
	{
		if (!s_focus_first)
			return;
		s_focus_first = false;
		ImGui::FocusItem();
		if (g_ui_input_source == 1 || s_by_keys)
			ImGui::GetCurrentContext()->NavCursorVisible = true;
		s_by_keys = false;
	}

	void section(const std::string& name)
	{
		s_sections_next.push_back(name);
		if (s_jumped == name)
		{
			s_jumped.clear();
			s_focus_first = true;
		}
		if (s_jump == name)
		{
			s_jumped = std::exchange(s_jump, {});
			ImGui::SetScrollFromPosY(ImGui::GetCursorScreenPos().y - ImGui::GetWindowPos().y, 0);
		}
		if (s_section_now.empty() || ImGui::GetCursorScreenPos().y < ImGui::GetWindowPos().y + ImGui::GetFrameHeight() * 2)
			s_section_now = name;
		kit::section(name.c_str());
	}

	bool draw_sections()
	{
		if (s_sections.size() < 4)
			return false;
		const float gap = ImGui::GetFontSize() * 0.4f, right = ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX();
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetFontSize() * 0.42f, ImGui::GetFontSize() * 0.22f));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, gap));
		float x = ImGui::GetCursorPosX();
		for (size_t i = 0; i < s_sections.size(); i++)
		{
			const float w = ImGui::CalcTextSize(tr(s_sections[i].c_str())).x + ImGui::GetStyle().FramePadding.x * 2;
			if (i && x + w <= right)
				ImGui::SameLine();
			else if (i)
				x = ImGui::GetCursorPosX();
			x += w + gap;
			const bool here = s_sections[i] == s_section_now;
			ImGui::PushStyleColor(ImGuiCol_Button, here ? kit::accent_v(0.22f) : kit::text_v(0.05f));
			if (ImGui::Button(tr(s_sections[i].c_str())))
			{
				s_jump = s_sections[i];
				s_by_keys = ImGui::GetIO().NavVisible;
			}
			ImGui::PopStyleColor();
		}
		ImGui::PopStyleVar(2);
		return true;
	}

	void draw_option(Option& o)
	{
		Settings& s = settings();
		const bool enabled = !o.enabled || o.enabled();
		const float em = ImGui::GetFontSize();
		const float value_w = o.kind == Toggle ? em * 3.0f : o.kind == Action ? em * 8.5f : em * 14.5f;
		if (o.kind == Text)
		{
			const kit::Row r = kit::row_begin(o.id.c_str(), o.label.c_str(), enabled, changed_from_default(o), value_w);
			first_row_focus();
			if (r.focused || r.hovered)
				s_help_next = &o;
			const ImVec2 back = ImGui::GetCursorScreenPos();
			ImGui::SetCursorScreenPos(ImVec2(r.v0.x, r.mid() - ImGui::GetFrameHeight() / 2));
			ImGui::SetNextItemWidth(r.v1.x - r.v0.x);
			ImGui::BeginDisabled(!enabled);
			char b[128];
			snprintf(b, sizeof b, "%s", (s.*o.text).c_str());
			ImGui::PushID(o.id.c_str());
			if (r.activated)
				ImGui::ActivateItemByID(ImGui::GetID("##text"));
			ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
			if (ImGui::InputText("##text", b, sizeof b))
			{
				s.*o.text = b;
				mark_dirty();
			}
			ImGui::PopItemFlag();
			ImGui::PopID();
			ImGui::EndDisabled();
			ImGui::SetCursorScreenPos(back);
			ImGui::Dummy(ImVec2(0, 0));
			if (r.reset)
				reset_option(o);
			return;
		}
		const kit::Row r = kit::row_begin(o.id.c_str(), o.label.c_str(), enabled, changed_from_default(o), value_w);
		first_row_focus();
		if (r.focused || r.hovered)
			s_help_next = &o;
		switch (o.kind)
		{
		case Toggle:
			if (kit::row_toggle(r, o.get(s) > 0.5f))
			{
				o.set(s, o.get(s) > 0.5f ? 0.0f : 1.0f);
				mark_dirty();
			}
			break;
		case Choice:
		{
			if (o.refresh)
				o.refresh(o.names);
			int v = (int)o.get(s);
			if (kit::row_choice(r, o.names, v, nullptr, o.offered))
			{
				o.set(s, (float)v);
				mark_dirty();
			}
			break;
		}
		case Range:
		{
			float v = o.get(s);
			if (kit::row_range(r, v, o.lo, o.hi, o.step, o.fmt.c_str()))
			{
				o.set(s, v);
				mark_dirty();
			}
			break;
		}
		case Action:
			if (o.refresh)
				o.refresh(o.names);
			kit::row_value(r, o.names[0], r.hovered || r.focused ? kit::accent_v() : kit::text_v(0.92f), true);
			if (r.activated && o.action)
				o.action();
			break;
		default: break;
		}
		if (r.reset && o.set)
			reset_option(o);
		if (o.status)
			if (const std::string t = o.status(); !t.empty())
			{
				ImGui::Indent(ImGui::GetStyle().FramePadding.x * 1.4f);
				kit::wrapped(t.c_str(), kit::text_v(0.7f));
				ImGui::Unindent(ImGui::GetStyle().FramePadding.x * 1.4f);
			}
	}

	void draw_options(const std::function<bool(const Option&)>& want, bool page_names)
	{
		std::string last;
		for (auto& o : s_options)
		{
			if (!want(o) || (o.visible && !o.visible()))
				continue;
			const std::string head = page_names ? std::string(tr(kPageNames[o.page])) + "  /  " + tr(o.section) : o.section;
			if (head != last)
				page_names ? kit::section(head.c_str()) : section(head);
			last = head;
			draw_option(o);
		}
	}

	struct LoadedWith
	{
		std::string card, language, voice, profile;
	};
	std::optional<LoadedWith> s_loaded;

	std::vector<std::string> reload_reasons()
	{
		std::vector<std::string> r;
		if (!s_loaded)
			return r;
		const Settings& s = settings();
		if (menu_other_card())
			r.push_back("graphics card");
		if (scene_memory_changed())
			r.push_back("extended memory");
		if (mods_changed())
			r.push_back("mods");
		if (game_language() != s_loaded->language)
			r.push_back("text language");
		if (s.voice_language != s_loaded->voice)
			r.push_back("voice language");
		if (saves_import_pending())
			r.push_back("imported save");
		if (s.save_profile != s_loaded->profile)
			r.push_back("save profile");
		else if (saves_folder_changed())
			r.push_back("save folder");
		return r;
	}

	void bind_cell(const std::string& text, CaptureKind kind, int button, int slot, float w, bool enabled = true)
	{
		const bool capturing = input_capture_pending() == kind && s_capture_btn == button && s_capture_slot == slot;
		ImGui::PushID(slot + (kind == CaptureKind::Pad ? 10 : 0));
		ImGui::BeginDisabled(!enabled);
		if (kit::button((kit::fit(tr(capturing ? "Press..." : text), w - 8) + "###bind").c_str(), ImVec2(w, 0), capturing))
		{
			input_begin_capture(kind, button, slot);
			s_capture_btn = button;
			s_capture_slot = slot;
		}
		ImGui::EndDisabled();
		ImGui::PopID();
	}

	void draw_bindings()
	{
		static const char* const kButtons[PB_COUNT] = { "Confirm", "Cancel", "Hero's Path", "Sort / Sensor", "Tab Left", "Tab Right",
			"Tab Left 2", "Tab Right 2", "Inventory", "Map", "Select Rune", "Magnesis Pull", "Select Shield",
			"Select Weapon", "", "Zoom" };
		static const char* const kSticks[MK_COUNT] = { "Move Forward", "Move Backward", "Move Left", "Move Right", "Look Up", "Look Down", "Look Left", "Look Right", "Walk",
			"Mouse Tilt (Hold)", "Tilt Forward", "Tilt Backward", "Tilt Left", "Tilt Right", "Twist Left", "Twist Right", "Reset Tilt",
			"Previous Category", "Next Category", "Console", "Show Durability", "Previous Weapon", "Next Weapon" };
		Settings& s = settings();
		const float w = ImGui::GetContentRegionAvail().x, gap = ImGui::GetStyle().ItemSpacing.x;
		const float cell = std::floor((w * 0.74f - gap * 4) / 4), x0 = ImGui::GetCursorPosX();
		auto header = [&](const char* title) {
			kit::section(title);
			int col = 0;
			for (const char* t : { "Action", "Key", "Second key", "Controller", "Second button" })
			{
				if (col)
					ImGui::SameLine(x0 + w * 0.26f + (cell + gap) * (col - 1));
				ImGui::TextColored(kit::text_v(0.6f), "%s", tr(t));
				col++;
			}
		};
		auto line = [&](int at, const char* name, int* key, int* key2, int* pad, int* pad2) {
			ImGui::PushID(at);
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(kit::fit(tr(name), w * 0.25f).c_str());
			int col = 0;
			for (int* v : { key, key2, pad, pad2 })
			{
				if (v)
				{
					ImGui::SameLine(x0 + w * 0.26f + (cell + gap) * col);
					bind_cell(col < 2 ? settings_scancode_name(*v) : settings_pad_name(*v), col < 2 ? CaptureKind::Key : CaptureKind::Pad, at, col & 1, cell);
				}
				col++;
			}
			ImGui::PopID();
		};
		auto button = [&](int b) { line(b, kButtons[b], &s.keys[b][0], &s.keys[b][1], &s.pad[b], &s.pad2[b]); };
		auto stick = [&](int k) { line(PB_COUNT + k, kSticks[k], &s.stick_keys[k], nullptr, k < MK_WALK || k == MK_CONSOLE || k >= MK_ITEM_PREV ? nullptr : &s.stick_pads[k], nullptr); };
		section("Key Bindings");
		kit::wrapped("Pick a cell, then press the new key or button. Esc cancels, Delete leaves a key empty.", kit::text_v(0.7f));
		header("Gameplay");
		for (int id = 0; id < kActions; id++)
			if (const char* name = action_name(id))
				line(PB_COUNT + MK_COUNT + id, name, &s.act_keys[id][0], &s.act_keys[id][1], &s.act_pads[id][0], &s.act_pads[id][1]);
		header("Menus");
		for (int b : { PB_PLUS, PB_MINUS, PB_UP, PB_LEFT, PB_RIGHT, PB_DOWN, PB_A, PB_B, PB_X, PB_Y, PB_L, PB_R, PB_ZL, PB_ZR, PB_R3 })
			button(b);
		for (int k : { MK_SUBTAB_PREV, MK_SUBTAB_NEXT, MK_DURABILITY, MK_CONSOLE })
			stick(k);
		header("Movement and Camera");
		for (int k : { MK_ITEM_PREV, MK_ITEM_NEXT })
			stick(k);
		for (int k = 0; k <= MK_LEVEL; k++)
			stick(k);
		ImGui::Spacing();
		if (kit::button("Reset All Bindings"))
		{
			s.reset_input_defaults();
			mark_dirty();
		}
	}

	bool value_row(const std::string& id, const std::string& label, const std::string& button, bool enabled = true)
	{
		const kit::Row r = kit::row_begin(id.c_str(), label.c_str(), enabled, false, ImGui::GetFontSize() * 8.5f);
		first_row_focus();
		kit::row_value(r, button, r.hovered || r.focused ? kit::accent_v() : kit::text_v(0.92f), true);
		return r.activated;
	}

	void draw_profiles()
	{
		static char name[48] = {};
		static std::string note;
		Settings& s = settings();
		kit::section("Profiles");
		kit::wrapped("Each profile has its own save and backups. Another one is used when the game loads.", kit::text_v(0.7f));
		std::vector<std::string> names = { "Main" };
		for (auto& p : saves_profiles())
			names.push_back(p);
		int at = 0;
		for (size_t i = 1; i < names.size(); i++)
			if (names[i] == s.save_profile)
				at = (int)i;
		const kit::Row r = kit::row_begin("profile", "Profile", true, false, ImGui::GetFontSize() * 14.5f);
		if (kit::row_choice(r, names, at))
		{
			s.save_profile = at ? names[at] : "";
			mark_dirty();
		}
		if (value_row("profile_folder", "Profile Folder", "Open"))
			open_folder(saves_profile_folder(s.save_profile));
		ImGui::Indent(ImGui::GetStyle().FramePadding.x * 1.4f);
		ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
		ImGui::InputTextWithHint("##newprofile", tr("Name of a new profile"), name, sizeof name);
		ImGui::SameLine();
		const bool empty = kit::button("New Profile");
		ImGui::SameLine();
		const bool copy = kit::button("Copy Profile");
		if (empty || copy)
		{
			const std::string want = name[0] ? name : "Profile " + std::to_string(names.size() + 1);
			const std::string made = saves_profile_create(want, copy);
			note = made.empty() ? "That name is taken or cannot be used." : "Made " + made + ". It is used when the game loads.";
			if (!made.empty())
			{
				s.save_profile = made;
				name[0] = 0;
				mark_dirty();
			}
		}
		static std::string other, sure;
		names.erase(std::remove_if(names.begin(), names.end(), [](const std::string& n) { return n == "Main" || n == saves_profile(); }), names.end());
		if (!names.empty())
		{
			auto it = std::find(names.begin(), names.end(), other);
			int pick = it == names.end() ? 0 : (int)(it - names.begin());
			other = names[pick];
			ImGui::Unindent(ImGui::GetStyle().FramePadding.x * 1.4f);
			const kit::Row o = kit::row_begin("otherprofile", "Manage Profile", true, false, ImGui::GetFontSize() * 14.5f);
			if (kit::row_choice(o, names, pick))
			{
				other = names[pick];
				sure.clear();
			}
			ImGui::Indent(ImGui::GetStyle().FramePadding.x * 1.4f);
			if (kit::button("Rename"))
			{
				const std::string made = saves_profile_rename(other, name);
				note = made.empty() ? "Type the new name above first. It must not be taken." : other + " is now called " + made + ".";
				if (!made.empty())
				{
					if (s.save_profile == other)
						s.save_profile = made;
					other = made;
					name[0] = 0;
					mark_dirty();
				}
			}
			ImGui::SameLine();
			if (kit::button(sure == other ? "Yes, delete it###delprofile" : "Delete###delprofile"))
			{
				if (sure != other)
				{
					sure = other;
					note = "This deletes the saves and backups of " + other + ". They go to the Recycle Bin.";
				}
				else
				{
					note = saves_profile_delete(other) ? other + " is in the Recycle Bin." : other + " could not be deleted.";
					if (s.save_profile == other)
						s.save_profile = saves_profile();
					sure.clear();
					mark_dirty();
				}
			}
		}
		if (!note.empty())
			kit::wrapped(note.c_str(), kit::text_v(0.7f));
		ImGui::Unindent(ImGui::GetStyle().FramePadding.x * 1.4f);
	}

	void draw_backup_list(const char* title, const std::filesystem::path& root, const char* none, std::vector<std::string>& names, Clock::time_point& read)
	{
		if (Clock::now() - read > std::chrono::seconds(2))
		{
			read = Clock::now();
			names.clear();
			std::error_code ec;
			for (auto& e : std::filesystem::directory_iterator(root, ec))
				if (e.is_directory(ec))
					names.push_back(_pathToUtf8(e.path().filename()));
			std::sort(names.rbegin(), names.rend());
		}
		kit::section(title);
		if (names.empty())
			kit::wrapped(none, kit::text_v(0.7f));
		for (auto& n : names)
		{
			std::string shown = n.substr(0, 19);
			if (shown.size() == 19)
			{
				shown[10] = ' ';
				shown[13] = shown[16] = ':';
			}
			if (n.size() > 20)
			{
				std::string why = n.substr(20);
				std::replace(why.begin(), why.end(), '_', ' ');
				shown += "   " + why;
			}
			const kit::Row r = kit::row_begin((title + n).c_str(), shown.c_str(), true, false, ImGui::GetFontSize() * 8.5f);
			kit::row_value(r, "Restore", r.hovered || r.focused ? kit::accent_v() : kit::text_v(0.92f), true);
			if (r.activated)
			{
				const std::string result = saves_stage_import(root / _utf8ToPath(n));
				set_status(s_save_status, saves_import_pending() ? "The backup from " + shown.substr(0, 19) +
					" is used when the game loads. The save you have now is backed up first." : result);
			}
		}
	}

	void draw_slots()
	{
		static std::vector<SaveSlot> slots, kept;
		static Clock::time_point read{};
		if (Clock::now() - read > std::chrono::seconds(3))
		{
			read = Clock::now();
			slots = saves_slots();
			kept = saves_checkpoints();
		}
		auto when = [](const SaveSlot& s) {
			char t[32];
			const time_t at = (time_t)s.saved;
			strftime(t, sizeof t, "%Y-%m-%d %H:%M", gmtime(&at));
			return std::string(t);
		};
		auto about = [](const SaveSlot& s) {
			std::string t = s.place;
			for (const std::string& more : { s.region == s.place ? std::string() : s.region, std::string(s.master ? "Master Mode" : ""), std::string(s.automatic ? "Autosave" : ""), play_time(s.seconds) })
				if (!more.empty())
					t += (t.empty() ? "" : "   ") + more;
			return t;
		};
		auto look = [&](const kit::Row& r, const SaveSlot& s) {
			if (r.hovered || r.focused)
			{
				s_picture_next = s.picture;
				s_picture_low = ImGui::GetItemRectMin().y < ImGui::GetWindowPos().y + ImGui::GetWindowSize().y * 0.5f;
				s_help = nullptr;
			}
		};
		kit::section("Archived Saves");
		const std::string chosen = saves_chosen_checkpoint();
		if (kept.empty())
			kit::wrapped("No manual saves kept yet.", kit::text_v(0.7f));
		else
			kit::wrapped(chosen.empty() ? "Choose a checkpoint, then load any save of the same difficulty: the checkpoint opens in its place. Your slots stay as they are."
				: "Now open Continue on the title screen or System, Load in the game, and pick any save.", chosen.empty() ? kit::text_v(0.7f) : kit::accent_v());
		for (auto& s : kept)
		{
			const kit::Row r = kit::row_begin(("kept" + s.id).c_str(), (when(s) + "   " + about(s)).c_str(), true, false, ImGui::GetFontSize() * 8.5f);
			kit::row_value(r, s.id == chosen ? "Picked" : "Load", s.id == chosen || r.hovered || r.focused ? kit::accent_v() : kit::text_v(0.92f), true);
			look(r, s);
			if (r.activated)
				saves_choose_checkpoint(s.id);
		}
		kit::section("Save Slots");
		if (slots.empty())
			kit::wrapped("No saves yet.", kit::text_v(0.7f));
		else
		{
			const auto last = std::max_element(slots.begin(), slots.end(), [](auto& a, auto& b) { return a.saved < b.saved; });
			const kit::Row r = kit::row_begin("total", "Total Play Time", true, false, ImGui::GetFontSize() * 8.5f);
			kit::row_value(r, play_time(last->seconds), kit::text_v(0.92f), false);
		}
		for (auto& s : slots)
		{
			const kit::Row r = kit::row_begin(("slot" + std::to_string(s.slot)).c_str(), ("Slot " + std::to_string(s.slot) + "   " + about(s)).c_str(), true, false, ImGui::GetFontSize() * 11);
			kit::row_value(r, when(s), kit::text_v(0.92f), false);
			look(r, s);
		}
	}

	void draw_picture(ImVec2 corner, float top)
	{
		static std::filesystem::path shown;
		static ImTextureID tex = nullptr;
		static float shape = 1;
		if (s_picture_next.empty())
			return;
		if (shown != s_picture_next)
		{
			shown = s_picture_next;
			if (tex)
				g_renderer->DeleteTexture(tex);
			tex = nullptr;
			LoadingImage img;
			if (picture_read(shown, img))
			{
				tex = g_renderer->GenerateTexture(img.rgb, { img.w, img.h });
				shape = (float)img.h / img.w;
			}
		}
		if (tex)
		{
			const float w = ImGui::GetFontSize() * 17;
			ImGui::GetForegroundDrawList()->AddImage(tex, ImVec2(corner.x - w, s_picture_low ? corner.y - w * shape : top), ImVec2(corner.x, s_picture_low ? corner.y : top + w * shape));
		}
	}

	void draw_saves()
	{
		static std::vector<std::string> backups;
		static Clock::time_point backups_read{};
		draw_profiles();
		draw_backup_list("Backups", saves_backup_root(), "No backups yet.", backups, backups_read);
		draw_slots();
	}

	bool s_ask_remove = false;

	void draw_confirm(const char* id, const char* text, const char* yes, const std::function<void()>& fn, const char* other = nullptr, const std::function<void()>& other_fn = {})
	{
		ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize / 2.0f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
		if (!ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings))
			return;
		ImGui::TextUnformatted(tr(text));
		ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y));
		const ImVec2 bs(ImGui::GetFontSize() * (other ? 10 : 7), 0);
		if (kit::button("Cancel", bs) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
			ImGui::CloseCurrentPopup();
		ImGui::SetItemDefaultFocus();
		ImGui::SameLine();
		if (other)
		{
			if (kit::button(other, bs))
			{
				ImGui::CloseCurrentPopup();
				menu_flush_settings(true);
				other_fn();
			}
			ImGui::SameLine();
		}
		if (kit::button(yes, bs, true))
		{
			ImGui::CloseCurrentPopup();
			menu_flush_settings(true);
			fn();
		}
		ImGui::EndPopup();
	}
	const ModInfo* find_mod(const std::string& id)
	{
		for (auto& m : mods_info())
			if (m.id == id)
				return &m;
		return nullptr;
	}

	void draw_mods()
	{
		static std::string removing;
		Settings& s = settings();
		section("Installed Mods");
		if (s.mods.empty())
			kit::wrapped("No mods yet.", kit::text_v(0.7f));
		else
		{
			kit::wrapped("Mods that change the same file are combined when the game starts. Where two want different things, the lower one wins.", kit::text_v(0.7f));
			for (const bool on : { true, false })
			{
				if (!on)
					ImGui::SameLine();
				if (kit::button(on ? "Enable All" : "Disable All"))
				{
					for (auto& m : s.mods)
						m.second = on;
					mark_dirty();
				}
			}
		}
		int from = -1, to = -1;
		for (int i = 0; i < (int)s.mods.size(); i++)
		{
			auto& [id, on] = s.mods[i];
			const ModInfo* m = find_mod(id);
			if (!m)
				continue;
			ImGui::PushID(id.c_str());
			const std::string label = std::to_string(i + 1) + ".  " + m->name + (m->version.empty() || m->name.find(m->version) != std::string::npos ? "" : "  " + m->version);
			const kit::Row r = kit::row_begin("mod", label.c_str(), m->problem.empty(), false, ImGui::GetFontSize() * 3.0f);
			if (kit::row_toggle(r, on && m->problem.empty()))
			{
				on = !on;
				mark_dirty();
			}
			if (m->problem.empty() && on)
				for (const ModOption& o : m->options)
				{
					int now = mod_option_chosen(*m, o);
					ImGui::PushID(o.group.c_str());
					kit::Row line = kit::row_begin("option", ("      " + o.label).c_str(), true, false, ImGui::GetFontSize() * 14.5f);
					if (kit::row_choice(line, o.names, now))
					{
						mod_option_choose(*m, o, now);
						mark_dirty();
					}
					ImGui::PopID();
				}
			ImGui::Indent(ImGui::GetStyle().FramePadding.x * 1.4f);
			ImGui::BeginDisabled(i == 0);
			if (ImGui::SmallButton(tr("Move Up")))
				from = i, to = i - 1;
			ImGui::EndDisabled();
			ImGui::SameLine();
			ImGui::BeginDisabled(i + 1 == (int)s.mods.size());
			if (ImGui::SmallButton(tr("Move Down")))
				from = i, to = i + 1;
			ImGui::EndDisabled();
			ImGui::SameLine();
			if (ImGui::SmallButton(tr("Folder")))
				open_folder(_utf8ToPath(m->folder));
			ImGui::SameLine();
			if (ImGui::SmallButton(tr("Remove")))
				removing = id, s_ask_remove = true;
			std::string what;
			auto part = [&](const std::string& t) { what += (what.empty() ? "" : ", ") + t; };
			if (!m->author.empty())
				part(trf("by {0}", { m->author }));
			if (m->enabled && m->content_files)
				part(tr(std::to_string(m->content_files) + (m->content_files == 1 ? " game file" : " game files")));
			if (m->enabled && m->aoc_files)
				part(tr(std::to_string(m->aoc_files) + (m->aoc_files == 1 ? " DLC file" : " DLC files")));
			if (m->code_patches || !m->patch_pack.empty() || !m->packs.empty())
				part(tr("code patches"));
			if (!what.empty())
			{
				ImGui::SameLine();
				ImGui::TextColored(kit::text_v(0.65f), "%s", what.c_str());
			}
			if (!m->description.empty())
				kit::wrapped(m->description.c_str(), kit::text_v(0.65f));
			if (!m->problem.empty())
				kit::wrapped(m->problem.c_str(), kit::bad_v());
			if (!m->warning.empty())
				kit::wrapped(m->warning.c_str(), kit::warn_v());
			for (auto& [other, n] : m->joined)
				kit::wrapped(trf(n == 1 ? "{0} file combined with {1}." : "{0} files combined with {1}.", { std::to_string(n), other }).c_str(), kit::text_v(0.65f));
			if (m->clashes)
				kit::wrapped((std::to_string(m->clashes) + (m->clashes == 1 ? " value in them is" : " values in them are") + " also changed by a mod above. This mod's are used.").c_str(), kit::text_v(0.65f));
			for (auto& [other, n] : m->wins_over)
				kit::wrapped(trf(n == 1 ? "Replaces {0} file of {1}, which cannot be combined." : "Replaces {0} files of {1}, which cannot be combined.", { std::to_string(n), other }).c_str(), kit::warn_v());
			for (auto& [other, n] : m->loses_to)
				kit::wrapped(trf("{1} replaces {0} of its files, which cannot be combined.", { std::to_string(n), other }).c_str(), kit::warn_v());
			ImGui::Unindent(ImGui::GetStyle().FramePadding.x * 1.4f);
			ImGui::PopID();
		}
		if (from >= 0)
		{
			std::swap(s.mods[from], s.mods[to]);
			mark_dirty();
		}
		if (std::exchange(s_ask_remove, false))
			ImGui::OpenPopup("remove");
		draw_confirm("remove", ("Remove " + removing + "? It goes to the Recycle Bin.").c_str(), "Remove", [] { mods_remove(removing); });
		kit::section("Note");
		kit::wrapped("Mods are made by other people and are not checked here. Back up your saves before you try one, and turn mods off before you report a bug.", kit::text_v(0.7f));
	}

	void draw_about()
	{
		section("Shortcuts");
		static const char* const keys[][2] = { { "F1, Guide, or hold - and +", "This menu" }, { "Home, or both sticks", "Free camera" }, { "F2", "Toggle mouse capture" }, { "F10", "FPS counter" },
			{ "F5", "30 FPS lock" }, { "F11", "Fullscreen" }, { "F12", "Screenshot" }, { "Left Alt (hold)", "Free the mouse" } };
		const float x = ImGui::GetCursorPosX() + ImGui::GetStyle().FramePadding.x * 1.4f;
		for (auto& k : keys)
		{
			ImGui::SetCursorPosX(x);
			ImGui::TextUnformatted(tr(k[0]));
			ImGui::SameLine(x + ImGui::GetFontSize() * 14);
			ImGui::TextColored(kit::text_v(0.7f), "%s", tr(k[1]));
		}
		section("About");
		ImGui::Indent(ImGui::GetStyle().FramePadding.x * 1.4f);
		kit::wrapped("Breath of the Wild (Wii U v1.5.0), recompiled to native code. Graphics use Cemu's Latte layer (MPL-2.0) on Vulkan. Not affiliated "
			"with Nintendo. NVIDIA DLSS and Reflex are technologies of NVIDIA Corporation. AMD FidelityFX (MIT). Intel XeSS, copyright Intel Corporation, under Intel's "
			"XeSS licence. Colour tables from FreshLUTs (CC0). Notices are in THIRD_PARTY_NOTICES.md.", kit::text_v(0.7f));
		ImGui::Unindent(ImGui::GetStyle().FramePadding.x * 1.4f);
	}

	float video_memory_estimate()
	{
		const Settings& s = settings();
		static const float up[] = { 0.77f, 0.67f, 0.59f, 0.5f, 1.0f, 0.33f, 1.0f }, shadow[] = { 0, 0, 0.1f, 0.35f, 1.4f };
		const ImVec2 size = ImGui::GetIO().DisplaySize;
		const float side = s.upscaler ? up[std::clamp(s.upscale_quality, 0, 6)] : s.render_scale / 100.0f;
		const float area = size.x * size.y / (1280.0f * 720.0f) * side * side;
		float gb = 0.83f + 0.07f * area + shadow[std::clamp(s.shadow_res, 0, 4)];
		gb += s.frame_gen ? 0.15f : 0.0f;
		if (s.rt && sheikah_rt_supported())
			gb += 0.65f + (s.rt_offscreen ? 0.17f : 0.0f) + (s.rt_resolution ? 0.09f : 0.045f) * area;
		return gb;
	}

	void draw_video_memory()
	{
		static float used = 0, budget = 0, total = 0;
		static Clock::time_point read{};
		if (Clock::now() - read > std::chrono::milliseconds(500))
		{
			read = Clock::now();
			if (!sheikah_video_memory(used, budget, total))
				used = 0;
		}
		if (used <= 0 || budget <= 0)
			return;
		char b[128];
		if (start_screen_open())
		{
			const float need = video_memory_estimate();
			const bool much = need > budget * 0.9f;
			snprintf(b, sizeof b, much ? "Video memory in the game: about %.1f of %.1f GB. Near the limit: lower the resolution or the shadows if the game stutters."
				: "Video memory in the game: about %.1f of %.1f GB", need, budget);
			kit::wrapped(b, much ? kit::warn_v() : kit::text_v(0.7f));
			return;
		}
		const bool full = used > budget * 0.92f;
		snprintf(b, sizeof b, full ? "Video memory: %.1f of %.1f GB. Almost full: lower the resolution or the shadows if the game stutters."
			: "Video memory with these settings: %.1f of %.1f GB", used, budget);
		kit::wrapped(b, full ? kit::warn_v() : kit::text_v(0.7f));
	}

	void draw_amiibo()
	{
		static std::vector<AmiiboFigure> figures;
		static Clock::time_point read{};
		static char find[48] = {};
		static std::string series;
		if (Clock::now() - read > std::chrono::seconds(5))
		{
			read = Clock::now();
			figures = amiibo_figures();
		}
		Settings& s = settings();
		auto choose = [&](const std::string& key) {
			s.amiibo_reader = key;
			amiibo_choose(key);
			mark_dirty();
		};
		const auto on = std::find_if(figures.begin(), figures.end(), [&](const AmiiboFigure& f) { return !s.amiibo_reader.empty() && f.key == s.amiibo_reader; });
		const bool chosen = on != figures.end();
		if (value_row("reader", "Current amiibo", chosen ? on->name : "None") && chosen)
			choose("");
		if (chosen && amiibo_saved(*on) && value_row("reset", "Reset amiibo Data", "Reset"))
			amiibo_reset(*on);
		if (value_row("folder", "amiibo Folder", "Open"))
			open_folder(_utf8ToPath(amiibo_folder()));
		kit::wrapped(figures.empty() ? "No figure dumps yet. Put your own dumps (.bin) in the amiibo folder, then choose one here."
			: "The game's amiibo rune finds the figure on the reader. Your dump files are never changed.", kit::text_v(0.7f));
		if (figures.empty())
			return;
		std::vector<std::string> all = { "" };
		for (auto& f : figures)
			if (f.series != all.back() && !f.series.empty())
				all.push_back(f.series);
		if (std::find(all.begin(), all.end(), series) == all.end())
			series.clear();
		section("Figures");
		ImGui::SetNextItemWidth(ImGui::GetFontSize() * 18);
		ImGui::InputTextWithHint("##find", tr("Search figures"), find, sizeof find);
		if (all.size() > 1 && value_row("series", "Series", series.empty() ? "All" : series))
			series = all[(std::find(all.begin(), all.end(), series) - all.begin() + 1) % all.size()];
		if (value_row("none", "None", chosen ? "" : "Placed"))
			choose("");
		const std::string q = words_lower(find);
		for (size_t i = 0; i < figures.size(); i++)
		{
			const AmiiboFigure& f = figures[i];
			if ((!series.empty() && f.series != series) || (!q.empty() && words_lower(f.series + " " + f.name).find(q) == std::string::npos))
				continue;
			ImGui::PushID((int)i);
			if (value_row("figure", f.name, f.key == s.amiibo_reader ? "Placed" : f.series.empty() ? "Choose" : f.series))
				choose(f.key);
			ImGui::PopID();
		}
	}

	void draw_files()
	{
		static std::atomic<uint64_t> bytes{ 0 };
		static std::atomic<bool> counted{ false };
		static const GamePaths paths = game_paths();
		static const bool counting = [] {
			std::thread([] {
				std::error_code ec;
				for (auto& dir : { paths.base, paths.update, paths.dlc })
					if (!dir.empty())
						for (auto it = std::filesystem::recursive_directory_iterator(dir, std::filesystem::directory_options::skip_permission_denied, ec); it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
							if (it->is_regular_file(ec))
								bytes += it->file_size(ec);
				counted = true;
			}).detach();
			return true;
		}();
		(void)counting;
		section("Game Files");
		const struct { const char *label, *none; const std::filesystem::path& dir; } rows[] = { { "Game", "Not found", paths.base }, { "Update 1.5.0", "Not found", paths.update },
			{ "DLC", "Not set up", paths.dlc } };
		for (auto& r : rows)
			if (value_row(r.label, r.label, r.dir.empty() ? r.none : "Open folder", !r.dir.empty()))
				open_folder(r.dir);
		kit::wrapped((counted ? fmt::format("{:.1f} GB in all. The game reads these folders and never changes them.", bytes / 1e9) : std::string("Counting the files...")).c_str(), kit::text_v(0.7f));
		if (!paths.builder.empty() && value_row("setup", "Change Game Files", "Open Builder"))
			open_file(paths.builder);
	}

	void draw_page(int page)
	{
		if (page == Graphics)
			draw_video_memory();
		draw_options([page](const Option& o) { return o.page == page; }, false);
		if (page <= Controls || page == Cheats)
		{
			ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y));
			if (kit::button("Reset Page"))
			{
				for (auto& o : s_options)
					if (o.page == page && o.set && o.id != "preset" && o.id != "color_preset" && o.id != "hdr_preset")
						o.set(settings(), o.get(defaults()));
				if (page == Graphics)
					hardware_recommend(settings());
				mark_dirty();
			}
		}
		switch (page)
		{
		case Controls: draw_bindings(); break;
		case Gameplay: draw_amiibo(); break;
		case Saves: draw_saves(); break;
		case Mods: draw_mods(); break;
		case Tools:
			draw_files();
			section("Benchmark");
			bench_page_draw();
			draw_about();
			break;
		default: break;
		}
	}

	void draw_results()
	{
		const std::string q = words_lower(s_search);
		bool any = false;
		for (auto& o : s_options)
			any |= matches(o, q) && (!o.visible || o.visible());
		const bool keys = matches(Option{ "", Controls, "Buttons", "Key bindings remap keyboard controller", "" }, q);
		if (any)
			draw_options([&q](const Option& o) { return matches(o, q); }, true);
		if (keys)
		{
			kit::section("Key Bindings");
			const kit::Row r = kit::row_begin("goto_keys", "Key Bindings", true, false, ImGui::GetFontSize() * 8.5f);
			kit::row_value(r, "Open", r.hovered || r.focused ? kit::accent_v() : kit::text_v(0.92f), true);
			if (r.activated)
			{
				s_search[0] = 0;
				s_page_request = Controls;
				s_jump = "Key Bindings";
			}
		}
		if (!any && !keys)
			kit::wrapped("Nothing found. Try another word, such as shadow, camera or save.", kit::text_v(0.7f));
	}

	void draw_help()
	{
		const Option* o = s_help;
		if (!o)
		{
			kit::wrapped("Pick a setting to see what it does.", kit::text_v(0.55f));
			return;
		}
		kit::wrapped(o->help.c_str(), kit::text_v(0.9f));
		std::string tags;
		auto tag = [&](const std::string& t) { tags += (tags.empty() ? "" : "     ") + tr(t); };
		if (changed_from_default(*o))
		{
			const std::string plain = value_name(*o, defaults());
			tags = trf("Default: {0}", { tr(plain.substr(0, plain.find(" (Default)"))) });
		}
		if ((o->flags & kGpu) && (o->flags & kCpu))
			tag("Uses CPU and GPU");
		else if (o->flags & kGpu)
			tag("Uses GPU");
		else if (o->flags & kCpu)
			tag("Uses CPU");
		if (o->flags & kCheat)
			tag("Cheat");
		if (!tags.empty())
			ImGui::TextColored(kit::accent_v(0.9f), "%s", tags.c_str());
	}

	void draw_keyboard_popup()
	{
		if (s_open_keys)
		{
			ImGui::OpenPopup("keys");
			s_open_keys = false;
		}
		static bool was_open = false;
		const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
		ImGui::SetNextWindowPos(ImVec2(wp.x + ws.x - ImGui::GetStyle().WindowPadding.x, wp.y + ImGui::GetFrameHeight() * 2.2f), ImGuiCond_Always, ImVec2(1, 0));
		const bool open = ImGui::BeginPopup("keys");
		if (was_open && !open)
		{
			s_focus_first = true;
			s_help = nullptr;
		}
		was_open = open;
		if (!open)
			return;
		const float k = ImGui::GetFrameHeight() * 1.2f;
		ImGui::TextUnformatted(s_search[0] ? s_search : tr("Search settings"));
		const char* letters = "abcdefghijklmnopqrstuvwxyz0123456789";
		for (int i = 0; letters[i]; i++)
		{
			char t[2] = { letters[i], 0 };
			if (i % 10)
				ImGui::SameLine(0, 4);
			if (ImGui::Button(t, ImVec2(k, k)) && strlen(s_search) + 1 < sizeof s_search)
				strcat(s_search, t);
		}
		ImGui::SameLine(0, 4);
		if (ImGui::Button(tr("Space"), ImVec2(k * 2 + 4, k)) && strlen(s_search) + 1 < sizeof s_search)
			strcat(s_search, " ");
		ImGui::SameLine(0, 4);
		if (ImGui::Button(tr("Del"), ImVec2(k * 2 + 4, k)) && s_search[0])
			s_search[strlen(s_search) - 1] = 0;
		if (kit::button("Done", ImVec2(-1, 0), true))
			ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
	}

	float pad_badge(ImDrawList* dl, ImVec2 at, float h, const char* name)
	{
		ImFont* font = ImGui::GetFont();
		const bool round = name[1] == 0 && strchr("ABXY", name[0]);
		const float fs = h * 0.74f, w = round ? h : h * 1.28f;
		const ImVec2 mid(at.x + w * 0.5f, at.y + h * 0.5f), end(at.x + w, at.y + h * 0.92f);
		const ImU32 body = kit::col(kit::text_v(0.92f)), ink = kit::col(ImVec4(0.03f, 0.06f, 0.08f, 1.0f));
		if (round)
			dl->AddCircleFilled(mid, h * 0.5f, body, 32);
		else
			dl->AddRectFilled(ImVec2(at.x, at.y + h * 0.08f), end, body, h * 0.36f, name[0] == 'L' ? ImDrawFlags_RoundCornersTopLeft : ImDrawFlags_RoundCornersTopRight);
		const ImVec2 size = font->CalcTextSizeA(fs, FLT_MAX, 0, name);
		for (float dx : { 0.0f, h * 0.035f })
			dl->AddText(font, fs, ImVec2(mid.x - size.x * 0.5f + dx, mid.y - size.y * 0.5f), ink, name);
		return w;
	}

	void hint_pad(std::initializer_list<const char*> names, const char* text)
	{
		const float em = ImGui::GetFontSize(), h = em * 1.18f;
		for (const char* name : names)
		{
			const ImVec2 at = ImGui::GetCursorScreenPos();
			const float w = pad_badge(ImGui::GetWindowDrawList(), ImVec2(at.x, at.y + (ImGui::GetTextLineHeight() - h) * 0.5f), h, name);
			ImGui::Dummy(ImVec2(w, ImGui::GetTextLineHeight()));
			ImGui::SameLine(0, em * 0.3f);
		}
		ImGui::TextColored(kit::text_v(0.7f), "%s", tr(text));
		ImGui::SameLine(0, em * 1.1f);
	}

	void hint_key(const char* key, const char* text)
	{
		ImGui::TextColored(kit::accent_v(0.95f), "%s", tr(key));
		ImGui::SameLine(0, ImGui::GetFontSize() * 0.35f);
		ImGui::TextColored(kit::text_v(0.7f), "%s", tr(text));
		ImGui::SameLine(0, ImGui::GetFontSize() * 1.1f);
	}
}

bool menu_other_card()
{
	static const std::string first = settings().graphics_card;
	return settings().graphics_card != first;
}

void menu_game_loads()
{
	const Settings& s = settings();
	s_loaded = LoadedWith{ s.graphics_card, game_language(), s.voice_language, s.save_profile };
}

void menu_preset(Settings& s, int level) { apply_preset(s, level); }

std::string menu_preset_name(const Settings& s)
{
	const int i = current_preset(s);
	return i < kPresetCount ? kPresets[i].name : "Custom";
}

void menu_preset_named(Settings& s, const std::string& name)
{
	for (int i = 0; i < kPresetCount; i++)
		if (name == kPresets[i].name)
			apply_preset(s, i);
}

void menu_opened(int page)
{
	s_search[0] = 0;
	s_focus_first = true;
	s_help = nullptr;
	if (page < 0 && !settings().menu_remember)
		s_page = Graphics;
	if (page >= 0 && page < PageCount)
		s_page = page;
}

void menu_flush_settings(bool force)
{
	if (!s_dirty || ImGui::IsAnyItemActive())
		return;
	if (force || Clock::now() - s_dirty_since > std::chrono::milliseconds(600))
	{
		s_dirty = false;
		settings_changed();
	}
}

std::atomic<bool> g_menu_console{false};

void menu_draw(ImFont* brand, float scale)
{
	const bool open = overlay_settings_open();
	ImGuiIO& io = ImGui::GetIO();
	const float dt = std::clamp(io.DeltaTime, 0.0f, 0.1f);
	s_anim = std::clamp(s_anim + (open ? dt / 0.14f : -dt / 0.10f), 0.0f, 1.0f);
	g_ui_wants_text = open && io.WantTextInput;
	if (s_anim <= 0.0f)
	{
		if (!open)
			g_menu_console = false;
		return;
	}
	if (g_menu_console)
	{
		console_draw(s_anim, open);
		return;
	}
	build();
	s_scale = scale;
	const float k = s_anim * s_anim * (3 - 2 * s_anim);
	const ImVec2 size = io.DisplaySize;
	const bool clear = settings().transparent_menu && s_page == Graphics;
	if (!clear)
		ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), size, IM_COL32(0, 0, 0, (int)(k * 130)));
	ImGui::SetNextWindowBgAlpha(clear ? 0.45f : ImGui::GetStyle().Colors[ImGuiCol_WindowBg].w);
	const ImVec2 wsize(std::min(size.x * 0.96f, 1120.0f * scale), std::min(size.y * 0.94f, 730.0f * scale));
	ImGui::SetNextWindowPos(size / 2.0f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
	ImGui::SetNextWindowSize(wsize, ImGuiCond_Always);
	ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
		ImGuiWindowFlags_NoScrollWithMouse;
	if (!open)
		flags |= ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav;
	if (s_focus_first)
		ImGui::SetNextWindowFocus();
	ImGui::PushStyleVar(ImGuiStyleVar_Alpha, k);
	if (ImGui::Begin("Sheikah Recomp menu", nullptr, flags))
	{
		const ImGuiStyle& st = ImGui::GetStyle();
		const float em = ImGui::GetFontSize();
		const bool pad = g_ui_input_source == 1;
		const bool typing = io.WantTextInput;
		const bool capture = input_capture_pending() != CaptureKind::None;
		const bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
		if (!popup && !typing)
			for (ImGuiKey key : { ImGuiKey_GamepadFaceLeft, ImGuiKey_GamepadFaceUp, ImGuiKey_PageUp, ImGuiKey_PageDown })
				ImGui::SetKeyOwner(key, ImGui::GetID("keys_used_here"));

		ImGui::PushFont(brand);
		const float brand_fs = em * 1.7f;
		const ImVec2 bp = ImGui::GetCursorScreenPos();
		ImGui::PopFont();
		ImGui::GetWindowDrawList()->AddText(brand, brand_fs, bp, kit::col(kit::text_v()), "Sheikah Recomp");
		const float head_h = std::max(brand_fs, ImGui::GetFrameHeight());
		const float sw = std::min(em * 15.0f, wsize.x * 0.42f);
		ImGui::SetCursorScreenPos(ImVec2(ImGui::GetWindowPos().x + wsize.x - st.WindowPadding.x - sw, bp.y));
		ImGui::SetNextItemWidth(sw);
		if (s_focus_search)
		{
			ImGui::ActivateItemByID(ImGui::GetID("##search"));
			s_focus_search = false;
		}
		ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
		const bool searched = ImGui::InputTextWithHint("##search", tr(pad ? "Search settings" : "Search settings (Ctrl+F)"), s_search, sizeof s_search,
			ImGuiInputTextFlags_EscapeClearsAll);
		ImGui::PopItemFlag();
		if (pad && !s_search[0] && !typing)
		{
			const float h = em * 1.18f;
			const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
			pad_badge(ImGui::GetWindowDrawList(), ImVec2(hi.x - st.FramePadding.x - h, (lo.y + hi.y - h) * 0.5f), h, "X");
		}
		if (searched)
			s_help = nullptr;
		if (!typing && !popup && !capture)
		{
			if (ImGui::IsKeyPressed(ImGuiKey_F, false) && io.KeyCtrl)
				s_focus_search = true;
			if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceUp, false))
				s_open_keys = true;
			const int turn = (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_PageDown, false)) -
				(ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_PageUp, false));
			s_by_keys |= turn != 0;
			if (turn)
				s_page_request = (s_page + turn + PageCount) % PageCount;
		}
		draw_keyboard_popup();
		if (s_page_request >= 0)
		{
			s_page = s_page_request;
			s_sections.clear();
			s_page_request = -1;
			s_search[0] = 0;
			s_focus_first = true;
			s_help = nullptr;
		}

		ImGui::SetCursorScreenPos(ImVec2(bp.x, bp.y + head_h + st.ItemSpacing.y * 1.4f));
		const float body_h = ImGui::GetContentRegionAvail().y;
		const float side_w = std::min(em * 9.2f, wsize.x * 0.24f);
		const float item_h = std::min(ImGui::GetFrameHeight() * 1.12f, (body_h - ImGui::GetFrameHeight() * 2.6f - st.ItemSpacing.y * 3) / PageCount);
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(st.ItemSpacing.x, std::round(item_h * 0.06f)));
		ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
		ImGui::BeginChild("side", ImVec2(side_w, body_h), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar);
		for (int i = 0; i < PageCount; i++)
			if (kit::nav_item(kPageNames[i], i == s_page && !s_search[0], side_w, item_h))
				s_page_request = i;
		ImGui::SetCursorPosY(body_h - ImGui::GetFrameHeight() * 2 - st.ItemSpacing.y);
		if (kit::button(start_screen_open() ? "Back" : "Resume", ImVec2(side_w, 0), true))
			overlay_set_menu(false);
		ImGui::SetCursorPosY(body_h - ImGui::GetFrameHeight());
		s_ask_quit |= kit::button("Quit Game", ImVec2(side_w, 0));
		ImGui::EndChild();
		ImGui::PopItemFlag();
		ImGui::PopStyleVar();
		ImGui::SameLine(0, st.ItemSpacing.x * 1.8f);
		ImGui::BeginGroup();
		const float line = ImGui::GetTextLineHeightWithSpacing();
		const float foot_h = ImGui::GetTextLineHeight() + st.ItemSpacing.y;
		const float help_h = line * (wsize.x < em * 45 ? 4.2f : 3.2f) + st.ItemSpacing.y;
		const float page_top = ImGui::GetCursorPosY();
		if (!s_search[0] && draw_sections())
			ImGui::SetCursorPosY(ImGui::GetCursorPosY() + st.ItemSpacing.y * 0.5f);
		const float page_h = std::max(line * 3, body_h - help_h - foot_h - st.ItemSpacing.y * 2 - (ImGui::GetCursorPosY() - page_top));
		s_help_next = nullptr;
		ImGui::BeginChild("page", ImVec2(0, page_h), ImGuiChildFlags_NavFlattened);
		{
			static int shown = -1;
			static std::string shown_search;
			if (shown != s_page || shown_search != s_search)
				ImGui::SetScrollY(0);
			shown = s_page;
			s_section_now.clear();
			shown_search = s_search;
			if (s_search[0])
				draw_results();
			else
				draw_page(s_page);
			s_focus_first = false;
			s_sections = std::move(s_sections_next);
			s_sections_next.clear();
		}
		ImGui::EndChild();
		if (s_help_next)
			s_help = s_help_next;
		const ImVec2 hp = ImGui::GetCursorScreenPos();
		ImGui::GetWindowDrawList()->AddLine(hp, ImVec2(hp.x + ImGui::GetContentRegionAvail().x, hp.y), kit::col(kit::text_v(0.12f)));
		ImGui::SetCursorPosY(ImGui::GetCursorPosY() + st.ItemSpacing.y);
		ImGui::BeginChild("help", ImVec2(0, help_h - st.ItemSpacing.y), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar);
		draw_help();
		ImGui::EndChild();
		draw_picture(ImVec2(ImGui::GetWindowPos().x + wsize.x - st.WindowPadding.x * 2, hp.y - st.ItemSpacing.y), hp.y - page_h);
		s_picture_next.clear();
		const auto reasons = reload_reasons();
		bool ask_reload = false;
		if (!reasons.empty())
		{
			std::string t = tr("Load the game again to use:");
			for (size_t i = 0; i < reasons.size(); i++)
				t += (i ? ", " : " ") + tr(reasons[i]);
			ImGui::TextColored(kit::warn_v(), "%s", t.c_str());
			ImGui::SameLine();
			ask_reload = ImGui::SmallButton(tr("Load Now"));
		}
		else if (pad)
		{
			hint_pad({ "A" }, "select");
			hint_pad({ "B" }, "close");
			hint_pad({ "Y" }, "reset");
			hint_pad({ "L", "R" }, "page");
			ImGui::NewLine();
		}
		else
		{
			hint_key("Enter", "select");
			hint_key("Esc", "close");
			hint_key("Del", "reset");
			hint_key("PgUp PgDn", "page");
			ImGui::NewLine();
		}
		ImGui::EndGroup();
		if (std::exchange(s_ask_quit, false))
			ImGui::OpenPopup("quit");
		if (ask_reload)
			ImGui::OpenPopup("reload");
		if (start_screen_open())
			draw_confirm("quit", "Close Sheikah Recomp?", "Quit", platform_request_quit);
		else
			draw_confirm("quit", "Quit the game? Progress since your last save is lost.", "Close it", platform_request_quit, "To the start screen", [] { platform_request_restart(true); });
		draw_confirm("reload", "Load the game again now? Progress since your last save is lost.", "Load Now", [] { platform_request_restart(); });

		const bool back = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
		if (open && back && !popup && !s_popup_before && !s_active_before && !typing && !capture)
		{
			if (s_search[0])
			{
				s_search[0] = 0;
				s_focus_first = true;
			}
			else
				overlay_set_menu(false);
		}
		if (open && ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false) && !popup && !capture)
			overlay_set_menu(false);
		s_popup_before = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
		s_active_before = ImGui::IsAnyItemActive();
	}
	ImGui::End();
	ImGui::PopStyleVar();
}
