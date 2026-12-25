#include "input/actions.h"
#include "pad_plan.h"
#include "pane_edits.h"
#include "play.h"
#include "play_guest.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace glyphs { int device(); }
using namespace guest;

namespace {
constexpr uint32_t kTurn = 0x30, kSize = 0x3C;
constexpr float kTopLine = -200, kFrontLine = -14, kJoint = 5;
constexpr float kHighest = 112, kLowest = -128;

struct Point { float x, y; };

struct Node {
    uint32_t pane, parent;
    std::string name;
    int depth;
};

class Pictured {
public:
    Pictured(uint32_t layout, uint32_t root, uint32_t picture, bool tips) : layout(layout), root(root), picture_(picture), tips_(tips) {
        const uint32_t top = rd32(picture + kPaneParent);
        collect(top, 0, 0);
    }

    void show(int device, const int (&faces)[4]) {
        const float boxes = tips_ || device < 0 ? 0 : box_heights();
        if (device != device_ || boxes != boxes_ || !std::equal(faces, faces + 4, faces_)) {
            edits_.undo();
            device_ = device, boxes_ = boxes;
            std::copy(faces, faces + 4, faces_);
            if (tips_) arrange_tip();
            else if (device >= 0) arrange_page();
        }
        edits_.hold();
    }

    bool still_there() const { return pane_is(root, "RootPane") && pane_is(picture_, tips_ ? "P_DrcImage_00" : "P_GamePadIllust_00"); }
    void forget() { edits_.forget(); }

    uint32_t layout, root;

private:
    struct Run { uint32_t pane; Point from, to; };
    struct Joint { uint32_t pane; Point at; float half; bool fork, circle; };
    struct Callout {
        int key;
        uint32_t box;
        Point box_at, fork;
        float half_height;
        bool right;
        uint32_t fork_pane, start;
        bool ring;
        std::vector<uint32_t> runs, corners;
        uint32_t above = 0, below = 0;
        float y = 0;
        bool hemmed = false;
    };

    void collect(uint32_t pane, uint32_t parent, int depth) {
        nodes_.push_back({pane, parent, (const char*)g_mem + pane + kPaneName, depth});
        if (depth > 14) return;
        int left = 200;
        for (uint32_t c = rd32(pane + kPaneChildren); is_heap(c) && c != pane + kPaneChildren && left--; c = rd32(c)) collect(c, pane, depth + 1);
    }

    uint32_t find(std::string_view name) const {
        const auto it = std::find_if(nodes_.begin(), nodes_.end(), [&](const Node& n) { return n.name == name; });
        return it == nodes_.end() ? 0 : it->pane;
    }

    float box_heights() const {
        float sum = 0;
        for (const Node& n : nodes_)
            if (n.name.starts_with("W_Base")) sum = sum * 1.01f + rdf32(n.pane + kSize + 4);
        return sum;
    }

    void place(uint32_t pane, Point p) { edits_.set(pane, kPaneMove, p.x), edits_.set(pane, kPaneMove + 4, p.y); }
    void size(uint32_t pane, float w, float h) { edits_.set(pane, kSize, w), edits_.set(pane, kSize + 4, h); }
    void scale(uint32_t pane, float s) { edits_.set(pane, kPaneScale, s), edits_.set(pane, kPaneScale + 4, s); }

    struct Frame { Point move; float sx, sy; };
    Frame frame_of(uint32_t pane) const {
        Frame f{{0, 0}, 1, 1};
        for (uint32_t p = rd32(pane + kPaneParent); is_heap(p) && p != nodes_.front().pane; p = rd32(p + kPaneParent)) {
            const float sx = rdf32(p + kPaneScale), sy = rdf32(p + kPaneScale + 4);
            f.move = {rdf32(p + kPaneMove) + f.move.x * sx, rdf32(p + kPaneMove + 4) + f.move.y * sy};
            f.sx *= sx, f.sy *= sy;
        }
        return f;
    }
    Point on_page(uint32_t pane) const {
        const Frame f = frame_of(pane);
        return {f.move.x + rdf32(pane + kPaneMove) * f.sx, f.move.y + rdf32(pane + kPaneMove + 4) * f.sy};
    }
    void place_on_page(uint32_t pane, Point p) {
        const Frame f = frame_of(pane);
        place(pane, {(p.x - f.move.x) / f.sx, (p.y - f.move.y) / f.sy});
    }

