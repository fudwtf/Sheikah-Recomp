#include "core/runtime.h"
#include "input/actions.h"
#include "pane_edits.h"
#include "play.h"
#include "play_guest.h"
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

using namespace guest;

namespace {
constexpr int kPromptScreen = 12;
constexpr uint32_t kTurn = 0x30, kAlpha = 0x46, kAnchor = 0x47, kText = 0xA4, kTextFont = 0xB4, kTextSize = 0xB8, kTextFlags = 0xD0, kTextAlign = 0xD1;

enum Place { Right, Bottom, Top, West };
constexpr float kReach = 26;
struct Spot { float x, y, angle; };
constexpr Spot kSpots[] = {{kReach, 0, 0}, {0, -kReach, -90}, {0, kReach, 90}, {-kReach, 0, 180}};
constexpr std::string_view kLetters = "ABXY";

using Places = std::array<int, 4>;
constexpr Places kUsual = {Right, Bottom, Top, West};

constexpr Places places_from(std::string_view around) {
    Places p{};
    for (int i = 0; i < 4; i++) p[i] = int(around.find(kLetters[i]));
    return p;
}

std::string_view name_of(uint32_t pane) { return (const char*)g_mem + pane + kPaneName; }

template <typename F> void each_child(uint32_t pane, F f) {
    const uint32_t end = pane + kPaneChildren;
    int left = 100;
    for (uint32_t c = rd32(end); is_heap(c) && c != end && left--; c = rd32(c)) f(c);
}

class Prompt {
public:
    void attach(uint32_t pane, int letter) {
        pane_ = pane, letter_ = letter, letters_ = kUsual, place_ = letter;
        edits_.forget();
        mirrored_ = false;
    }
    uint32_t pane() const { return pane_; }

    void arrange(int place, const Places& letters) {
        if (place != place_ || letters != letters_) {
            edits_.undo();
            if (mirrored_) turn_texts(pane_, false);
            place_ = place, letters_ = letters;
            mirrored_ = (place == West) != (letter_ == West);
            if (place != letter_ || letters != kUsual) lay_out(pane_);
            if (mirrored_) turn_texts(pane_, false);
        }
        edits_.hold();
    }

private:
    static bool belongs_to_button(std::string_view n) { return n.starts_with("N_Btn") || n.starts_with("N_Capture") || n.starts_with("N_Attention"); }

    void lay_out(uint32_t pane) {
        each_child(pane, [&](uint32_t c) {
            const std::string_view name = name_of(c);
            const Spot &from = kSpots[letter_], &to = kSpots[place_];
            if (belongs_to_button(name)) {
                const float off = rdf32(c + kPaneMove) - from.x;
                edits_.set(c, kPaneMove, to.x + (mirrored_ ? -off : off));
                edits_.shift(c, kPaneMove + 4, to.y - from.y);
                if (mirrored_) mirror(c);
            } else if (name.starts_with("P_Base")) {
                edits_.shift(c, kTurn, to.angle - from.angle);
            } else if (const size_t which = name.size() == 6 && name.starts_with("T_") ? kLetters.find(name[2]) : kLetters.npos; which != kLetters.npos) {
                edits_.shift(c, kPaneMove, kSpots[letters_[which]].x - kSpots[which].x);
                edits_.shift(c, kPaneMove + 4, kSpots[letters_[which]].y - kSpots[which].y);
            } else {
                lay_out(c);
            }
        });
    }

    void mirror(uint32_t group) {
        each_child(group, [&](uint32_t c) {
            edits_.set(c, kPaneMove, -rdf32(c + kPaneMove));
            if (name_of(c).starts_with("W_")) edits_.set(c, kPaneScale, -rdf32(c + kPaneScale));
            mirror(c);
        });
    }

    void turn_texts(uint32_t pane, bool inside) {
        each_child(pane, [&](uint32_t c) {
            const bool within = inside || belongs_to_button(name_of(c));
            if (within && name_of(c).starts_with("T_")) {
                for (const uint32_t field : {kAnchor, kTextAlign}) {
                    const uint8_t v = rd8(c + field), across = v & 3;
                    if (across) wr8(c + field, uint8_t((v & ~3) | (3 - across)));
                }
                wr8(c + kTextFlags, rd8(c + kTextFlags) | 0x20);
                wr8(c + kPaneFlags, rd8(c + kPaneFlags) | 0x10);
            }
            turn_texts(c, within);
        });
    }

