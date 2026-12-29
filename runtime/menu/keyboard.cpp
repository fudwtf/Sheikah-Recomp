#include <imgui.h>
#include <imgui_internal.h>

#include "keyboard.h"
#include "core/bridge.h"
#include "core/words.h"
#include "loading_ui.h"
#include "ui.h"
#include "ui_kit.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <vector>

namespace kit = sheikah_kit;

namespace {
using Clock = std::chrono::steady_clock;

struct Entry {
    std::u16string text;
    int most = 0, picked = 0, page = 0;
    bool shift = false;
    KeyboardAnswer answer = KeyboardAnswer::None;
    Clock::time_point opened{}, answered{};
};

std::mutex g_mtx;
Entry g_entry;
std::atomic<bool> g_shown{false};
std::atomic<int64_t> g_polled{0};

int64_t now_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }

enum class Act { Letter, Shift, Page, Space, Erase, Cancel, Done };
struct Key {
    Act act;
    char16_t letter;
    float x, y, w;
};

struct Page { const char* name; std::vector<std::u16string> rows; };

const Page kLatin{"abc", {u"1234567890", u"qwertyuiop", u"asdfghjkl'", u"zxcvbnm,.-"}};
const Page kAccents{"àé", {u"àáâãäåæçèé", u"êëìíîïñòóô", u"õöøœùúûüýÿ", u"ß!?&()/:+="}};
const Page kCyrillic{"абв", {u"йцукенгшщзх", u"фывапролджэ", u"ячсмитьбюъё"}};
const Page kKana{"あ", {u"あいうえおかきくけこ", u"さしすせそたちつてと", u"なにぬねのはひふへほ", u"まみむめもやゆよわを", u"らりるれろんーっゃゅ"}};
const Page kVoiced{"が", {u"がぎぐげござじずぜぞ", u"だぢづでどばびぶべぼ", u"ぱぴぷぺぽぁぃぅぇぉ", u"ょっゃゅゎゔ・、。ー"}};

std::vector<const Page*> pages() {
    const std::string language = game_language().substr(2);
    if (language == "ja") return {&kKana, &kVoiced, &kLatin};
    if (language == "ru") return {&kCyrillic, &kLatin, &kAccents};
    return {&kLatin, &kAccents};
}

char16_t raised(char16_t c) {
    if (c >= 0x3041 && c <= 0x3094) return c + 0x60;
    if (c >= u'a' && c <= u'z') return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;
    if (c == 0xFF) return 0x178;
    if (c == 0x153) return 0x152;
    if (c >= 0x430 && c <= 0x44F) return c - 32;
    if (c >= 0x450 && c <= 0x45F) return c - 80;
    return c;
}

std::string utf8(const std::u16string& s) {
    std::string out;
    char one[5];
    for (const char16_t c : s) out += ImTextCharToUtf8(one, c);
    return out;
}

bool blank(const std::u16string& s) { return s.find_first_not_of(u" \u3000") == std::u16string::npos; }

bool allowed(unsigned int c) { return c >= 32 && c != 127 && !(c >= 0x80 && c < 0xA0) && c < 0xFFFE && !(c >= 0xD800 && c < 0xF900); }

void type(Entry& e, char16_t c) {
    if ((int)e.text.size() < e.most) e.text += c;
}

void answer(Entry& e, KeyboardAnswer how) {
    if (how == KeyboardAnswer::Done && blank(e.text)) return;
    e.answer = how;
    e.answered = Clock::now();
}

std::vector<Key> layout(const Entry& e, const Page& page) {
    std::vector<Key> keys;
    float y = 0;
    for (const std::u16string& row : page.rows) {
        const float w = 10.0f / row.size();
        for (size_t i = 0; i < row.size(); i++) keys.push_back({Act::Letter, e.shift ? raised(row[i]) : row[i], i * w, y, w});
        y++;
    }
    float x = 0;
    for (const auto& [act, w] : {std::pair{Act::Shift, 1.5f}, {Act::Page, 1.2f}, {Act::Space, 2.3f}, {Act::Erase, 1.6f}, {Act::Cancel, 1.8f}, {Act::Done, 1.6f}}) {
        keys.push_back({act, 0, x, y, w});
        x += w;
    }
    return keys;
}

int beside(const std::vector<Key>& keys, int from, int dx, int dy) {
    const Key& k = keys[from];
    const float mid = k.x + k.w / 2, last = keys.back().y;
    float row = k.y + dy;
    if (row < 0) row = last;
    if (row > last) row = 0;
    int best = from;
    float near_ = 1e9f;
    for (int i = 0; i < (int)keys.size(); i++) {
        if (keys[i].y != row || (dx && i == from)) continue;
        float d = keys[i].x + keys[i].w / 2 - mid;
        if (dx) {
            d *= dx;
            if (d < 0) d += 100;
        }
        if (std::fabs(d) < near_) { near_ = std::fabs(d); best = i; }
    }
    return best;
}