    void arrange_tip();
    void arrange_page();
    std::vector<Callout> callouts(uint32_t page) const;
    void stack(std::vector<Callout*>& column, const pads::Plan& plan);
    void connect(Callout& c, std::vector<Callout*>& column, const pads::Plan& plan);
    void run(uint32_t pane, Point from, Point to);
    void bend(uint32_t pane, Point at, bool up, bool right);

    std::vector<Node> nodes_;
    PaneEdits edits_;
    uint32_t picture_;
    bool tips_;
    float boxes_ = 0;
    int device_ = -2, faces_[4] = {0, 1, 2, 3};
};
std::vector<Pictured> g_pictured;
std::unordered_map<uint32_t, uint64_t> g_seen;

struct TipPart { const char* name; int key; float x, y, reach; };
constexpr float kPadStick = 16.8f, kPadButton = 8.4f, kPadCross = 12.4f;
constexpr TipPart kTipParts[] = {
    {"N_ZL_", pads::LeftTrigger, 0, 0, 0}, {"N_ZR_", pads::RightTrigger, 0, 0, 0}, {"N_L_", pads::LeftBumper, 0, 0, 0}, {"N_R_", pads::RightBumper, 0, 0, 0},
    {"N_A_", pads::East, 0, 0, kPadButton}, {"N_B_", pads::South, 0, 0, kPadButton}, {"N_X_", pads::North, 0, 0, kPadButton}, {"N_Y_", pads::West, 0, 0, kPadButton},
    {"N_Plus_", pads::Plus, 0, 0, kPadButton}, {"N_Minus_", pads::Minus, 0, 0, kPadButton},
    {"N_Lstick_", pads::LeftStick, 0.2f, 9.4f, kPadStick}, {"N_Rstick_", pads::RightStick, -0.2f, 9.2f, kPadStick},
    {"N_Juji_", -1, 18, -40.7f, kPadCross}, {"N_Joge_", -1, 18, -40.7f, kPadCross}, {"N_Sayu_", -1, 18, -40.7f, kPadCross},
    {"N_Ue_", -1, 18, -40.7f, kPadCross}, {"N_Sita_", -1, 18, -40.7f, kPadCross}, {"N_Left_", -1, 18, -40.7f, kPadCross}, {"N_Right_", -1, 18, -40.7f, kPadCross},
};

const pads::View& view_for(const pads::Plan& plan, int key) {
    switch (key) {
    case pads::LeftTrigger: case pads::LeftBumper: return plan.view[0];
    case pads::RightTrigger: case pads::RightBumper: return plan.view[1];
    case pads::East: case pads::South: case pads::North: case pads::West: case pads::RightStick: return plan.view[2];
    case pads::Plus: case pads::Minus: return plan.view[4];
    default: return plan.view[3];
    }
}

void Pictured::arrange_tip() {
    const auto part_of = [](const Node& n) {
        const auto it = std::find_if(std::begin(kTipParts), std::end(kTipParts), [&](const TipPart& t) { return n.name.starts_with(t.name); });
        return it == std::end(kTipParts) ? nullptr : it;
    };
    if (device_ < 0) {
        Point home[4]{};
        std::vector<std::pair<int, uint32_t>> buttons;
        for (const Node& n : nodes_)
            for (const Node& owner : nodes_)
                if (const TipPart* t; owner.pane == n.parent && (t = part_of(owner)) && t->key >= pads::East && t->key <= pads::West) {
                    const int which = int(t - part_of({0, 0, "N_A_", 0}));
                    home[which] = {rdf32(n.pane + kPaneMove), rdf32(n.pane + kPaneMove + 4)};
                    buttons.emplace_back(which, n.pane);
                }
        for (const auto& [which, pane] : buttons)
            if (faces_[which] != which) place(pane, home[faces_[which]]);
        return;
    }
    const pads::Plan& plan = pads::kPlans[device_];
    for (const Node& n : nodes_) {
        const auto owner = std::find_if(nodes_.begin(), nodes_.end(), [&](const Node& o) { return o.pane == n.parent; });
        const TipPart* t = owner == nodes_.end() ? nullptr : part_of(*owner);
        if (!t) continue;
        int key = t->key;
        if (key >= pads::East && key <= pads::West) key = pads::East + faces_[key - pads::East];
        const pads::Spot spot = key < 0 ? plan.cross : plan.at(key);
        const pads::View& view = view_for(plan, key);
        const float zoom = rdf32(find("P_DrcImage_00") + kSize) / view.side;
        const Point centre = {(spot.x - view.x) * zoom, (spot.y - view.y) * zoom};
        const float their_scale = rdf32(n.pane + kPaneScale), w = rdf32(n.pane + kSize);
        if (!t->reach) {
            place(n.pane, centre);
            if (n.name.starts_with("P_Color")) {
                scale(n.pane, spot.half_w * 2.2f * zoom / w);
                continue;
            }
            const bool top = key >= pads::LeftTrigger;
            const float out = top ? 0 : std::copysign(spot.half_w * 0.3f, spot.x), wide = top ? 2 : 1.4f;
            place(n.pane, {centre.x + out * zoom, centre.y + (top ? spot.half_h * 0.3f : 0) * zoom});
            size(n.pane, std::copysign(spot.half_w * wide * zoom / their_scale, w), (spot.half_h * 2 + 2) * zoom / their_scale);
            continue;
        }
        const float grow = spot.half_w * zoom / t->reach, wide = key >= pads::Plus ? std::max(grow, 0.45f) : grow;
        const Point from = {rdf32(n.pane + kPaneMove), rdf32(n.pane + kPaneMove + 4)};
        const bool lone = t->reach == kPadButton;
        place(n.pane, lone ? centre : Point{centre.x + (from.x - t->x) * grow, centre.y + (from.y - t->y) * grow});
        scale(n.pane, their_scale * wide);
    }
}

int nearest_key(Point p) {
    struct Home { int key; Point at; };
    constexpr Home homes[] = {{pads::LeftStick, {-136, 33}}, {pads::RightStick, {136, 33}}, {-1, {-122, -5}}, {pads::East, {123, -5}}, {pads::Plus, {109, -47}},
                              {pads::LeftTrigger, {-138, -177}}, {pads::RightTrigger, {138, -177}}, {pads::LeftBumper, {-141, -195}}, {pads::RightBumper, {141, -195}}};
    return std::min_element(std::begin(homes), std::end(homes), [&](const Home& a, const Home& b) {
        return std::hypot(a.at.x - p.x, a.at.y - p.y) < std::hypot(b.at.x - p.x, b.at.y - p.y);
    })->key;
}

bool touching(Point a, Point b, float reach) { return std::fabs(std::hypot(a.x - b.x, a.y - b.y) - reach) < 1.5f; }

std::vector<Pictured::Callout> Pictured::callouts(uint32_t page) const {
    std::vector<Run> runs;
    std::vector<Joint> joints;
    std::vector<uint32_t> boxes;
    const auto start = std::find_if(nodes_.begin(), nodes_.end(), [&](const Node& n) { return n.pane == page; });
    for (auto n = start + 1; n < nodes_.end() && n->depth > start->depth; ++n) {
        const Point at = on_page(n->pane);
        const float w = rdf32(n->pane + kSize), turn = rdf32(n->pane + kTurn) * 3.14159265f / 180, sx = frame_of(n->pane).sx;
        if (n->name.starts_with("W_Base")) boxes.push_back(n->pane);
        else if (n->name.starts_with("Nt_")) joints.push_back({n->pane, at, w / 2, false, true});
        else if (!n->name.starts_with("P_Line")) continue;
        else if (std::fabs(w - 10) < 0.01f) joints.push_back({n->pane, at, kJoint, std::fabs(std::fabs(turn) - 3.14159265f) < 0.01f, false});
        else runs.push_back({n->pane, at, {at.x - std::cos(turn) * w * sx, at.y - std::sin(turn) * w}});
    }
    std::vector<Callout> found;
    std::vector<uint32_t> used;
    const auto free = [&](uint32_t pane) { return std::find(used.begin(), used.end(), pane) == used.end(); };
    for (const Joint& fork : joints) {
        if (!fork.fork) continue;
        Callout c{};
        c.fork_pane = fork.pane, c.fork = fork.at, c.right = fork.at.x > 0;
        const Joint* at = &fork;
        for (;;) {
            const auto r = std::find_if(runs.begin(), runs.end(), [&](const Run& r) {
                return touching(r.to, at->at, at->half) && free(r.pane);
            });
            if (r == runs.end()) break;
            c.runs.push_back(r->pane), used.push_back(r->pane);
            const auto next = std::find_if(joints.begin(), joints.end(), [&](const Joint& j) { return &j != at && free(j.pane) && touching(j.at, r->from, j.half); });
            if (next == joints.end()) break;
            at = &*next;
            c.corners.push_back(at->pane), used.push_back(at->pane);
        }
        for (const Run& r : runs)
            if (free(r.pane) && std::fabs(r.from.x - fork.at.x) < 1.5f && std::fabs(std::fabs(r.from.y - fork.at.y) - kJoint) < 1.5f) (r.from.y > fork.at.y ? c.above : c.below) = r.pane;
        if (c.corners.empty() || !c.above || !c.below) continue;
        used.push_back(c.above), used.push_back(c.below);
        c.start = c.corners.back(), c.ring = at->circle, c.corners.pop_back();
        c.key = nearest_key(at->at);
        float best = 1e9f;
        for (const uint32_t box : boxes) {
            const Point b = on_page(box);
            if ((b.x > 0) == c.right && std::fabs(b.y - c.fork.y) < best) best = std::fabs(b.y - c.fork.y), c.box = box, c.box_at = b;
        }
        if (!c.box) continue;
        c.half_height = rdf32(c.box + kSize + 4) / 2;
        c.y = c.box_at.y;
        found.push_back(std::move(c));
    }
    return found;
}

constexpr float kDiamond = 0.72f, kPillWide = 0.25f, kPillLong = 0.56f;

bool menu_pair(const pads::Plan& plan) { return plan.plus.x < 35; }
pads::Spot spot_of(const pads::Plan& plan, int key) {
    pads::Spot s = key < 0 ? plan.cross : key == pads::East ? plan.faces : plan.at(key);
    if (key == pads::Plus && menu_pair(plan)) s.x = 0;
    s.y += key >= pads::LeftBumper ? kTopLine : kFrontLine;
    return s;
}
float ring_of(const pads::Plan& plan, int key) {
    const pads::Spot s = spot_of(plan, key);
    return key < 0 ? s.half_w * 2.2f : key == pads::East ? (s.half_w + plan.face_radius) * 1.2f : s.half_h + 3;
}
float rise_of(const pads::Plan& plan, int key) {
    if (key != pads::Plus) return 0;
    return (menu_pair(plan) ? ring_of(plan, key) / kPillWide : plan.plus.half_h + 6) + kJoint;
}

void Pictured::stack(std::vector<Callout*>& column, const pads::Plan& plan) {
    const auto rank = [&](const Callout* c) {
        const pads::Spot s = spot_of(plan, c->key);
        return s.y - std::fabs(s.x) * 0.05f;
    };
    std::sort(column.begin(), column.end(), [&](const Callout* a, const Callout* b) { return rank(a) > rank(b); });
    bool loose = false;
    for (Callout* c : column) {
        const pads::Spot s = spot_of(plan, c->key);
        c->hemmed = std::any_of(column.begin(), column.end(), [&](const Callout* o) {
            const pads::Spot other = spot_of(plan, o->key);
            return o != c && std::fabs(other.x) > std::fabs(s.x) && std::fabs(other.y - s.y) < ring_of(plan, o->key);
        });
        loose |= c->hemmed && c->corners.empty();
    }
    struct Block { float sum, weight; size_t count; };
    std::vector<Block> blocks;
    std::vector<float> offset(column.size());
    for (size_t i = 0; i < column.size(); i++) {
        if (i) offset[i] = offset[i - 1] + column[i - 1]->half_height + column[i]->half_height + 1;
        const float weight = column[i]->hemmed ? 0.3f : column[i]->corners.empty() || loose ? 3 : 1;
        blocks.push_back({(spot_of(plan, column[i]->key).y + rise_of(plan, column[i]->key) + offset[i]) * weight, weight, 1});
        while (blocks.size() > 1) {
            const Block last = blocks.back(), before = blocks[blocks.size() - 2];
            if (before.sum / before.weight >= last.sum / last.weight) break;
            blocks.pop_back();
            blocks.back() = {before.sum + last.sum, before.weight + last.weight, before.count + last.count};
        }
    }
    size_t i = 0;
    for (const Block& b : blocks)
        for (size_t k = 0; k < b.count; k++, i++) column[i]->y = b.sum / b.weight - offset[i];
    float limit = kHighest;
    for (Callout* c : column) c->y = std::min(c->y, limit - c->half_height), limit = c->y - c->half_height - 1;
    limit = kLowest;
    for (auto c = column.rbegin(); c != column.rend(); ++c) (*c)->y = std::max((*c)->y, limit + (*c)->half_height), limit = (*c)->y + (*c)->half_height + 1;
}

void Pictured::run(uint32_t pane, Point from, Point to) {
    const float sx = frame_of(pane).sx, dx = (to.x - from.x) * sx, dy = to.y - from.y;
    place_on_page(pane, from);
    edits_.set(pane, kTurn, std::fabs(dx) > std::fabs(dy) ? dx > 0 ? 180.0f : 0.0f : dy > 0 ? -90.0f : 90.0f);
    edits_.set(pane, kSize, std::max(std::fabs(dx), std::fabs(dy)));
}

void Pictured::bend(uint32_t pane, Point at, bool up, bool right) {
    if (frame_of(pane).sx < 0) right = !right;
    place_on_page(pane, at);
    edits_.set(pane, kTurn, up ? right ? 180.0f : -90.0f : right ? 90.0f : 0.0f);
}

void Pictured::connect(Callout& c, std::vector<Callout*>& column, const pads::Plan& plan) {
    const pads::Spot s = spot_of(plan, c.key);
    const float way = c.right ? 1.0f : -1.0f, slide = c.half_height - 6;
    const bool pill = c.ring && c.key == pads::Plus, pair = pill && menu_pair(plan);
    const float reach = !c.ring ? kJoint : pair ? ring_of(plan, c.key) / kPillWide : pill ? s.half_h + 1 : ring_of(plan, c.key) / kDiamond;
    const float level = std::clamp(s.y, c.y - slide, c.y + slide);
    const bool straight = !c.hemmed && !pill && std::fabs(level - s.y) <= 0.5f;
    const Point from{s.x, s.y};
    Point fork{c.fork.x, straight ? level : c.y};
    if (pill) fork.y = std::clamp(std::max(c.y, s.y + rise_of(plan, c.key)), c.y - slide, c.y + slide);
    if (!straight && !pill)
        for (const Callout* other : column)
            if (const pads::Spot o = spot_of(plan, other->key); other != &c && std::fabs(o.x) > std::fabs(s.x)) {
                const float room = ring_of(plan, other->key) + 4;
                if (std::fabs(fork.y - o.y) < room) fork.y = std::clamp(o.y + (c.y > s.y ? room : -room), c.y - slide, c.y + slide);
            }
    if (!straight && c.corners.empty())
        for (Callout* other : column)
            if (other != &c && !other->hemmed && other->corners.size() > 0 && other->runs.size() > 1) {
                c.corners.push_back(other->corners.back()), other->corners.pop_back();
                c.runs.push_back(other->runs.back()), other->runs.pop_back();
                break;
            }
    if (pair) size(c.start, reach * 2, (plan.plus.x + plan.plus.half_w + 4) * 2 / kPillLong);
    else if (pill) size(c.start, 0, 0);
    else if (c.ring) size(c.start, reach * 2, reach * 2);
    const float around = c.ring ? 180.0f : 0.0f;
    size_t runs = 0, corners = 0;
    if (straight || c.corners.empty()) {
        place_on_page(c.start, from);
        const bool mirrored = frame_of(c.start).sx < 0;
        edits_.set(c.start, kTurn, (c.right != mirrored ? 180.0f : 0.0f) - around);
        run(c.runs[runs++], {from.x + way * std::sqrt(std::max(0.0f, reach * reach - (fork.y - from.y) * (fork.y - from.y))), fork.y}, {fork.x - way * kJoint, fork.y});
    } else {
        const float up = fork.y > from.y ? 1.0f : -1.0f;
        place_on_page(c.start, from);
        edits_.set(c.start, kTurn, (up > 0 ? -90.0f : 90.0f) + around);
        run(c.runs[runs++], {from.x + way * kJoint, fork.y}, {fork.x - way * kJoint, fork.y});
        bend(c.corners[corners++], {from.x, fork.y}, up < 0, c.right);
        run(c.runs[runs++], {from.x, from.y + up * std::min(reach, std::max(0.0f, std::fabs(fork.y - from.y) - kJoint))}, {from.x, fork.y - up * kJoint});
    }
    for (; runs < c.runs.size(); runs++) size(c.runs[runs], 0, 0);
    for (; corners < c.corners.size(); corners++) size(c.corners[corners], 0, 0);
    place_on_page(c.fork_pane, fork);
    run(c.above, {fork.x, fork.y + kJoint}, {fork.x, c.y + c.half_height - 2.5f});
    run(c.below, {fork.x, fork.y - kJoint}, {fork.x, c.y - c.half_height + 2.5f});
}

void Pictured::arrange_page() {
    const pads::Plan& plan = pads::kPlans[device_];
    for (const char* tab : {"N_Kihon_00", "N_Uma_00", "N_Suna_00"}) {
        const uint32_t page = find(tab);
        if (!page) continue;
        std::vector<Callout> all = callouts(page);
        const auto start = std::find_if(nodes_.begin(), nodes_.end(), [&](const Node& n) { return n.pane == page; });
        for (const bool right : {false, true}) {
            std::vector<Callout*> column;
            for (Callout& c : all)
                if (c.right == right && c.key < pads::LeftBumper && std::none_of(column.begin(), column.end(), [&](const Callout* o) { return o->box == c.box; })) column.push_back(&c);
            stack(column, plan);
            for (Callout& c : all)
                for (const Callout* o : column)
                    if (o->box == c.box) c.y = o->y;
        }
        for (auto n = start + 1; n < nodes_.end() && n->depth > start->depth; ++n) {
            if (!n->name.starts_with("T_") || n->name.starts_with("T_ControlTitle")) continue;
            const Point at = on_page(n->pane);
            const Callout* owner = nullptr;
            float best = 1e9f;
            for (const Callout& c : all)
                if (const float off = std::fabs(at.y - c.box_at.y) - c.half_height; c.right == (at.x > 0) && off < best) best = off, owner = &c;
            if (owner && owner->y != owner->box_at.y) edits_.shift(n->pane, kPaneMove + 4, owner->y - owner->box_at.y);
        }
        std::vector<uint32_t> moved;
        for (const Callout& c : all)
            if (c.y != c.box_at.y && std::find(moved.begin(), moved.end(), c.box) == moved.end()) moved.push_back(c.box), edits_.shift(c.box, kPaneMove + 4, c.y - c.box_at.y);
        for (const bool right : {false, true}) {
            std::vector<Callout*> column;
            for (Callout& c : all)
                if (c.right == right) column.push_back(&c);
            for (Callout* c : column) connect(*c, column, plan);
        }
        if (play_log())
            for (const Callout& c : all) logf("play: callout %d box %.0f to %.0f, %zu runs, %zu corners", c.key, c.box_at.y, c.y, c.runs.size(), c.corners.size());
    }
    const struct { const char* name; float y, w, h; } pictures[] = {{"P_GamePadIllust_00", kFrontLine, pads::kFrontWidth, pads::kFrontHeight}, {"P_GamePadIllust_01", kTopLine, pads::kTopWidth, pads::kTopHeight}};
    for (const auto& p : pictures)
        if (const uint32_t pane = find(p.name)) {
            place(pane, {0, p.y});
            scale(pane, 1);
            size(pane, p.w, p.h);
        }
}

void find_all(uint32_t pane, const char* name, int depth, std::vector<uint32_t>& out) {
    if (pane_is(pane, name)) out.push_back(pane);
    int left = 200;
    for (uint32_t c = rd32(pane + kPaneChildren); depth > 0 && is_heap(c) && c != pane + kPaneChildren && left--; c = rd32(c)) find_all(c, name, depth - 1, out);
}
}