    uint32_t pane_ = 0;
    int letter_ = 0, place_ = 0;
    Places letters_ = kUsual;
    bool mirrored_ = false;
    PaneEdits edits_;
};

class PromptScreen {
public:
    bool ready() {
        const uint32_t root = screen_root(kPromptScreen);
        if (root && pane_is(all_, "N_InOut_00") && rd32(all_ + kPaneParent) == root && pane_is(prompts_[0].pane(), "N_A_00")) return true;
        lose();
        const uint32_t all = root ? find_pane(root, "N_InOut_00", 4) : 0;
        if (!all) return false;
        for (int i = 0; i < 4; i++) {
            const uint32_t pane = find_pane(all, (std::string("N_") + kLetters[i] + "_00").c_str(), 8);
            if (!pane) return lose(), false;
            prompts_[i].attach(pane, i);
        }
        all_ = all;
        draw_letters_as_icons(root);
        return true;
    }
    void lose() { all_ = 0; }
    Prompt& operator[](int letter) { return prompts_[letter]; }

    int alpha() const {
        const auto shown = [](uint32_t pane) { return rd8(pane + kPaneFlags) & 1; };
        return all_ && shown(all_) && shown(prompts_[0].pane()) ? rd8(all_ + kAlpha) : 0;
    }

    std::u16string action_text() const {
        std::u16string text;
        const uint32_t pane = alpha() ? find_pane(prompts_[0].pane(), "T_GuideA_01", 12) : 0, from = pane ? rd32(pane + kText) : 0;
        for (uint32_t at = from; is_heap(from & ~3u) && text.size() < 64 && rd16(at); at += 2) text += char16_t(rd16(at));
        return text;
    }

private:
    void draw_letters_as_icons(uint32_t root) {
        const uint32_t icon = find_pane(root, "T_Icon_00", 14), font = icon ? rd32(icon + kTextFont) : 0;
        if (!is_heap(font)) return;
        make_room(font);
        for (const Prompt& p : prompts_) replace(p.pane(), font);
    }

    void replace(uint32_t pane, uint32_t font) {
        each_child(pane, [&](uint32_t c) {
            const std::string_view name = name_of(c);
            const size_t which = name.size() == 6 && name.starts_with("T_") ? kLetters.find(name[2]) : kLetters.npos;
            const uint32_t text = which == kLetters.npos ? 0 : rd32(c + kText);
            if (is_heap(text & ~3u) && rd16(text) != kLetterCodes[which]) {
                wr16(text, uint16_t(kLetterCodes[which]));
                wr32(c + kTextFont, font);
                const float size = 1.25f * rdf32(c + kTextSize + 4);
                wrf32(c + kTextSize, size), wrf32(c + kTextSize + 4, size);
                wr8(c + kTextFlags, rd8(c + kTextFlags) | 0x20);
            }
            replace(c, font);
        });
    }

    static void make_room(uint32_t font) {
        constexpr uint32_t kToWidths = 0x10, kFirstWidth = 8, kWidthBytes = 3;
        const auto section = [](uint32_t at, std::string_view tag) { return is_heap(at) && std::string_view((const char*)g_mem + at - 8, 4) == tag; };
        for (uint32_t field = font; field < font + 0x60; field += 4) {
            const uint32_t info = rd32(field);
            if (!section(info, "FINF")) continue;
            const uint32_t widths = rd32(info + kToWidths);
            if (!section(widths, "CWDH")) break;
            for (const int code : kLetterCodes) memcpy(g_mem + widths + kFirstWidth + kIconIndex(code) * kWidthBytes, g_mem + widths + kFirstWidth, kWidthBytes);
            return;
        }
        logf("prompts: icon font widths not found");
    }

