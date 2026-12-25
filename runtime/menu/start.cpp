#include <imgui_internal.h>
#include "Common/precompiled.h"

#include "imgui.h"

#include "ui.h"
#include "core/bridge.h"
#include "ui_kit.h"
#include "loading_ui.h"
#include "menu.h"

#include <atomic>
#include <functional>

namespace kit = sheikah_kit;

void overlay_open_page(int page);

namespace
{
	std::atomic<int> s_choice{ 0 };
	std::atomic<bool> s_open{ false };
}

bool start_screen_open() { return s_open; }

void start_screen_show()
{
	s_choice = 0;
	s_open = true;
}

int start_screen_choice() { return s_choice; }

void start_screen_draw(ImFont* title, float scale, bool menu)
{
	static bool focus = true;
	if (menu)
	{
		focus = true;
		return;
	}
	ImGui::GetCurrentContext()->NavCursorVisible = true;
	const ImVec2 size = ImGui::GetIO().DisplaySize;
	ImDrawList* dl = ImGui::GetBackgroundDrawList();
	const float w = std::min(size.x * 0.42f, 430.0f * scale);
	const ImU32 dark = IM_COL32(3, 9, 13, 205), clear = IM_COL32(3, 9, 13, 0);
	dl->AddRectFilled(ImVec2(0, 0), ImVec2(w * 0.8f, size.y), dark);
	dl->AddRectFilledMultiColor(ImVec2(w * 0.8f, 0), ImVec2(w * 1.7f, size.y), dark, clear, clear, dark);
	const float pad = 38.0f * scale, line = 56.0f * scale, fs = std::min(46.0f * scale, w / 8.0f), gap = fs * 0.8f;
	static float height = 0;
	const float top = std::max(0.0f, (size.y - fs - gap - (height > 0 ? height : line * 4)) * 0.5f);
	dl->AddText(title, fs, ImVec2(pad, top), sheikah_loading::ivory(1), "Sheikah Recomp");
	ImGui::SetNextWindowPos(ImVec2(pad - ImGui::GetStyle().WindowPadding.x, top + fs + gap));
	ImGui::SetNextWindowSize(ImVec2(w - pad, 0));
	if (focus)
		ImGui::SetNextWindowFocus();
	if (ImGui::Begin("start", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBackground))
	{
		const ImVec2 bs(-1, line * 0.82f);
		const struct { const char* name; std::function<void()> go; } rows[] = {
			{ "Play", [] { menu_flush_settings(true); s_choice = 1; } },
			{ "Settings", [] { overlay_open_page(-1); } },
			{ "Tools", [] { overlay_open_page(kMenuTools); } },
			{ "Quit", [] { platform_request_quit(); } } };
		bool first = true;
		for (auto& r : rows)
		{
			if (first && focus)
				ImGui::SetKeyboardFocusHere();
			if (kit::button(r.name, bs, first))
				r.go();
			if (first && focus)
				ImGui::SetItemDefaultFocus();
			first = false;
		}
		focus = false;
		height = ImGui::GetWindowHeight();
	}
	ImGui::End();
	if (s_choice)
		s_open = false;
}
