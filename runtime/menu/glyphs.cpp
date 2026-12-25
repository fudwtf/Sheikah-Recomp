#include "glyphs.h"
#include "icon_shapes.h"
#include "game/pad_plan.h"
#include "input/actions.h"
#include "game/world_data.h"

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_mouse.h>
#include <atomic>
#include <bit>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <vector>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "imstb_truetype.h"

const uint8_t* platform_resource(const char* name);

glyphs::Ink glyphs::lettering(const std::string& text, float cap)
{
	static const auto font = []() -> std::optional<stbtt_fontinfo> {
		stbtt_fontinfo f;
		const uint8_t* file = platform_resource("GLYPHFONT");
		if (file && stbtt_InitFont(&f, file, stbtt_GetFontOffsetForIndex(file, 0)))
			return f;
		return std::nullopt;
	}();
	Ink line;
	if (!font || text.empty())
		return line;
	int left, bottom, right, top;
	stbtt_GetCodepointBox(&*font, 'E', &left, &bottom, &right, &top);
	const float scale = cap / std::max(top, 1);
	std::vector<std::pair<int, Ink>> letters;
	std::vector<int> tops;
	float pen = 0;
	int above = 0, below = 0;
	for (size_t i = 0; i < text.size(); i++)
	{
		const int letter = (uint8_t)text[i], next = i + 1 < text.size() ? (uint8_t)text[i + 1] : 0;
		Ink one;
		int x, y, advance, bearing;
		if (uint8_t* drawn = stbtt_GetCodepointBitmap(&*font, 0, scale, letter, &one.w, &one.h, &x, &y))
		{
			one.v.assign(drawn, drawn + size_t(one.w) * one.h);
			stbtt_FreeBitmap(drawn, nullptr);
			above = std::max(above, -y);
			below = std::max(below, y + one.h);
			tops.push_back(-y);
			letters.emplace_back(int(pen + 0.5f) + x, std::move(one));
		}
		stbtt_GetCodepointHMetrics(&*font, letter, &advance, &bearing);
		pen += scale * (advance + (next ? stbtt_GetCodepointKernAdvance(&*font, letter, next) : 0));
	}
	if (letters.empty())
		return line;
	const int start = letters.front().first;
	for (const auto& [x, one] : letters)
		line.w = std::max(line.w, x - start + one.w);
	line.h = above + below;
	line.v.resize(size_t(line.w) * line.h);
	for (size_t i = 0; i < letters.size(); i++)
		for (int y = 0; y < letters[i].second.h; y++)
			for (int x = 0; x < letters[i].second.w; x++)
			{
				const int to_x = letters[i].first - start + x, to_y = above - tops[i] + y;
				if (to_x >= 0)
					line.v[size_t(to_y) * line.w + to_x] |= letters[i].second.v[size_t(y) * letters[i].second.w + x];
			}
	return line;
}

namespace
{
	using namespace icon;

	constexpr uint8_t kNorth = 1, kSouth = 2, kWest = 4, kEast = 8, kEveryWay = 15;

	enum class Part : uint8_t { Button, FaceLetter, Arrows, MoveStick, LookStick };
	struct Sign
	{
		uint16_t code;
		Part part;
		uint8_t value;
	};
	constexpr Sign kSigns[] = {
		{ 0xE040, Part::Button, PB_A }, { 0xE041, Part::Button, PB_B }, { 0xE042, Part::Button, PB_X }, { 0xE043, Part::Button, PB_Y },
		{ 0xE044, Part::Button, PB_L }, { 0xE045, Part::Button, PB_R }, { 0xE046, Part::Button, PB_ZL }, { 0xE047, Part::Button, PB_ZR },
		{ 0xE049, Part::Arrows, kEveryWay }, { 0xE04B, Part::Button, PB_PLUS }, { 0xE04C, Part::Button, PB_MINUS },
		{ 0xE050, Part::MoveStick, kSouth }, { 0xE051, Part::LookStick, kSouth }, { 0xE052, Part::MoveStick, kNorth }, { 0xE053, Part::LookStick, kNorth },
		{ 0xE054, Part::MoveStick, kWest | kEast }, { 0xE055, Part::LookStick, kWest | kEast }, { 0xE056, Part::Button, PB_L3 }, { 0xE057, Part::Button, PB_R3 },
		{ 0xE058, Part::MoveStick, kEast }, { 0xE059, Part::LookStick, kEast }, { 0xE05A, Part::MoveStick, kWest }, { 0xE05B, Part::LookStick, kWest },
		{ 0xE05D, Part::LookStick, kNorth | kSouth }, { 0xE05E, Part::MoveStick, kEveryWay }, { 0xE05F, Part::LookStick, kEveryWay },
		{ 0xE060, Part::Arrows, kNorth }, { 0xE061, Part::Arrows, kSouth }, { 0xE062, Part::Arrows, kWest }, { 0xE063, Part::Arrows, kEast },
		{ 0xE064, Part::Arrows, kNorth | kSouth }, { 0xE065, Part::Arrows, kWest | kEast },
		{ (uint16_t)kLetterCodes[0], Part::FaceLetter, PB_A }, { (uint16_t)kLetterCodes[1], Part::FaceLetter, PB_B },
		{ (uint16_t)kLetterCodes[2], Part::FaceLetter, PB_X }, { (uint16_t)kLetterCodes[3], Part::FaceLetter, PB_Y },
	};