    uint32_t all_ = 0;
    std::array<Prompt, 4> prompts_;
};

PromptScreen g_screen;
std::atomic<int> g_shown_input[2][4], g_swapped{-1};

int place_of(int pad_input) {
    constexpr int inputs[] = {SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_WEST};
    const auto it = std::find(std::begin(inputs), std::end(inputs), pad_input);
    return it == std::end(inputs) ? -1 : int(it - inputs);
}

bool nintendo_pad() {
    const int icons = settings().button_icons;
    return icons == 0 || icons == 4 || ((icons == 1 || icons == 6) && !g_pad_family.load());
}

bool rune_in_hand() {
    static std::u16string rune_text;
    static bool in_hand = false;
    const std::u16string text = g_screen.action_text();
    if (action_asked(ACT_RUNE, 0.15)) {
        if (!text.empty()) rune_text = text;
        in_hand = true;
    } else if (!text.empty()) {
        in_hand = text == rune_text;
    }
    return in_hand;
}

int input_shown(bool keyboard, int letter, bool playing, int instead) {
    const Settings& s = settings();
    const int button = PB_A + letter;
    if (instead >= 0)
        if (const int input = (keyboard ? s.act_keys : s.act_pads)[instead][0]; input != kUnbound) return input;
    if (playing)
        if (const int input = action_prompt(!keyboard, button); input != kUnbound) return input;
    return keyboard ? s.keys[button][0] : s.pad[button];
}
}

void hud_positions(int pos[4]) {
    constexpr Places layouts[] = {kUsual, kUsual, places_from("BAXY"), places_from("BAYX"), places_from("ABYX"), places_from("XAYB")};
    const Settings& s = settings();
    Places places = kUsual;
    if (s.button_layout && !(s.button_layout == 3 && !nintendo_pad())) {
        places = layouts[s.button_layout];
    } else {
        const auto as_bound = [](const std::array<int, 4>& inputs) {
            Places p, sorted;
            std::transform(inputs.begin(), inputs.end(), p.begin(), place_of);
            sorted = p;
            std::sort(sorted.begin(), sorted.end());
            return sorted == kUsual ? p : kUsual;
        };
        places = as_bound({s.pad[PB_A], s.pad[PB_B], s.pad[PB_X], s.pad[PB_Y]});
        if (places == kUsual) places = as_bound({s.act_pads[ACT_INTERACT][0], s.act_pads[ACT_CANCEL][0], s.act_pads[ACT_JUMP][0], s.act_pads[ACT_ATTACK][0]});
    }
    std::copy(places.begin(), places.end(), pos);
}

int prompt_face(bool pad, int button) { return g_shown_input[!pad][button]; }
int prompt_swapped_letter() { return g_swapped; }
bool prompt_a_up() { return g_screen.alpha() >= 0x80; }

void prompts_tick(bool world) {
    const Settings& s = settings();
    const bool ready = world && g_screen.ready();
    if (!ready) g_screen.lose();
    const bool playing = ready && s.prompts_follow && !g_game_menu, rune = playing && rune_in_hand();
    const bool cycle = playing && !rune && action_asked(ACT_CYCLE_GO, 0.25);
    int swapped = -1;
    if (ready) {
        Places places, with_rune;
        hud_positions(places.data());
        with_rune = places;
        if (const int wanted = rune ? place_of(s.act_pads[ACT_RUNE][0]) : -1; wanted >= 0 && wanted != West && places[0] != West && wanted != places[0]) {
            swapped = int(std::find(places.begin(), places.end(), wanted) - places.begin());
            std::swap(with_rune[0], with_rune[swapped]);
        }
        for (int i = 0; i < 4; i++) g_screen[i].arrange(i ? places[i] : with_rune[0], i ? places : with_rune);
    }
    static bool rune_before = false;
    if (std::exchange(rune_before, rune) != rune) return;
    g_swapped = swapped;
    for (const bool keyboard : {false, true})
        for (int i = 0; i < 4; i++) {
            const int instead = rune && i == 0 ? ACT_RUNE : cycle && i == 0 ? ACT_CYCLE_GO : cycle && i == 1 ? ACT_CYCLE_STOP : -1;
            g_shown_input[keyboard][i] = input_shown(keyboard, i, playing, instead);
        }
}
