#pragma once
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>

#include "imgui.h"

namespace sheikah_loading {

inline float saturate(float x) { return std::clamp(x, 0.0f, 1.0f); }
inline float smoothstep(float x) { x = saturate(x); return x * x * (3 - 2 * x); }
inline float frac(float x) { return x - std::floor(x); }

inline ImU32 rgba(int r, int g, int b, float a) { return IM_COL32(r, g, b, (int)(saturate(a) * 255.0f + 0.5f)); }
inline ImU32 accent(float a) { return rgba(72, 214, 240, a); }
inline ImU32 ivory(float a) { return rgba(238, 244, 242, a); }
inline ImU32 shade(float a) { return rgba(0, 0, 0, a); }

inline float unit(ImVec2 size) { return std::max(0.5f, std::min(size.y / 1080.0f, size.x / 1920.0f)); }

constexpr float kPanSpeed = 0.012f;
constexpr float kDarken = 0.45f;

inline void draw_cover(ImDrawList* dl, ImTextureID tex, int tw, int th, ImVec2 size, float alpha, double age, double life)
{
    if (!tex || alpha <= 0.0f || size.x <= 0 || size.y <= 0 || tw <= 0 || th <= 0)
        return;
    const float sa = size.x / size.y, ta = (float)tw / (float)th;
    const float fit_w = std::max(1.0f, ta / sa), fit_h = std::max(1.0f, sa / ta);
    const float span = kPanSpeed * (float)life;
    const float zoom = std::max(1.04f, (1.0f + span) / fit_w);
    const float w = fit_w * zoom, h = fit_h * zoom;
    const float start = (w - 1.0f - span) * 0.5f;
    const float travel = kPanSpeed * (float)std::clamp(age, 0.0, life);
    const float u0 = (start + travel) / w, uw = 1.0f / w;
    const float vh = 1.0f / h, v0 = (1.0f - vh) * 0.5f;
    dl->AddImage(tex, ImVec2(0, 0), size, ImVec2(u0, v0), ImVec2(u0 + uw, v0 + vh), rgba(255, 255, 255, alpha));
}

struct Slide { ImTextureID tex; int w, h; };

inline void draw_slideshow(ImDrawList* dl, const Slide* slides, size_t n, ImVec2 size, float alpha, double t, double interval)
{
    if (n == 0)
        return;
    interval = std::max(1.0, interval);
    const double xfade = std::min(1.5, interval * 0.3), life = interval + xfade;
    const long slot = (long)(t / interval);
    const double into = t - slot * interval;
    const Slide& cur = slides[slot % n];
    if (slot > 0 && into < xfade && n > 1)
    {
        const Slide& prev = slides[(slot + n - 1) % n];
        draw_cover(dl, prev.tex, prev.w, prev.h, size, alpha, into + interval, life);
        draw_cover(dl, cur.tex, cur.w, cur.h, size, alpha * smoothstep((float)(into / xfade)), into, life);
    }
    else
        draw_cover(dl, cur.tex, cur.w, cur.h, size, alpha * smoothstep((float)(t / 0.6)), into, life);
    dl->AddRectFilled(ImVec2(0, 0), size, shade(alpha * kDarken));
}

inline void text(ImDrawList* dl, ImFont* font, float fs, ImVec2 p, ImU32 col, float a, const char* s)
{
    const float o = std::max(1.0f, fs * 0.05f);
    dl->AddText(font, fs, ImVec2(p.x + o, p.y + o), shade(a * 0.55f), s);
    dl->AddText(font, fs, p, col, s);
}

inline float text_width(ImFont* font, float fs, const char* s) { return font->CalcTextSizeA(fs, FLT_MAX, 0, s).x; }

inline void draw_card(ImDrawList* dl, ImVec2 p0, ImVec2 p1, float a, float r)
{
    dl->AddRectFilled(ImVec2(p0.x, p0.y + r * 0.25f), ImVec2(p1.x, p1.y + r * 0.35f), shade(a * 0.25f), r);
    dl->AddRectFilled(p0, p1, rgba(3, 9, 13, a * 0.82f), r);
    dl->AddRect(p0, p1, ivory(a * 0.10f), r);
}

inline void draw_title(ImDrawList* dl, ImFont* font, ImVec2 size, float a, const char* title = "Sheikah Recomp")
{
    const float fs = std::max(28.0f, size.y * 0.075f), margin = size.y * 0.05f;
    const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0, title);
    const ImVec2 p(size.x - ts.x - margin, size.y - ts.y - margin);
    dl->AddText(font, fs, ImVec2(p.x + 2, p.y + 3), shade(a * 0.55f), title);
    dl->AddText(font, fs, p, ivory(a), title);
}