	const Sign* sign_of(int code)
	{
		const auto it = std::find_if(std::begin(kSigns), std::end(kSigns), [&](const Sign& s) { return s.code == code; });
		return it == std::end(kSigns) ? nullptr : it;
	}

	constexpr uint8_t kWays[4] = { kNorth, kSouth, kWest, kEast };
	constexpr int kTurns[4] = { 0, 2, 3, 1 };
	constexpr int kArrowButtons[4] = { PB_UP, PB_DOWN, PB_LEFT, PB_RIGHT };
	int lone_way(uint8_t ways)
	{
		const auto it = std::find(std::begin(kWays), std::end(kWays), ways);
		return it == std::end(kWays) ? -1 : int(it - kWays);
	}

	struct Frame
	{
		float x = 0, y = 0, height = 0, width = 0;
	};

	class Drawing
	{
	  public:
		Drawing(int w, int h, Frame where) : m_w(w), m_h(h), m_where(where), m_cover(size_t(w) * h) {}

		float half_width() const { return m_where.width / m_where.height / 2; }
		uint8_t at(int x, int y) const { return uint8_t(m_cover[size_t(y) * m_w + x] * 255 + 0.5f); }

		template <typename A> void add(const A& shape)
		{
			paint(shape, [](float was, float ink) { return was + ink - was * ink; });
		}
		template <typename A> void carve(const A& shape)
		{
			paint(shape, [](float was, float ink) { return was - was * ink; });
		}
		void carve_text(const std::string& text, float cap, float room, float y = 0)
		{
			glyphs::Ink ink = glyphs::lettering(text, cap * m_where.height);
			if (ink.w > room * m_where.height)
				ink = glyphs::lettering(text, cap * m_where.height * room * m_where.height / ink.w);
			const int left = (int)std::lround(m_where.x - ink.w / 2.0f), top = (int)std::lround(m_where.y + y * m_where.height - ink.h / 2.0f);
			for (int j = std::max(0, -top); j < ink.h && top + j < m_h; j++)
				for (int i = std::max(0, -left); i < ink.w && left + i < m_w; i++)
					m_cover[size_t(top + j) * m_w + left + i] *= 1 - ink.v[size_t(j) * ink.w + i] / 255.0f;
		}

	  private:
		int m_w, m_h;
		Frame m_where;
		std::vector<float> m_cover;

		template <typename A, typename Mix> void paint(const A& shape, Mix mix)
		{
			const float unit = 1 / m_where.height;
			size_t i = 0;
			for (int y = 0; y < m_h; y++)
				for (int x = 0; x < m_w; x++, i++)
				{
					const float outside = shape((x + 0.5f - m_where.x) * unit, (y + 0.5f - m_where.y) * unit) * m_where.height;
					if (outside < 0.5f)
						m_cover[i] = mix(m_cover[i], std::min(1.0f, 0.5f - outside));
				}
		}
	};

	auto pointer(float size) { return facets<3>({ { { 0, -size }, { size, size * 0.6f }, { -size, size * 0.6f } } }); }

	void round_button(Drawing& d, const std::string& text)
	{
		d.add(disc(0, 0, 0.5f));
		d.carve_text(text, text.size() > 1 ? 0.33f : 0.47f, 0.74f);
	}
	void shoulder_button(Drawing& d, const std::string& text)
	{
		const float half = std::min(d.half_width(), 0.54f);
		d.add(slab(0, 0, half, 0.34f, 0.13f));
		d.carve_text(text, 0.36f, half * 2 - 0.2f);
	}

