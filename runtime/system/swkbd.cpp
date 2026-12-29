#include "core/runtime.h"
#include "menu/keyboard.h"

#include <algorithm>
#include <atomic>
#include <string>

namespace {
constexpr uint32_t kReceiver = 0xA8;
constexpr uint32_t kHidden = 0, kDisplayed = 2;

struct Target {
    uint32_t listener = 0, buffer = 0;
    int room = 0;
    std::u16string text;
};
Target g_target;
std::atomic<bool> g_up{false};
std::atomic<int> g_answer{0};

std::u16string read_text(uint32_t at, int room) {
    std::u16string s;
    for (int i = 0; at && i < room; i++) {
        const char16_t c = (char16_t)rd16(at + i * 2);
        if (!c) break;
        s += c;
    }
    return s;
}

void tell_game(PPCContext& ctx, const std::u16string& text) {
    if (!g_target.buffer || g_target.room < 1) return;
    const int n = std::min<int>((int)text.size(), g_target.room - 1);
    for (int i = 0; i < n; i++) wr16(g_target.buffer + i * 2, text[i]);
    wr16(g_target.buffer + n * 2, 0);
    if (!g_target.listener) return;
    const uint32_t table = rd32(g_target.listener), call = table ? rd32(table + 0xC) : 0;
    if (call < g_rpx.text_start || call >= g_rpx.text_end) return;
    static const uint32_t change = sys_alloc(8);
    wr32(change, 0);
    wr32(change + 4, (uint32_t)n);
    guest_call(ctx, call, {g_target.listener, change});
}

void answered(PPCContext& ctx, KeyboardAnswer which) {
    if (ctx.r[3]) wr8(ctx.r[3], 0);
    ctx.r[3] = g_up && g_answer == (int)which;
}
}

HLE_FUNC(swkbd, SwkbdSetVersion__3RplFi) { RET(0); }
HLE_FUNC(swkbd, SwkbdCreate__3RplFPUcQ3_2nn5swkbd10RegionTypeUiP8FSClient) {
    g_up = false;
    g_answer = 0;
    keyboard_hide();
    RET(1);
}
HLE_FUNC(swkbd, SwkbdDestroy__3RplFv) {
    g_up = false;
    keyboard_hide();
}
HLE_FUNC(swkbd, SwkbdSetUserSoundObj__3RplFPQ3_2nn5swkbd9ISoundObj) {}
HLE_FUNC(swkbd, SwkbdAppearKeyboard__3RplFRCQ3_2nn5swkbd11KeyboardArg) {
    const uint32_t receiver = ARG(0) + kReceiver;
    g_target = {rd32(receiver), rd32(receiver + 4), (int)rd32(receiver + 8), {}};
    g_target.room = std::clamp(g_target.room, 0, 256);
    g_target.text = read_text(g_target.buffer, g_target.room - 1);
    g_answer = 0;
    logf("swkbd: keyboard for %d letters", g_target.room - 1);
    keyboard_show(g_target.text, g_target.room - 1);
    g_up = true;
    RET(1);
}
HLE_FUNC(swkbd, SwkbdDisappearKeyboard__3RplFv) {
    g_up = false;
    keyboard_hide();
    RET(1);
}
HLE_FUNC(swkbd, SwkbdGetStateKeyboard__3RplFv) { RET(g_up ? kDisplayed : kHidden); }
HLE_FUNC(swkbd, SwkbdGetStateInputForm__3RplFv) { RET(kHidden); }
HLE_FUNC(swkbd, SwkbdCalc__3RplFRCQ3_2nn5swkbd14ControllerInfo) {
    if (!g_up) return;
    std::u16string text;
    const KeyboardAnswer now = keyboard_poll(text);
    if (text != g_target.text) {
        g_target.text = text;
        tell_game(ctx, text);
    }
    g_answer = (int)now;
}
HLE_FUNC(swkbd, SwkbdIsNeedCalcSubThreadFont__3RplFv) { RET(0); }
HLE_FUNC(swkbd, SwkbdIsNeedCalcSubThreadPredict__3RplFv) { RET(0); }
HLE_FUNC(swkbd, SwkbdCalcSubThreadFont__3RplFv) {}
HLE_FUNC(swkbd, SwkbdCalcSubThreadPredict__3RplFv) {}
HLE_FUNC(swkbd, SwkbdDrawTV__3RplFv) {}
HLE_FUNC(swkbd, SwkbdDrawDRC__3RplFv) {}
HLE_FUNC(swkbd, SwkbdIsDecideOkButton__3RplFPb) { answered(ctx, KeyboardAnswer::Done); }
HLE_FUNC(swkbd, SwkbdIsDecideCancelButton__3RplFPb) { answered(ctx, KeyboardAnswer::Cancelled); }
HLE_FUNC(swkbd, SwkbdGetKeyboardCondition__3RplFPQ3_2nn5swkbd17KeyboardCondition) {}