static uint64_t marks_of(uint32_t root) {
    uint64_t marks = root;
    for (const uint32_t link : {kPaneChildren, kPaneChildren + 4})
        for (uint32_t above = root, pane = rd32(root + link), deep = 0; is_heap(pane) && pane != above + kPaneChildren && deep < 6; above = pane, pane = rd32(pane + link), deep++) {
            marks = (marks ^ pane) * 0x9E3779B97F4A7C15ull;
            for (int i = 0; i < 24; i += 4) marks = (marks ^ rd32(pane + kPaneName + i)) * 0x9E3779B97F4A7C15ull;
        }
    return marks;
}

void device_layout(uint32_t layout) {
    const uint32_t root = is_heap(layout) ? rd32(layout + 0xC) : 0;
    if (!pane_is(root, "RootPane")) return;
    int faces[4];
    hud_positions(faces);
    const int device = glyphs::device();
    bool known = false;
    std::erase_if(g_pictured, [&](Pictured& p) {
        const bool gone = p.layout == layout && (p.root != root || !p.still_there());
        if (gone) p.forget();
        return gone;
    });
    for (Pictured& p : g_pictured)
        if (p.layout == layout) p.show(device, faces), known = true;
    const uint64_t marks = marks_of(root);
    if (known || std::exchange(g_seen[layout], marks) == marks) return;
    std::vector<uint32_t> pictures;
    find_all(root, "P_GamePadIllust_00", 12, pictures);
    const bool tips = pictures.empty();
    if (tips) find_all(root, "P_DrcImage_00", 12, pictures);
    if (pictures.empty()) return;
    if (!tips) pictures.resize(1);
    for (const uint32_t picture : pictures) g_pictured.emplace_back(layout, root, picture, tips).show(device, faces);
    logf("play: controller %s found in layout %08X (%zu pictures)", tips ? "tips" : "page", layout, pictures.size());
}