	void cross(Drawing& d, uint8_t ways)
	{
		const auto whole = slab(0, 0, 0.47f, 0.17f, 0.04f) | slab(0, 0, 0.17f, 0.47f, 0.04f);
		if (ways == kEveryWay)
		{
			d.add(whole);
			d.carve(rim(disc(0, 0, 0.11f), 0.02f));
			return;
		}
		d.add(whole & rim(whole, 0.05f));
		for (int i = 0; i < 4; i++)
			if (ways & kWays[i])
				d.add(placed(slab(0, -0.32f, 0.17f, 0.15f, 0.04f), 0, 0, 1, kTurns[i]));
	}
	void split_cross(Drawing& d, uint8_t ways)
	{
		const auto arm = facets<5>({ { { -0.15f, -0.47f }, { 0.15f, -0.47f }, { 0.15f, -0.25f }, { 0, -0.1f }, { -0.15f, -0.25f } } });
		for (int i = 0; i < 4; i++)
			if (ways & kWays[i])
				d.add(placed(arm, 0, 0, 1, kTurns[i]));
			else
				d.add(placed(rim(arm, 0.022f), 0, 0, 0.96f, kTurns[i]));
	}

	void symbol_button(Drawing& d, int which)
	{
		constexpr float half = 0.05f;
		d.add(disc(0, 0, 0.5f));
		switch (which)
		{
		case SDL_GAMEPAD_BUTTON_NORTH: return d.carve(placed(rim(pointer(0.24f), half), 0, 0.03f));
		case SDL_GAMEPAD_BUTTON_EAST: return d.carve(rim(disc(0, 0, 0.21f), half));
		case SDL_GAMEPAD_BUTTON_WEST: return d.carve(rim(slab(0, 0, 0.19f, 0.19f, 0.01f), half));
		default: return d.carve(stroke(-0.19f, -0.19f, 0.19f, 0.19f, half) | stroke(0.19f, -0.19f, -0.19f, 0.19f, half));
		}
	}
	void menu_button(Drawing& d, bool start)
	{
		d.add(disc(0, 0, 0.5f));
		if (start)
			d.carve(stroke(-0.2f, -0.15f, 0.2f, -0.15f, 0.04f) | stroke(-0.2f, 0, 0.2f, 0, 0.04f) | stroke(-0.2f, 0.15f, 0.2f, 0.15f, 0.04f));
		else
		{
			const auto front = slab(0.07f, 0.06f, 0.15f, 0.12f, 0.02f), back = slab(-0.07f, -0.06f, 0.15f, 0.12f, 0.02f);
			d.carve(rim(front, 0.03f));
			d.carve(rim(back, 0.03f) & Shape{ [=](float x, float y) { return -front(x, y); } });
		}
	}
	void playstation_menu_button(Drawing& d, bool start)
	{
		d.add(slab(0, 0.13f, 0.15f, 0.34f, 0.15f));
		if (start)
			d.add(stroke(-0.16f, -0.45f, 0.16f, -0.45f, 0.032f) | stroke(-0.16f, -0.32f, 0.16f, -0.32f, 0.032f));
		else
			d.add(stroke(0, -0.47f, 0, -0.33f, 0.032f) | stroke(-0.2f, -0.41f, -0.14f, -0.29f, 0.032f) | stroke(0.2f, -0.41f, 0.14f, -0.29f, 0.032f));
	}

	void keycap(Drawing& d, const std::string& text)
	{
		const bool word = text.size() > 1;
		const float half = word ? std::min(d.half_width(), 0.58f) : 0.41f;
		d.add(slab(0, 0, half, 0.41f, 0.11f));
		d.carve_text(text, word ? 0.32f : 0.44f, half * 2 - 0.17f);
	}
	void arrow_keycap(Drawing& d, uint8_t ways)
	{
		const int count = std::popcount(ways);
		const float half = count > 1 ? std::min(d.half_width(), 0.58f) : 0.41f;
		d.add(slab(0, 0, half, 0.41f, 0.11f));
		int seen = 0;
		for (int i = 0; i < 4; i++)
		{
			if (!(ways & kWays[i]))
				continue;
			const bool upright = i < 2;
			if (count == 1)
				d.carve(placed(pointer(0.19f), 0, 0, 1, kTurns[i]));
			else if (count == 2)
				d.carve(placed(pointer(0.13f), seen++ ? half * 0.45f : -half * 0.45f, 0, 1, kTurns[i]));
			else
				d.carve(placed(pointer(0.1f), upright ? 0 : i == 2 ? -half * 0.55f : half * 0.55f, !upright ? 0 : i ? 0.2f : -0.2f, 1, kTurns[i]));
		}
	}