struct Bar {
    ImVec2 p0, p1;
    float label_fs, small_fs;
};

inline Bar bar_layout(ImVec2 size, float y_frac = 0.5f)
{
    const float u = unit(size);
    const float w = std::min(size.x - 64.0f, std::clamp(size.x * 0.36f, 420.0f, 760.0f * std::max(1.0f, u)));
    const float h = std::max(8.0f, 12.0f * u);
    const float cx = size.x / 2, y = size.y * y_frac - h / 2;
    return { ImVec2(cx - w / 2, y), ImVec2(cx + w / 2, y + h), std::max(20.0f, 30.0f * u), std::max(15.0f, 21.0f * u) };
}

struct BarText {
    const char* label = nullptr;
    const char* prev_label = nullptr;
    float label_mix = 1.0f;
    const char* detail = nullptr;
    const char* extra = nullptr;
    bool percent = true;
};

inline void text_center(ImDrawList* dl, ImFont* font, float fs, float cx, float y, ImU32 col, float a, const char* s)
{
    text(dl, font, fs, ImVec2(cx - text_width(font, fs, s) / 2, y), col, a, s);
}

inline void draw_bar(ImDrawList* dl, ImFont* font, const Bar& b, float a, float progress, double t, const BarText& tx)
{
    if (a <= 0.0f)
        return;
    const float w = b.p1.x - b.p0.x, h = b.p1.y - b.p0.y, r = h * 0.5f, cx = (b.p0.x + b.p1.x) / 2;
    const float ly = b.p0.y - b.label_fs * 0.55f - b.label_fs;
    const bool determinate = progress >= 0.0f;
    const float p = determinate ? saturate(progress) : 0.0f;

    if (tx.prev_label && tx.label_mix < 1.0f)
        text_center(dl, font, b.label_fs, cx, ly, ivory(a * (1.0f - tx.label_mix)), a * (1.0f - tx.label_mix), tx.prev_label);
    if (tx.label)
    {
        const float la = a * tx.label_mix;
        char pct[8] = {};
        if (determinate && tx.percent)
            snprintf(pct, sizeof pct, "%d%%", (int)(p * 100.0f));
        const float gap = pct[0] ? b.label_fs * 0.5f : 0.0f;
        const float lw = text_width(font, b.label_fs, tx.label), pw = pct[0] ? text_width(font, b.label_fs, pct) : 0.0f;
        const float x0 = cx - (lw + gap + pw) / 2;
        text(dl, font, b.label_fs, ImVec2(x0, ly), ivory(la), la, tx.label);
        if (pct[0])
            text(dl, font, b.label_fs, ImVec2(x0 + lw + gap, ly), accent(la), la, pct);
    }

    dl->AddRectFilled(ImVec2(b.p0.x - 1, b.p0.y - 1), ImVec2(b.p1.x + 1, b.p1.y + 1), shade(a * 0.4f), r + 1);
    dl->AddRectFilled(b.p0, b.p1, ivory(a * 0.13f), r);
    if (determinate)
    {
        if (p > 0.0f)
        {
            const float fw = std::max(h, w * p);
            dl->AddRectFilled(b.p0, ImVec2(b.p0.x + fw, b.p1.y), accent(a), r);
            if (fw > h * 1.5f)
                dl->AddRectFilled(ImVec2(b.p0.x + r, b.p0.y + h * 0.2f), ImVec2(b.p0.x + fw - r, b.p0.y + h * 0.42f),
                                  rgba(255, 255, 255, a * 0.25f), h * 0.11f);
        }
    }
    else
    {
        const float seg = w * 0.22f;
        const float x = b.p0.x - seg + (w + seg) * smoothstep(frac((float)t * 0.55f));
        const float l = std::max(x, b.p0.x), rr = std::min(x + seg, b.p1.x);
        if (rr - l > 1.0f)
            dl->AddRectFilled(ImVec2(l, b.p0.y), ImVec2(rr, b.p1.y), accent(a), r);
    }

    char below[256] = {};
    if (tx.detail && tx.extra)
        snprintf(below, sizeof below, "%s   \xC2\xB7   %s", tx.detail, tx.extra);
    else if (tx.detail || tx.extra)
        snprintf(below, sizeof below, "%s", tx.detail ? tx.detail : tx.extra);
    if (below[0])
        text_center(dl, font, b.small_fs, cx, b.p1.y + b.small_fs * 0.75f, ivory(a * 0.86f), a * 0.86f, below);
}

}