void use(Entry& e, const Key& k, int page_count) {
    switch (k.act) {
    case Act::Letter: type(e, k.letter); break;
    case Act::Space: type(e, u' '); break;
    case Act::Shift: e.shift = !e.shift; break;
    case Act::Page: e.page = (e.page + 1) % page_count; break;
    case Act::Erase: if (!e.text.empty()) e.text.pop_back(); break;
    case Act::Cancel: answer(e, KeyboardAnswer::Cancelled); break;
    case Act::Done: answer(e, KeyboardAnswer::Done); break;
    }
}

int find_act(const std::vector<Key>& keys, Act act) {
    for (int i = 0; i < (int)keys.size(); i++)
        if (keys[i].act == act) return i;
    return 0;
}
}

bool keyboard_open() { return g_shown && now_ms() - g_polled < 1500; }

void keyboard_show(const std::u16string& text, int most) {
    std::lock_guard lk(g_mtx);
    g_entry = {};
    g_entry.most = std::max(1, most);
    g_entry.text = text.substr(0, g_entry.most);
    g_entry.picked = 10;
    g_entry.shift = text.empty() && game_language().substr(2) != "ja";
    g_entry.opened = Clock::now();
    g_polled = now_ms();
    g_shown = true;
}

void keyboard_hide() { g_shown = false; }

KeyboardAnswer keyboard_poll(std::u16string& text) {
    std::lock_guard lk(g_mtx);
    g_polled = now_ms();
    text = g_entry.text;
    return g_entry.answer;
}

