#include <imgui.h>
#include <imgui_internal.h>
#include "ui.h"
#include "quick_hints.h"
#include "core/words.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace {
constexpr ImVec4 kSky(0.18f, 0.75f, 1, 1), kNight(0.02f, 0.08f, 0.13f, 1), kPaper(0.93f, 0.97f, 1, 1), kIvory(0.93f, 0.93f, 0.86f, 1);

ImU32 ink(ImVec4 c, float alpha = 1) {
    c.w *= std::clamp(alpha, 0.f, 1.f);
    return ImGui::ColorConvertFloat4ToU32(c);
}

struct Sheet {
    ImVec2 size, mid;
    float unit;
    Sheet() : size(ImGui::GetIO().DisplaySize), mid(size.x / 2, size.y / 2), unit(std::min(size.x / 1280, size.y / 720)) {}
    ImVec2 at(float x, float y) const { return ImVec2(mid.x + x * unit, mid.y - y * unit); }
};

class Pen {
public:
    Pen(ImDrawList* list, ImFont* font, float height) : list_(list), font_(font), height_(height) {}

    float wide(const std::string& text) const { return font_->CalcTextSizeA(height_, FLT_MAX, 0, text.c_str()).x; }

    float write(float left, float middle, const std::string& text, const ImVec4& colour, float alpha = 1) const {
        const ImVec2 at(left, middle - height_ / 2);
        const float drop = std::max(1.f, height_ / 18);
        for (const ImVec2 d : { ImVec2(drop, drop), ImVec2(-drop, drop), ImVec2(0, drop * 1.6f) })
            list_->AddText(font_, height_, ImVec2(at.x + d.x, at.y + d.y), ink(kNight, 0.45f * alpha), text.c_str());
        list_->AddText(font_, height_, at, ink(colour, alpha), text.c_str());
        return wide(text);
    }

    float cap_wide(const std::string& key) const { return std::max(height_ * 1.1f, small().wide(key) + height_ * 0.5f); }

    float cap(float left, float middle, const std::string& key, bool round, const ImVec4& colour) const {
        const float w = cap_wide(key), h = height_ * 0.55f;
        const Pen inner = small();
        list_->AddRectFilled(ImVec2(left, middle - h), ImVec2(left + w, middle + h), ink(colour), round ? h : h / 3);
        list_->AddText(inner.font_, inner.height_, ImVec2(left + (w - inner.wide(key)) / 2, middle - inner.height_ / 2), ink(kNight), key.c_str());
        return w;
    }

private:
    Pen small() const { return Pen(list_, font_, height_ * 0.74f); }

    ImDrawList* list_;
    ImFont* font_;
    float height_;
};

void wear_prompt(ImDrawList* list, ImFont* font, const Sheet& sheet, bool pad) {
    const int code = (pad ? settings().stick_pads : settings().stick_keys)[MK_DURABILITY];
    if (code < 0 || (code == 0 && !pad)) return;
    const std::string key = tr(pad ? settings_pad_name(code) : settings_scancode_name(code)), text = tr("Show Durability");
    if (key.empty()) return;
    const float room = 135 * sheet.unit;
    auto length = [&](float high) {
        const Pen pen(list, font, high);
        return pen.wide(text) + high * 0.4f + pen.cap_wide(key);
    };
    float high = 20.5f * sheet.unit;
    if (const float need = length(high); need > room) high *= room / need;
    const Pen pen(list, font, high);
    const ImVec2 right = sheet.at(135, -317);
    const float left = right.x - length(high);
    pen.cap(left + pen.write(left, right.y, text, kIvory) + high * 0.4f, right.y, key, pad, kIvory);
}
}

void draw_quick_hints(ImDrawList* list, ImFont* font, bool pad) {
    const Sheet sheet;
    if (play_durability_prompt()) wear_prompt(list, font, sheet, pad);
    const QuickView quick = play_quick();
    if (!quick.on) return;

    struct Choice { std::string key, text; };
    std::vector<Choice> choices;
    auto offer = [&](bool wanted, int button, const char* text) {
        if (wanted) choices.push_back({ pad ? std::string(pad_button_name(button)) : tr(settings_scancode_name(settings().keys[button][0])), tr(text) });
    };
    offer(quick.drop, quick.swap ? PB_A : PB_X, quick.swap ? "Leave this one" : "Drop");
    offer(quick.sort, PB_Y, "Sort");
    offer(quick.back, PB_B, "Back");

    const Pen pen(list, font, 18 * sheet.unit);
    const float near_ = 6 * sheet.unit, apart = 22 * sheet.unit, y = sheet.at(0, -290).y;
    float whole = choices.empty() ? 0 : -apart;
    for (const Choice& c : choices) whole += pen.cap_wide(c.key) + near_ + pen.wide(c.text) + apart;
    float x = sheet.mid.x - whole / 2;
    for (const Choice& c : choices) {
        x += pen.cap(x, y, c.key, pad, kSky) + near_;
        x += pen.write(x, y, c.text, kPaper) + apart;
    }
    if (quick.swap) {
        const std::string why = tr("No room. Choose what to leave behind.");
        pen.write(sheet.mid.x - pen.wide(why) / 2, y - 29 * sheet.unit, why, kPaper);
    }
}
