#include "core/bridge.h"
#include "play.h"
#include "core/runtime.h"

namespace {
struct Sampler {
    uint32_t gate, draw, pixel;
    int owner;
};
constexpr Sampler kWater{0x036E99C4, 0x036E9AEC, 0x61C, 25}, kGround{0x036E92C8, 0x036E9550, 0x638, 29};
constexpr uint32_t kUnanswered = 0x5A17C3E9;
constexpr int kPatience = 600;

template <const Sampler& S> uint32_t pixel_at(const PPCContext& ctx) {
    const uint32_t texture = ctx.r[S.owner] + S.pixel;
    return rd32(texture) + rd32(texture + 4);
}

template <const Sampler& S> void ask(PPCContext& ctx) { wr32(pixel_at<S>(ctx), kUnanswered); }

template <const Sampler& S> bool must_wait(const PPCContext& ctx, uint32_t turn) {
    static int waited = 0;
    if (turn < 2 || (turn & 1) || rd32(pixel_at<S>(ctx)) != kUnanswered) { waited = 0; return false; }
    if (++waited < kPatience) return true;
    if (waited == kPatience) logf("ground colours: no answer for sample %u", turn / 2);
    return false;
}

void water_gate(PPCContext& ctx) {
    if (must_wait<kWater>(ctx, ctx.r[11])) ctx.r[7] = ctx.r[28] - 1;
}
void ground_gate(PPCContext& ctx) {
    if (must_wait<kGround>(ctx, ctx.r[8])) ctx.r[11] = (ctx.r[8] >> 1) - 1;
}
}

void ground_colours_install() {
    auto hook = [](uint32_t at, PPCSlotHook fn) { return ppc_slot_hook(at, rd32(at), fn); };
    if (!hook(kWater.gate, water_gate) || !hook(kWater.draw, ask<kWater>) || !hook(kGround.gate, ground_gate) || !hook(kGround.draw, ask<kGround>))
        logf("ground colours: the sampler cannot be hooked");
}
