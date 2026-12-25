#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "imgui.h"
#include "imgui_internal.h"
#include "core/words.h"

namespace sheikah_kit {

inline ImFont* font_file(ImFontAtlas* atlas, const std::string& name, float size, const ImFontConfig* config, const ImWchar* letters = nullptr)
{
	std::ifstream f(std::filesystem::path(std::u8string(name.begin(), name.end())), std::ios::binary);
	const std::string bytes{ std::istreambuf_iterator<char>(f), {} };
	if (bytes.empty())
		return nullptr;
	void* data = ImGui::MemAlloc(bytes.size());
	memcpy(data, bytes.data(), bytes.size());
	return atlas->AddFontFromMemoryTTF(data, (int)bytes.size(), size, config, letters);
}

inline ImVec4 accent_v(float a = 1.0f) { return ImVec4(0.36f, 0.86f, 0.93f, a); }
inline ImVec4 text_v(float a = 1.0f) { return ImVec4(0.93f, 0.95f, 0.95f, a); }
inline ImVec4 warn_v(float a = 1.0f) { return ImVec4(1.0f, 0.76f, 0.35f, a); }
inline ImVec4 bad_v(float a = 1.0f) { return ImVec4(1.0f, 0.50f, 0.45f, a); }
inline ImVec4 good_v(float a = 1.0f) { return ImVec4(0.50f, 0.90f, 0.66f, a); }
inline ImU32 col(ImVec4 v) { v.w *= ImGui::GetStyle().Alpha; return ImGui::ColorConvertFloat4ToU32(v); }

inline void style(float scale)
{
	ImGuiStyle st;
	ImGui::StyleColorsDark(&st);
	st.WindowRounding = 14;
	st.ChildRounding = 0;
	st.FrameRounding = 6;
	st.GrabRounding = 6;
	st.PopupRounding = 10;
	st.ScrollbarRounding = 6;
	st.ScrollbarSize = 8;
	st.WindowPadding = ImVec2(18, 16);
	st.FramePadding = ImVec2(12, 7);
	st.ItemSpacing = ImVec2(10, 8);
	st.ItemInnerSpacing = ImVec2(8, 6);
	st.WindowBorderSize = 1;
	st.PopupBorderSize = 1;
	st.FrameBorderSize = 0;
	ImVec4* c = st.Colors;
	const ImVec4 none(0, 0, 0, 0);
	c[ImGuiCol_WindowBg] = ImVec4(0.035f, 0.055f, 0.07f, 0.985f);
	c[ImGuiCol_ChildBg] = none;
	c[ImGuiCol_PopupBg] = ImVec4(0.06f, 0.085f, 0.105f, 0.99f);
	c[ImGuiCol_Border] = text_v(0.10f);
	c[ImGuiCol_BorderShadow] = none;
	c[ImGuiCol_FrameBg] = text_v(0.07f);
	c[ImGuiCol_FrameBgHovered] = text_v(0.11f);
	c[ImGuiCol_FrameBgActive] = text_v(0.14f);
	c[ImGuiCol_Button] = text_v(0.08f);
	c[ImGuiCol_ButtonHovered] = text_v(0.15f);
	c[ImGuiCol_ButtonActive] = accent_v(0.35f);
	c[ImGuiCol_Header] = accent_v(0.16f);
	c[ImGuiCol_HeaderHovered] = text_v(0.10f);
	c[ImGuiCol_HeaderActive] = accent_v(0.30f);
	c[ImGuiCol_ScrollbarBg] = none;
	c[ImGuiCol_ScrollbarGrab] = text_v(0.16f);
	c[ImGuiCol_ScrollbarGrabHovered] = text_v(0.28f);
	c[ImGuiCol_ScrollbarGrabActive] = accent_v();
	c[ImGuiCol_NavCursor] = accent_v();
	c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.6f);
	c[ImGuiCol_Separator] = text_v(0.10f);
	c[ImGuiCol_Text] = text_v();
	c[ImGuiCol_TextDisabled] = text_v(0.60f);
	c[ImGuiCol_TextSelectedBg] = accent_v(0.35f);
	c[ImGuiCol_CheckMark] = accent_v();
	c[ImGuiCol_SliderGrab] = accent_v();
	c[ImGuiCol_SliderGrabActive] = accent_v();
	st.ScaleAllSizes(scale);
	ImGui::GetStyle() = st;
}