void keyboard_draw(ImFont* font) {
    if (!keyboard_open()) return;
    std::lock_guard lk(g_mtx);
    Entry& e = g_entry;
    const std::vector<const Page*> all = pages();
    e.page %= (int)all.size();
    std::vector<Key> keys = layout(e, *all[e.page]);
    e.picked = std::clamp(e.picked, 0, (int)keys.size() - 1);

    const ImGuiIO& io = ImGui::GetIO();
    const float wanted = std::min(io.DisplaySize.x / 1280.0f, io.DisplaySize.y / 720.0f) * std::clamp(settings().ui_size / 100.0f, 0.8f, 1.2f);
    const float unit = std::max(wanted, std::min({ 0.85f, io.DisplaySize.x / 620.0f, io.DisplaySize.y / 560.0f }));
    const float cell = 52 * unit, tall = 40 * unit, gap = 5 * unit, pad = 16 * unit, line = 24 * unit, field = 44 * unit;
    const int rows = (int)keys.back().y + 1;
    const ImVec2 size(cell * 10 + pad * 2, pad * 2 + field + pad * 0.6f + tall * rows + line * 1.4f);
    const ImVec2 at(std::round((io.DisplaySize.x - size.x) / 2), std::round(io.DisplaySize.y - size.y - 24 * unit));
    const ImVec2 grid(at.x + pad, at.y + pad + field + pad * 0.6f);
    auto corner = [&](const Key& k) { return ImVec2(grid.x + k.x * cell + gap / 2, grid.y + k.y * tall + gap / 2); };
    auto far_corner = [&](const Key& k) { return ImVec2(grid.x + (k.x + k.w) * cell - gap / 2, grid.y + (k.y + 1) * tall - gap / 2); };

    if (e.answer == KeyboardAnswer::Cancelled && Clock::now() - e.answered > std::chrono::seconds(3)) e.answer = KeyboardAnswer::None;
    const bool ready = Clock::now() - e.opened > std::chrono::milliseconds(250) && e.answer == KeyboardAnswer::None;
    int over = -1;
    for (int i = 0; i < (int)keys.size(); i++) {
        const ImVec2 a = corner(keys[i]), b = far_corner(keys[i]);
        if (io.MousePos.x >= a.x && io.MousePos.x < b.x && io.MousePos.y >= a.y && io.MousePos.y < b.y) over = i;
    }
    if (ready) {
        auto pressed = [](std::initializer_list<ImGuiKey> any, bool repeat) {
            for (const ImGuiKey k : any)
                if (ImGui::IsKeyPressed(k, repeat)) return true;
            return false;
        };
        const int count = (int)all.size();
        const int before = e.page;
        const bool was = e.shift;
        for (const ImWchar c : io.InputQueueCharacters)
            if (allowed(c)) { type(e, (char16_t)c); e.shift = false; }
        if (over >= 0 && (io.MouseDelta.x || io.MouseDelta.y || ImGui::IsMouseClicked(0))) e.picked = over;
        int dx = pressed({ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight}, true) - pressed({ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft}, true);
        int dy = pressed({ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown}, true) - pressed({ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp}, true);
        if (dx) e.picked = beside(keys, e.picked, dx, 0);
        if (dy) e.picked = beside(keys, e.picked, 0, dy);
        const bool click = over >= 0 && ImGui::IsMouseClicked(0);
        if (click || pressed({ImGuiKey_GamepadFaceDown}, false)) {
            const Key k = keys[e.picked];
            use(e, k, count);
            if (k.act == Act::Letter) e.shift = false;
        }
        if (pressed({ImGuiKey_GamepadFaceRight}, false) && e.text.empty()) answer(e, KeyboardAnswer::Cancelled);
        else if (pressed({ImGuiKey_Backspace, ImGuiKey_GamepadFaceRight}, true) && !e.text.empty()) e.text.pop_back();
        if (pressed({ImGuiKey_GamepadFaceLeft}, false)) type(e, u' ');
        if (pressed({ImGuiKey_GamepadFaceUp}, false)) e.shift = !e.shift;
        if (pressed({ImGuiKey_GamepadR1}, false)) e.page = (e.page + 1) % count;
        if (pressed({ImGuiKey_GamepadL1}, false)) e.page = (e.page + count - 1) % count;
        if (pressed({ImGuiKey_Escape}, false)) answer(e, KeyboardAnswer::Cancelled);
        if (pressed({ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_GamepadStart}, false)) answer(e, KeyboardAnswer::Done);
        if (before != e.page || was != e.shift) {
            const Act act = keys[e.picked].act;
            keys = layout(e, *all[e.page]);
            e.picked = act == Act::Letter ? std::min(e.picked, find_act(keys, Act::Shift) - 1) : find_act(keys, act);
        }
    }

    ImDrawList* list = ImGui::GetForegroundDrawList();
    const float round = 7 * unit, letters = 22 * unit, small = 16 * unit;
    auto middle = [&](ImVec2 a, ImVec2 b, float height, ImU32 colour, const std::string& text) {
        ImVec2 wide = font->CalcTextSizeA(height, FLT_MAX, 0, text.c_str());
        if (const float room = b.x - a.x - gap; wide.x > room) { height *= room / wide.x; wide = font->CalcTextSizeA(height, FLT_MAX, 0, text.c_str()); }
        list->AddText(font, height, ImVec2(std::round((a.x + b.x - wide.x) / 2), std::round((a.y + b.y - wide.y) / 2)), colour, text.c_str());
    };
    sheikah_loading::draw_card(list, at, ImVec2(at.x + size.x, at.y + size.y), 1.0f, 14 * unit);

    const ImVec2 f0(at.x + pad, at.y + pad), f1(at.x + size.x - pad, f0.y + field);
    list->AddRectFilled(f0, f1, kit::col(kit::text_v(0.08f)), round);
    const std::string shown = utf8(e.text), counted = std::to_string(e.text.size()) + " / " + std::to_string(e.most);
    const float big = 26 * unit, text_y = (f0.y + f1.y - big) / 2, text_w = font->CalcTextSizeA(big, FLT_MAX, 0, shown.c_str()).x;
    list->AddText(font, big, ImVec2(f0.x + pad * 0.7f, text_y), kit::col(kit::text_v()), shown.c_str());
    if (std::fmod(ImGui::GetTime(), 1.0) < 0.55)
        list->AddRectFilled(ImVec2(f0.x + pad * 0.7f + text_w + 2 * unit, text_y), ImVec2(f0.x + pad * 0.7f + text_w + 4 * unit, text_y + big), kit::col(kit::accent_v()));
    const float count_w = font->CalcTextSizeA(small, FLT_MAX, 0, counted.c_str()).x;
    list->AddText(font, small, ImVec2(f1.x - pad * 0.7f - count_w, (f0.y + f1.y - small) / 2), kit::col(kit::text_v(0.6f)), counted.c_str());

    for (int i = 0; i < (int)keys.size(); i++) {
        const Key& k = keys[i];
        const ImVec2 a = corner(k), b = far_corner(k);
        const bool picked = i == e.picked, on = k.act == Act::Shift && e.shift, off = k.act == Act::Done && blank(e.text);
        list->AddRectFilled(a, b, kit::col(picked ? kit::accent_v(0.92f) : on ? kit::accent_v(0.35f) : kit::text_v(k.act == Act::Letter ? 0.12f : 0.18f)), round);
        const ImU32 colour = kit::col(picked ? ImVec4(0.02f, 0.07f, 0.09f, off ? 0.5f : 1.0f) : kit::text_v(off ? 0.4f : 1.0f));
        switch (k.act) {
        case Act::Letter: middle(a, b, letters, colour, utf8({k.letter})); break;
        case Act::Shift: middle(a, b, small, colour, "Shift"); break;
        case Act::Page: middle(a, b, small, colour, all[(e.page + 1) % all.size()]->name); break;
        case Act::Space: middle(a, b, small, colour, tr("Space")); break;
        case Act::Erase: middle(a, b, small, colour, tr("Delete")); break;
        case Act::Cancel: middle(a, b, small, colour, tr("Cancel")); break;
        case Act::Done: middle(a, b, small, colour, tr("Done")); break;
        }
    }

    std::string hint;
    if (g_ui_input_source == 1) {
        for (const auto& [button, what] : {std::pair{PB_B, "Delete"}, {PB_Y, "Space"}, {PB_X, "Shift"}, {PB_PLUS, "Done"}})
            hint += (hint.empty() ? "" : "     ") + std::string(pad_button_name(button)) + ": " + tr(what);
    } else {
        hint = std::string("Enter: ") + tr("Done") + "     Esc: " + tr("Cancel");
    }
    middle(ImVec2(f0.x, at.y + size.y - pad * 0.6f - line), ImVec2(f1.x, at.y + size.y - pad * 0.4f), small, kit::col(kit::text_v(0.7f)), hint);
}
