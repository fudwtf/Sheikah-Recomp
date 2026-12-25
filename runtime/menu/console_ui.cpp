#include "menu.h"
#include "ui.h"
#include "ui_kit.h"

#include <deque>

std::string console_run(const std::string& line);

namespace kit = sheikah_kit;

namespace
{
	std::deque<std::pair<bool, std::string>> s_lines;
	std::vector<std::string> s_history;
	int s_at = 0;
	bool s_focus = true;
	int s_scroll = 0;
	char s_input[256] = "";

	void draw_text(const std::string& text)
	{
		if (text.find('\t') == std::string::npos)
			return ImGui::TextWrapped("%s", text.c_str());
		for (size_t at = 0; at < text.size();)
		{
			const size_t end = std::min(text.find('\n', at), text.size());
			const std::string line = text.substr(at, end - at);
			const size_t tab = std::min(line.find('\t'), line.size());
			ImGui::TextUnformatted(line.c_str(), line.c_str() + tab);
			ImGui::SameLine(ImGui::GetFontSize() * 25);
			ImGui::TextWrapped("%s", tab < line.size() ? line.c_str() + tab + 1 : "");
			at = end + 1;
		}
	}

	int on_key(ImGuiInputTextCallbackData* d)
	{
		if (d->EventFlag == ImGuiInputTextFlags_CallbackCharFilter)
			return d->EventChar == '`' || d->EventChar == '~';
		s_at = std::clamp(s_at + (d->EventKey == ImGuiKey_UpArrow ? -1 : 1), 0, (int)s_history.size());
		d->DeleteChars(0, d->BufTextLen);
		if (s_at < (int)s_history.size())
			d->InsertChars(0, s_history[s_at].c_str());
		return 0;
	}
}

void console_opened() { s_focus = true; }

void console_draw(float alpha, bool open)
{
	const ImVec2 size = ImGui::GetIO().DisplaySize;
	ImGui::SetNextWindowPos(ImVec2(0, 0), ImGuiCond_Always);
	ImGui::SetNextWindowSize(ImVec2(size.x, size.y * 0.42f), ImGuiCond_Always);
	ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
	ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
	if (!open)
		flags |= ImGuiWindowFlags_NoInputs;
	if (ImGui::Begin("Sheikah Recomp console", nullptr, flags))
	{
		ImGui::BeginChild("lines", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 1.1f));
		if (s_lines.empty())
			ImGui::TextColored(kit::text_v(0.6f), "%s", tr("Type help for the list of commands. Items you give stay in your save."));
		for (auto& [typed, text] : s_lines)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, typed ? kit::accent_v() : kit::text_v());
			draw_text(text);
			ImGui::PopStyleColor();
		}
		ImGui::Dummy(ImVec2(1, ImGui::GetStyle().ItemSpacing.y));
		if (s_scroll > 0)
		{
			ImGui::SetScrollY(ImGui::GetScrollMaxY());
			s_scroll--;
		}
		ImGui::EndChild();
		ImGui::SetNextItemWidth(-1);
		if (s_focus && open)
		{
			ImGui::SetKeyboardFocusHere();
			s_focus = false;
		}
		if (ImGui::InputTextWithHint("##command", tr("Command"), s_input, sizeof s_input, ImGuiInputTextFlags_EnterReturnsTrue |
			ImGuiInputTextFlags_CallbackHistory | ImGuiInputTextFlags_CallbackCharFilter, on_key))
		{
			const std::string line = s_input;
			s_input[0] = 0;
			s_focus = true;
			if (!line.empty())
			{
				if (s_history.empty() || s_history.back() != line)
					s_history.push_back(line);
				s_at = (int)s_history.size();
				s_lines.push_back({ true, "> " + line });
				s_lines.push_back({ false, console_run(line) });
				while (s_lines.size() > 200)
					s_lines.pop_front();
				s_scroll = 3;
			}
		}
		if (open && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
			overlay_set_menu(false);
	}
	ImGui::End();
	ImGui::PopStyleVar(2);
}