inline std::string fit(const std::string& s, float w)
{
	if (ImGui::CalcTextSize(s.c_str()).x <= w)
		return s;
	std::string r = s;
	while (!r.empty())
	{
		r.pop_back();
		while (!r.empty() && ((unsigned char)r.back() & 0xC0) == 0x80)
			r.pop_back();
		if (!r.empty() && (unsigned char)r.back() >= 0xC0)
			r.pop_back();
		if (ImGui::CalcTextSize((r + "...").c_str()).x <= w)
			break;
	}
	return r + "...";
}

inline bool button(const char* label, ImVec2 size = ImVec2(0, 0), bool primary = false)
{
	if (primary)
	{
		ImGui::PushStyleColor(ImGuiCol_Button, accent_v(0.92f));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, accent_v(1.0f));
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, accent_v(0.75f));
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.02f, 0.07f, 0.09f, 1.0f));
	}
	const bool r = ImGui::Button(tr(label), size);
	if (primary)
		ImGui::PopStyleColor(4);
	return r;
}

inline bool nav_item(const char* label, bool selected, float w, float h)
{
	const ImVec2 p = ImGui::GetCursorScreenPos();
	const bool r = ImGui::InvisibleButton(label, ImVec2(w, h));
	const std::string shown = fit(tr(label), w - ImGui::GetStyle().FramePadding.x * 1.6f);
	const bool hov = ImGui::IsItemHovered();
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const float round = ImGui::GetStyle().FrameRounding, pad = ImGui::GetStyle().FramePadding.x;
	if (selected || hov)
		dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), col(selected ? accent_v(0.15f) : text_v(0.06f)), round);
	if (selected)
		dl->AddRectFilled(ImVec2(p.x, p.y + h * 0.24f), ImVec2(p.x + std::max(2.0f, h * 0.07f), p.y + h * 0.76f), col(accent_v()), 2.0f);
	dl->AddText(ImVec2(p.x + pad * 1.2f, p.y + (h - ImGui::GetTextLineHeight()) / 2), col(selected ? text_v() : text_v(0.72f)), shown.c_str());
	return r;
}

struct Row
{
	ImGuiID id = 0;
	bool focused = false, hovered = false, activated = false, reset = false;
	int step = 0;
	ImVec2 p0, p1, v0, v1;
	float alpha = 1.0f;
	float mid() const { return (p0.y + p1.y) / 2; }
};

inline float row_height() { return std::round(ImGui::GetFrameHeight() * 1.28f); }

inline Row row_begin(const char* id, const char* label, bool enabled, bool changed, float value_w)
{
	Row r;
	const ImGuiStyle& st = ImGui::GetStyle();
	const float w = ImGui::GetContentRegionAvail().x, h = row_height();
	r.alpha = enabled ? 1.0f : 0.38f;
	r.p0 = ImGui::GetCursorScreenPos();
	r.p1 = ImVec2(r.p0.x + w, r.p0.y + h);
	ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(st.ItemSpacing.x, std::round(h * 0.06f)));
	r.activated = ImGui::InvisibleButton(id, ImVec2(w, h), ImGuiButtonFlags_EnableNav) && enabled;
	ImGui::PopStyleVar();
	ImGui::PopStyleColor();
	r.id = ImGui::GetItemID();
	r.hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
	r.focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
	if (r.focused)
	{
		for (ImGuiKey k : { ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight })
			ImGui::SetKeyOwner(k, r.id);
		auto hit = [&](ImGuiKey k) { return ImGui::IsKeyPressed(k, ImGuiInputFlags_Repeat, r.id); };
		if (enabled)
			r.step = (hit(ImGuiKey_RightArrow) || hit(ImGuiKey_GamepadDpadRight)) - (hit(ImGuiKey_LeftArrow) || hit(ImGuiKey_GamepadDpadLeft));
	}
	if (enabled && ((r.focused && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceLeft, false) || ImGui::IsKeyPressed(ImGuiKey_Delete, false))) ||
		(r.hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))))
		r.reset = true;
	ImDrawList* dl = ImGui::GetWindowDrawList();
	if (r.focused || r.hovered)
		dl->AddRectFilled(r.p0, r.p1, col(text_v(r.focused ? 0.10f : 0.055f)), st.FrameRounding);
	if (r.focused)
		dl->AddRect(r.p0, r.p1, col(accent_v(0.75f)), st.FrameRounding, 0, std::max(1.0f, h * 0.035f));
	const float pad = st.FramePadding.x;
	value_w = std::min(value_w, w * 0.5f);
	r.v1 = ImVec2(r.p1.x - pad * 0.6f, r.p1.y - h * 0.14f);
	r.v0 = ImVec2(r.v1.x - value_w, r.p0.y + h * 0.14f);
	const float ty = r.mid() - ImGui::GetTextLineHeight() / 2;
	const std::string shown = fit(tr(label), r.v0.x - r.p0.x - pad * 2.6f);
	dl->AddText(ImVec2(r.p0.x + pad * 1.4f, ty), col(text_v(r.alpha)), shown.c_str());
	if (changed)
		dl->AddCircleFilled(ImVec2(r.p0.x + pad * 0.7f, r.mid()), std::max(2.0f, h * 0.06f), col(accent_v(r.alpha)), 12);
	return r;
}

