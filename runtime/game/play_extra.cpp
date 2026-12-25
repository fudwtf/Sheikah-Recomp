#include "play.h"
#include "play_guest.h"
#include "core/bridge.h"
#include "menu/ui.h"
#include "world_data.h"

#include <utility>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

using namespace guest;

namespace {
constexpr uint32_t kWorld = 0x1047BE88;
constexpr uint32_t kBloodStart = 0x0365F194, kBloodDone = 0x0365F204, kBloodSave = 0x034DE3D0, kForecastDay = 0x03665AC0;

std::atomic<uint32_t> g_clock{0};

uint32_t clock_object() {
    const uint32_t w = rd32(kWorld);
    return w && rd32(w + 0x45C) ? rd32(rd32(w + 0x464)) : 0;
}

float g_wanted_hour = -1;

void on_clock(PPCContext& ctx) {
    const uint32_t at = ctx.r[30];
    g_clock = at;
    if (g_wanted_hour >= 0) {
        wrf32(at + 0x98, g_wanted_hour * 15.0f);
        ctx.f[31].ps0 = ctx.f[31].ps1 = g_wanted_hour * 15.0f;
        g_wanted_hour = -1;
        return;
    }
    const Settings& s = settings();
    const double step = ctx.f[27].ps0, k = s.freeze_time ? 0 : 24.0 / std::max(24, s.day_length);
    const double back = rdf32(at + 0x98) - step * (1 - k);
    if (k < 1 && back > 0) wrf32(at + 0x98, (float)back);
}

double leaned(double chance, int lean) {
    if (chance <= 0 || chance >= 1 || !lean) return chance;
    if (lean >= 3) return lean - 3;
    const double odds = chance / (1 - chance) * (lean == 1 ? 0.5 : 2.0);
    return odds / (1 + odds);
}

int forecast(unsigned roll, unsigned clear, unsigned cloudy, unsigned rain, unsigned heavy) {
    enum { Clear, Cloudy, Rain, Heavy, Storm = 7 };
    const Settings& s = settings();
    const double dry = clear + cloudy, wet = rain + heavy, fair = dry + wet;
    if (roll > 98 || fair <= 0 || fair > 100) return -1;
    for (unsigned only : {clear, cloudy, rain, heavy})
        if (only >= 99) return -1;
    const double storm = leaned(std::max(0.0, 99 - fair) / 99, s.storm_frequency);
    const double wetness = leaned(wet / fair, s.rain_frequency);
    double pour = wet > 0 ? heavy / wet : 0;
    if (s.rain_intensity == 1) pour *= 0.5;
    if (s.rain_intensity == 2) pour = 0.5 + pour * 0.5;
    const std::pair<int, double> odds[] = {
        {Clear, (1 - storm) * (1 - wetness) * (dry > 0 ? clear / dry : 1)},
        {Cloudy, (1 - storm) * (1 - wetness) * (dry > 0 ? cloudy / dry : 0)},
        {Rain, (1 - storm) * wetness * (1 - pour)},
        {Heavy, (1 - storm) * wetness * pour},
    };
    double left = (roll + 0.5) / 99;
    for (const auto& [type, part] : odds)
        if ((left -= part) < 0) return type;
    return storm > 0 ? Storm : Clear;
}

void on_forecast(PPCContext& ctx) {
    const int type = forecast(ctx.r[24] - 1, ctx.r[25], ctx.r[28], ctx.r[29], ctx.r[3]);
    if (type < 0) return;
    ctx.r[25] = type == 0 ? 1000 : 0;
    ctx.r[28] = type == 1 ? 1000 : 0;
    ctx.r[29] = type == 2 ? 1000 : 0;
    ctx.r[3] = type == 3 ? 1000 : 0;
    ctx.r[24] = 1;
    ctx.cmp_s(0, 1, (int32_t)ctx.r[25]);
}

std::atomic<int> g_weather_now{0};
std::atomic<bool> g_weather_refresh{false};

void on_weather(PPCContext& ctx) {
    if (g_weather_refresh.exchange(false)) {
        const PPCContext saved = ctx;
        for (int day = 0; day < 3; day++) guest_call(ctx, kForecastDay, {saved.r[30]});
        memcpy(ctx.r, saved.r, sizeof ctx.r);
        memcpy(ctx.f, saved.f, sizeof ctx.f);
        memcpy(ctx.crb, saved.crb, sizeof ctx.crb);
        ctx.lr = saved.lr;
        ctx.ctr = saved.ctr;
    }
    const int w = settings().weather;
    uint32_t t = ctx.r[26];
    if (w >= 3) t = (uint32_t)w - 3;
    else if (w == 1 && (t == 2 || t == 3 || t >= 6)) t = 1;
    else if (w == 2 && t == 6) t = 1;
    else if (w == 2 && t == 7) t = 2;
    ctx.r[26] = t;
    if (g_weather_now.exchange((int)t) != (int)t) logf("play: weather %u", t);
}

struct Hook { uint32_t at, original; PPCSlotHook fn; bool on = false; };
enum { kClockHook, kForecast, kWeather };
Hook g_hooks[] = {
    {0x03660018, 0xD0DE00B0, on_clock},
    {0x0366523C, 0x3BE00007, on_forecast},
    {0x03668FEC, 0x9B5E0018, on_weather},
};

void set_hook(int i, bool on) {
    Hook& h = g_hooks[i];
    if (h.on == on) return;
    h.on = on;
    if (!h.original) h.original = rd32(h.at);
    if (!ppc_slot_hook(h.at, h.original, on ? h.fn : nullptr)) logf("play: %08X cannot be hooked", h.at);
}

void keep_weather(bool on) {
    static bool now = false;
    if (now == on) return;
    now = on;
    constexpr uint32_t kSteadyWeather = 0x03668FCC;
    if (!ppc_slot_word(kSteadyWeather, on ? 0x60000000 : 0)) logf("play: %08X cannot be changed", kSteadyWeather);
}
}

float extra_hour() {
    const uint32_t c = clock_object();
    return c ? rdf32(c + 0x98) / 15.0f : 0;
}

void extra_set_hour(float hour) {
    if (clock_object()) {
        g_wanted_hour = std::clamp(hour, 0.0f, 23.98f);
        logf("play: the time is now %.2f", hour);
    }
}

void extra_blood_moon(PPCContext& ctx) {
    const uint32_t c = clock_object();
    if (!c || !stage_is_field()) return;
    static const uint32_t text = sys_alloc(0x40);
    strcpy((char*)g_mem + text, "BloodyMoon");
    wr32(text + 0x20, text);
    wr32(text + 0x24, kTextTable);
    wr32(text + 0x28, 0x10301884);
    wr32(text + 0x2C, kTextTable);
    guest_call(ctx, kBloodStart, {c});
    guest_call(ctx, kBloodDone, {c});
    if (rd32(kFader)) guest_call(ctx, kBloodSave, {rd32(kFader), text + 0x20, text + 0x28});
    wr8(c + 0x12A, 0);
    logf("play: blood moon asked for");
}

void extra_tick() {
    const Settings& s = settings();
    set_hook(kClockHook, s.freeze_time || s.day_length != 24 || g_wanted_hour >= 0);
    const int mood = s.rain_frequency | s.storm_frequency << 4 | s.rain_intensity << 8;
    set_hook(kForecast, mood);
    static int before = 0;
    if (mood != before) { before = mood; g_weather_refresh = true; }
    const bool weather = s.weather || g_weather_refresh;
    set_hook(kWeather, weather);
    keep_weather(weather);
}