	void mouse(Drawing& d, int button, uint8_t ways)
	{
		const float size = ways ? 0.68f : 1.0f;
		const auto shell = slab(0, 0, 0.3f, 0.46f, 0.28f), buttons = slab(0, -0.28f, 0.4f, 0.24f, 0), left = slab(-0.5f, 0, 0.5f, 1, 0), right = slab(0.5f, 0, 0.5f, 1, 0);
		auto put = [&](const auto& part) { d.add(placed(part, 0, 0, size)); };
		put(shell & rim(shell, 0.07f));
		put(shell & (stroke(-0.3f, -0.05f, 0.3f, -0.05f, 0.03f) | stroke(0, -0.46f, 0, -0.05f, 0.03f)));
		switch (button)
		{
		case 0: break;
		case SDL_BUTTON_LEFT: put(shell & buttons & left); break;
		case SDL_BUTTON_RIGHT: put(shell & buttons & right); break;
		case SDL_BUTTON_MIDDLE: put(stroke(0, -0.29f, 0, -0.17f, 0.09f)); break;
		default: put(slab(-0.27f, button == SDL_BUTTON_X1 ? 0.18f : 0.04f, 0.09f, 0.055f, 0.03f));
		}
		constexpr float away[4][2] = { { 0, -0.42f }, { 0, 0.42f }, { -0.36f, 0 }, { 0.36f, 0 } };
		for (int i = 0; i < 4; i++)
			if (ways & kWays[i])
				d.add(placed(pointer(0.08f), away[i][0], away[i][1], 1, kTurns[i]));
	}

	struct KeyName
	{
		std::string text;
		uint8_t way = 0;
	};
	KeyName key_name(int key)
	{
		static const std::pair<int, KeyName> special[] = {
			{ SDL_SCANCODE_UP, { "", kNorth } }, { SDL_SCANCODE_DOWN, { "", kSouth } }, { SDL_SCANCODE_LEFT, { "", kWest } }, { SDL_SCANCODE_RIGHT, { "", kEast } },
			{ SDL_SCANCODE_ESCAPE, { "Esc" } }, { SDL_SCANCODE_RETURN, { "Enter" } }, { SDL_SCANCODE_KP_ENTER, { "Enter" } }, { SDL_SCANCODE_BACKSPACE, { "Back" } },
			{ SDL_SCANCODE_CAPSLOCK, { "Caps" } }, { SDL_SCANCODE_INSERT, { "Ins" } }, { SDL_SCANCODE_DELETE, { "Del" } }, { SDL_SCANCODE_PAGEUP, { "PgUp" } }, { SDL_SCANCODE_PAGEDOWN, { "PgDn" } },
		};
		for (const auto& [code, name] : special)
			if (code == key)
				return name;
		std::string name = key > 0 && key < SDL_SCANCODE_COUNT ? SDL_GetScancodeName((SDL_Scancode)key) : "";
		for (const auto& [from, to] : { std::pair<std::string_view, std::string_view>{ "Left ", "" }, { "Right ", "" }, { "Keypad ", "Num" } })
			if (name.starts_with(from))
				name.replace(0, from.size(), to);
		return { name.empty() ? "?" : name == "GUI" ? "Win" : name };
	}

	void key(Drawing& d, int code)
	{
		if (code == kWheelUp || code == kWheelDown)
			return mouse(d, SDL_BUTTON_MIDDLE, code == kWheelUp ? kNorth : kSouth);
		if (code >= kMouseBase)
			return mouse(d, code - kMouseBase, 0);
		const KeyName name = key_name(code);
		name.way ? arrow_keycap(d, name.way) : keycap(d, name.text);
	}
	void key_group(Drawing& d, const std::array<int, 4>& codes, uint8_t ways)
	{
		if (const int only = lone_way(ways); only >= 0)
			return key(d, codes[only]);
		std::string letters;
		for (int i : { 0, 2, 1, 3 })
			if (ways & kWays[i])
			{
				const KeyName name = codes[i] < kMouseBase ? key_name(codes[i]) : KeyName{};
				if (name.text.size() != 1)
					return arrow_keycap(d, ways);
				letters += name.text;
			}
		keycap(d, letters);
	}