inline bool row_toggle(const Row& r, bool on)
{
	const float h = (r.p1.y - r.p0.y) * 0.46f, w = h * 1.9f, y = r.mid() - h / 2, x = r.v1.x - w;
	ImDrawList* dl = ImGui::GetWindowDrawList();
	ImGuiStorage* store = ImGui::GetStateStorage();
	float* t = store->GetFloatRef(r.id, on ? 1.0f : 0.0f);
	*t += ((on ? 1.0f : 0.0f) - *t) * std::min(1.0f, ImGui::GetIO().DeltaTime * 18.0f);
	dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), col(on ? accent_v(0.92f * r.alpha) : text_v(0.20f * r.alpha)), h / 2);
	dl->AddCircleFilled(ImVec2(x + h / 2 + (w - h) * *t, y + h / 2), h * 0.36f,
		col(on ? ImVec4(0.02f, 0.07f, 0.09f, r.alpha) : text_v(0.85f * r.alpha)), 24);
	return r.activated || (r.step > 0 && !on) || (r.step < 0 && on);
}

inline void triangle(ImDrawList* dl, ImVec2 c, float s, int dir, ImU32 color)
{
	dl->AddTriangleFilled(ImVec2(c.x + dir * s, c.y), ImVec2(c.x - dir * s * 0.5f, c.y - s * 0.9f), ImVec2(c.x - dir * s * 0.5f, c.y + s * 0.9f), color);
}

inline bool row_choice(const Row& r, const std::vector<std::string>& names, int& index, const char* shown_as = nullptr, const std::function<bool(int)>& offered = {})
{
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const ImGuiStyle& st = ImGui::GetStyle();
	const int n = (int)names.size();
	const float h = r.v1.y - r.v0.y, aw = h * 0.9f;
	dl->AddRectFilled(r.v0, r.v1, col(text_v(0.06f * r.alpha)), st.FrameRounding);
	const ImVec2 m = ImGui::GetIO().MousePos;
	const bool in_value = ImGui::IsMouseHoveringRect(r.v0, r.v1) && r.hovered;
	int first = 0, last = n - 1;
	while (offered && first < index && !offered(first)) first++;
	while (offered && last > index && !offered(last)) last--;
	const int side = !in_value ? 0 : m.x < r.v0.x + aw ? -1 : m.x > r.v1.x - aw ? 1 : 0;
	triangle(dl, ImVec2(r.v0.x + aw / 2, r.mid()), h * 0.16f, -1, col(side < 0 ? accent_v(r.alpha) : text_v((index > first ? 0.65f : 0.2f) * r.alpha)));
	triangle(dl, ImVec2(r.v1.x - aw / 2, r.mid()), h * 0.16f, 1, col(side > 0 ? accent_v(r.alpha) : text_v((index < last ? 0.65f : 0.2f) * r.alpha)));
	const std::string value = fit(tr(shown_as ? shown_as : index >= 0 && index < n ? names[index].c_str() : "Custom"), r.v1.x - r.v0.x - aw * 2);
	const float tw = ImGui::CalcTextSize(value.c_str()).x;
	dl->AddText(ImVec2((r.v0.x + r.v1.x - tw) / 2, r.mid() - ImGui::GetTextLineHeight() / 2), col(text_v(r.alpha)), value.c_str());

	bool changed = false;
	int step = r.step;
	const bool by_mouse = r.activated && ImGui::GetIO().MouseReleased[0];
	if (by_mouse && side)
		step = side;
	if (step)
	{
		int next = std::clamp(index + step, 0, n - 1);
		while (offered && next > 0 && next < n && !offered(next)) next += step > 0 ? 1 : -1;
		if (next < 0 || next >= n) next = index;
		changed = next != index;
		index = next;
	}
	char popup[32];
	snprintf(popup, sizeof popup, "list%08X", r.id);
	if (r.activated && !(by_mouse && side))
		ImGui::OpenPopup(popup);
	const float item_h = ImGui::GetTextLineHeightWithSpacing() + st.FramePadding.y;
	ImGui::SetNextWindowPos(ImVec2(r.v0.x, r.p1.y + 2), ImGuiCond_Appearing);
	ImGui::SetNextWindowSizeConstraints(ImVec2(r.v1.x - r.v0.x, 0), ImVec2(FLT_MAX, item_h * 9));
	if (ImGui::BeginPopup(popup))
	{
		for (int i = 0; i < n; i++)
		{
			ImGui::PushID(i);
			if (ImGui::Selectable(tr(names[i].c_str()), i == index, offered && !offered(i) ? ImGuiSelectableFlags_Disabled : 0))
			{
				changed |= index != i;
				index = i;
			}
			if (i == index && ImGui::IsWindowAppearing())
			{
				ImGui::SetItemDefaultFocus();
				ImGui::SetScrollHereY();
			}
			ImGui::PopID();
		}
		ImGui::EndPopup();
	}
	return changed;
}

inline bool row_range(const Row& r, float& v, float lo, float hi, float step, const char* fmt)
{
	ImDrawList* dl = ImGui::GetWindowDrawList();
	const float h = r.v1.y - r.v0.y, tw = ImGui::CalcTextSize("0000000").x;
	const float x0 = r.v0.x + h * 0.3f, x1 = r.v1.x - tw - h * 0.2f, bar = std::max(3.0f, h * 0.14f);
	const float before = v;
	auto snap = [&](float x) { return std::clamp(std::round(x / step) * step, lo, hi); };
	if (r.step)
		v = snap(v + r.step * step);
	const ImGuiIO& io = ImGui::GetIO();
	if (ImGui::GetActiveID() == r.id && io.MouseDown[0] && io.MouseClickedPos[0].x >= r.v0.x && r.alpha == 1.0f)
		v = snap(lo + (hi - lo) * std::clamp((io.MousePos.x - x0) / std::max(1.0f, x1 - x0), 0.0f, 1.0f));
	const float t = std::clamp((v - lo) / (hi - lo), 0.0f, 1.0f), x = x0 + (x1 - x0) * t;
	dl->AddRectFilled(ImVec2(x0, r.mid() - bar / 2), ImVec2(x1, r.mid() + bar / 2), col(text_v(0.16f * r.alpha)), bar / 2);
	dl->AddRectFilled(ImVec2(x0, r.mid() - bar / 2), ImVec2(x, r.mid() + bar / 2), col(accent_v(0.92f * r.alpha)), bar / 2);
	dl->AddCircleFilled(ImVec2(x, r.mid()), h * 0.25f, col(text_v(r.alpha)), 24);
	char b[32];
	snprintf(b, sizeof b, fmt, v);
	dl->AddText(ImVec2(r.v1.x - ImGui::CalcTextSize(b).x - h * 0.15f, r.mid() - ImGui::GetTextLineHeight() / 2), col(text_v(r.alpha)), b);
	return v != before;
}

inline void row_value(const Row& r, const std::string& text, ImVec4 color, bool boxed)
{
	ImDrawList* dl = ImGui::GetWindowDrawList();
	if (boxed)
		dl->AddRectFilled(r.v0, r.v1, col(ImVec4(color.x, color.y, color.z, 0.08f * r.alpha)), ImGui::GetStyle().FrameRounding);
	const std::string t = fit(tr(text), r.v1.x - r.v0.x - 8);
	const float tw = ImGui::CalcTextSize(t.c_str()).x;
	const float x = boxed ? (r.v0.x + r.v1.x - tw) / 2 : r.v1.x - tw;
	color.w *= r.alpha;
	dl->AddText(ImVec2(x, r.mid() - ImGui::GetTextLineHeight() / 2), col(color), t.c_str());
}

inline void section(const char* text)
{
	ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y * 0.5f));
	ImGui::PushStyleColor(ImGuiCol_Text, accent_v(0.95f));
	ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetStyle().FramePadding.x * 0.4f);
	ImGui::TextUnformatted(tr(text));
	ImGui::PopStyleColor();
}

inline void wrapped(const char* text, ImVec4 color)
{
	ImGui::PushStyleColor(ImGuiCol_Text, color);
	ImGui::PushTextWrapPos(0.0f);
	ImGui::TextUnformatted(tr(text));
	ImGui::PopTextWrapPos();
	ImGui::PopStyleColor();
}

}