	enum class Look { Keyboard, Xbox, PlayStation, Nintendo, Deck };
	Look current_look()
	{
		enum { Automatic, MatchPad = 6 };
		const int choice = settings().button_icons;
		if (choice > Automatic && choice < MatchPad)
			return Look(choice - 1);
		if (g_ui_input_source != 1)
			return Look::Keyboard;
		constexpr Look by_pad[] = { Look::Nintendo, Look::Xbox, Look::PlayStation, Look::Deck };
		return choice == MatchPad ? by_pad[g_pad_family] : Look::Nintendo;
	}

	void pad_button(Drawing& d, int button, Look look)
	{
		const bool sony = look == Look::PlayStation, digits = sony || look == Look::Deck;
		const auto arrow = [&](uint8_t way) { sony ? split_cross(d, way) : cross(d, way); };
		switch (button)
		{
		case SDL_GAMEPAD_BUTTON_SOUTH:
		case SDL_GAMEPAD_BUTTON_EAST:
		case SDL_GAMEPAD_BUTTON_WEST:
		case SDL_GAMEPAD_BUTTON_NORTH: return sony ? symbol_button(d, button) : round_button(d, std::string(1, "ABXY"[button - SDL_GAMEPAD_BUTTON_SOUTH]));
		case SDL_GAMEPAD_BUTTON_DPAD_UP: return arrow(kNorth);
		case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return arrow(kSouth);
		case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return arrow(kWest);
		case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return arrow(kEast);
		case SDL_GAMEPAD_BUTTON_START:
		case SDL_GAMEPAD_BUTTON_BACK: return (sony ? playstation_menu_button : menu_button)(d, button == SDL_GAMEPAD_BUTTON_START);
		case SDL_GAMEPAD_BUTTON_LEFT_STICK: return round_button(d, digits ? "L3" : "LS");
		case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return round_button(d, digits ? "R3" : "RS");
		case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return shoulder_button(d, digits ? "L1" : "LB");
		case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return shoulder_button(d, digits ? "R1" : "RB");
		case kAxisBase + SDL_GAMEPAD_AXIS_LEFT_TRIGGER: return shoulder_button(d, digits ? "L2" : "LT");
		case kAxisBase + SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: return shoulder_button(d, digits ? "R2" : "RT");
		default: return shoulder_button(d, settings_pad_name(button));
		}
	}

	int own_icon(int button)
	{
		static const std::pair<int, int> codes[] = {
			{ SDL_GAMEPAD_BUTTON_EAST, 0xE040 }, { SDL_GAMEPAD_BUTTON_SOUTH, 0xE041 }, { SDL_GAMEPAD_BUTTON_NORTH, 0xE042 }, { SDL_GAMEPAD_BUTTON_WEST, 0xE043 },
			{ SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, 0xE044 }, { SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, 0xE045 },
			{ kAxisBase + SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0xE046 }, { kAxisBase + SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0xE047 },
			{ SDL_GAMEPAD_BUTTON_GUIDE, 0xE04A }, { SDL_GAMEPAD_BUTTON_START, 0xE04B }, { SDL_GAMEPAD_BUTTON_BACK, 0xE04C },
			{ SDL_GAMEPAD_BUTTON_LEFT_STICK, 0xE056 }, { SDL_GAMEPAD_BUTTON_RIGHT_STICK, 0xE057 },
			{ SDL_GAMEPAD_BUTTON_DPAD_UP, 0xE060 }, { SDL_GAMEPAD_BUTTON_DPAD_DOWN, 0xE061 }, { SDL_GAMEPAD_BUTTON_DPAD_LEFT, 0xE062 }, { SDL_GAMEPAD_BUTTON_DPAD_RIGHT, 0xE063 },
		};
		for (const auto& [from, code] : codes)
			if (from == button)
				return code;
		return 0;
	}

	int unswapped(int letter) { return prompt_swapped_letter() == letter - PB_A ? PB_A : letter; }

	int input_for(const Sign& s, bool pad)
	{
		const Settings& set = settings();
		int button = s.value;
		if (s.part == Part::Arrows)
			button = lone_way(s.value) < 0 ? -1 : kArrowButtons[lone_way(s.value)];
		else if (s.part == Part::FaceLetter)
			button = unswapped(s.value);
		else if (s.part != Part::Button)
			button = -1;
		else if (button >= PB_A && button <= PB_Y)
			return prompt_face(pad, button);
		return button < 0 ? kUnbound : pad ? set.pad[button] : set.keys[button][0];
	}

	struct Result
	{
		bool drawn = false;
		int instead = 0;
	};
	Result draw_sign(Drawing& d, const Sign& s, Look look)
	{
		const Settings& set = settings();
		const bool stick = s.part == Part::MoveStick || s.part == Part::LookStick;
		if (look == Look::Nintendo)
		{
			const int code = own_icon(input_for(s, true));
			return { false, code == s.code ? 0 : code };
		}
		if (look == Look::Keyboard)
		{
			const auto keys = [&](int up, int down, int left, int right) { key_group(d, { set.stick_keys[up], set.stick_keys[down], set.stick_keys[left], set.stick_keys[right] }, s.value); };
			if (s.part == Part::MoveStick)
				keys(MK_UP, MK_DOWN, MK_LEFT, MK_RIGHT);
			else if (s.part == Part::LookStick)
				set.mouse_look ? mouse(d, 0, s.value) : keys(MK_CAM_UP, MK_CAM_DOWN, MK_CAM_LEFT, MK_CAM_RIGHT);
			else if (s.part == Part::Arrows)
				key_group(d, { set.keys[PB_UP][0], set.keys[PB_DOWN][0], set.keys[PB_LEFT][0], set.keys[PB_RIGHT][0] }, s.value);
			else
				key(d, input_for(s, false));
			return { true };
		}
		if (stick)
			return {};
		if (s.part == Part::Arrows && lone_way(s.value) < 0)
			look == Look::PlayStation ? split_cross(d, s.value) : cross(d, s.value);
		else
			pad_button(d, input_for(s, true), look);
		return { true };
	}

	template <typename At> Frame bounds(int w, int h, At at)
	{
		int left = w, right = -1, top = h, bottom = -1;
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++)
				if (at(x, y) >= 100)
				{
					left = std::min(left, x);
					right = std::max(right, x);
					top = std::min(top, y);
					bottom = y;
				}
		if (right < 0)
			return {};
		return { (left + right + 1) * 0.5f, (top + bottom + 1) * 0.5f, float(bottom - top + 1), float(right - left + 1) };
	}

	struct Cell
	{
		static constexpr int kAcross = 2, kWide = 43, kTall = 40, kCount = 49;
		int x, y;
		explicit Cell(int code) : x(kIconIndex(code) % kAcross * kWide), y(kIconIndex(code) / kAcross * kTall) {}
	};

	class Sheet
	{
	  public:
		Sheet(uint8_t* pixels, uint32_t w, uint32_t h, uint32_t scale) : m_pixels(pixels), m_w(w * scale), m_h(h * scale), m_scale(scale) {}
		uint8_t* at(const Cell& c, int x, int y) const { return m_pixels + (size_t)(m_h - 1 - (c.y * m_scale + y)) * m_w + c.x * m_scale + x; }

	  private:
		uint8_t* m_pixels;
		int m_w, m_h, m_scale;
	};

	struct Finished
	{
		uint32_t generation, scale;
		std::vector<uint8_t> pixels;
	};
	std::mutex s_mutex;
	std::deque<Finished> s_finished;

	void redraw_cell(const Sign& sign, Look look, const Sheet& plain, const Sheet& base, const Sheet& out, int scale)
	{
		const Cell cell(sign.code), model(sign.part == Part::FaceLetter ? 0xE040 + sign.value - PB_A : sign.code);
		Frame f = bounds(Cell::kWide, Cell::kTall, [&](int x, int y) { return x && y ? *plain.at(model, x, y) : 0; });
		if (!f.height)
			return;
		const int w = Cell::kWide * scale, h = Cell::kTall * scale;
		Drawing d(w, h, { f.x * scale, f.y * scale, f.height * scale, f.width * scale });
		const Result r = draw_sign(d, sign, look);
		for (int y = 0; y < h; y++)
			if (r.instead)
				std::copy_n(base.at(Cell(r.instead), 0, y), w, out.at(cell, 0, y));
			else if (r.drawn)
				for (int x = 0; x < w; x++)
					*out.at(cell, x, y) = d.at(x, y);
	}
}

namespace glyphs
{
	int picture_of(const uint8_t* at, uint32_t room, bool bc4, uint32_t w, uint32_t h)
	{
		static const std::vector<IconPicture> known = icon_pictures();
		const auto it = std::find_if(known.begin(), known.end(), [&](const IconPicture& p) {
			return p.width == w && p.height == h && bc4 == (p.code == kSheet) && p.raw.size() <= room && std::equal(p.raw.begin(), p.raw.end(), at);
		});
		return it == known.end() ? 0 : it->code;
	}

	int device()
	{
		switch (current_look())
		{
		case Look::Deck: return pads::Deck;
		case Look::Xbox: return pads::Xbox;
		case Look::PlayStation: return g_pad_dualshock ? pads::DualShock : pads::DualSense;
		case Look::Nintendo: return settings().button_icons ? pads::SwitchPro : -1;
		default: return -1;
		}
	}

	uint32_t generation()
	{
		const Settings& s = settings();
		const Look look = current_look();
		std::vector<int> state{ (int)look, device(), prompt_swapped_letter(), s.mouse_look };
		for (int b = 0; b < PB_COUNT; b++)
			state.push_back(look == Look::Keyboard ? s.keys[b][0] : s.pad[b]);
		for (int b = PB_A; b <= PB_Y; b++)
			state.push_back(prompt_face(look != Look::Keyboard, b));
		state.insert(state.end(), s.stick_keys.begin() + MK_UP, s.stick_keys.begin() + MK_CAM_RIGHT + 1);
		const size_t h = std::hash<std::string_view>{}({ (const char*)state.data(), state.size() * sizeof(int) });
		return std::max<uint32_t>(uint32_t(h ^ h >> 32), 1);
	}

	void draw_sheet(const uint8_t* plain, const uint8_t* base, uint32_t w, uint32_t h, uint32_t scale, uint8_t* out)
	{
		const uint32_t now = generation();
		const size_t size = size_t(w) * h * scale * scale;
		{
			std::lock_guard lock(s_mutex);
			for (const Finished& f : s_finished)
				if (f.generation == now && f.scale == scale && f.pixels.size() == size)
				{
					std::copy(f.pixels.begin(), f.pixels.end(), out);
					return;
				}
		}
		std::copy_n(base, size, out);
		const Look look = current_look();
		const Sheet from(const_cast<uint8_t*>(plain), w, h, 1), big(const_cast<uint8_t*>(base), w, h, scale), to(out, w, h, scale);
		std::atomic<size_t> next{ 0 };
		const auto work = [&] {
			for (size_t i; (i = next++) < std::size(kSigns);)
				redraw_cell(kSigns[i], look, from, big, to, (int)scale);
		};
		{
			std::vector<std::thread> helpers;
			for (int i = 0; i < 5 && scale > 1; i++)
				helpers.emplace_back(work);
			work();
			for (std::thread& one : helpers)
				one.join();
		}
		std::lock_guard lock(s_mutex);
		s_finished.push_back({ now, scale, { out, out + size } });
		if (s_finished.size() > 8)
			s_finished.pop_front();
	}

	bool draw_picture(int code, const uint8_t* plain, uint32_t w, uint32_t h, uint32_t scale, uint8_t* out)
	{
		const Sign* sign = sign_of(code);
		const Frame f = bounds((int)w, (int)h, [&](int x, int y) { return plain[size_t(y) * w + x]; });
		if (!sign || !f.height)
			return false;
		Drawing d(int(w * scale), int(h * scale), { f.x * scale, f.y * scale, f.height * scale, f.width * scale });
		const Result r = draw_sign(d, *sign, current_look());
		static constexpr const char* names[] = { "A", "B", "X", "Y", "L", "R", "ZL", "ZR" };
		const int name = r.instead - 0xE040;
		const bool named = r.instead && name < (int)std::size(names);
		if (named)
			(name < 4 ? round_button : shoulder_button)(d, names[name]);
		if (!r.drawn && !named)
			return false;
		for (int y = 0; y < int(h * scale); y++)
			for (int x = 0; x < int(w * scale); x++)
				*out++ = d.at(x, y);
		return true;
	}
}
