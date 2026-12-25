#include "ukmm_records.h"
#include "format_tools.h"
#include "core/json.h"
#include "mod_notes.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <map>
#include <set>

using namespace formats;

Bytes raw_bytes(const Cbor& v) {
    if (v.kind == Cbor::Raw || v.kind == Cbor::Text) return Bytes(v.text.begin(), v.text.end());
    Bytes d;
    d.reserve(v.list.size());
    for (const Cbor& b : v.list) d.push_back((uint8_t)b.whole);
    return d;
}

namespace {
using Object = Params::Object;
using Group = Params::Group;
using Value = Params::Value;
enum : uint8_t { kBool = 0, kText32 = 7, kText64 = 8, kText256 = 15, kUint = 17, kText = 20 };

template <class F>
void each(const Cbor& map, F f) {
    for (size_t i = 0; i < map.keys.size(); i++) f(map.keys[i], map.list[i]);
}
template <class F>
void each_kept(const Cbor& map, F f) {
    each(map, [&](const Cbor& k, const Cbor& v) { f(k, v[0], v[1].yes()); });
}

Value make(uint8_t type, uint32_t v) {
    Value p = param_int(v);
    p.type = type;
    return p;
}

void flat(Bytes& d, const Cbor& v) {
    const auto put = [&](uint32_t n) { for (int i = 0; i < 4; i++) d.push_back((uint8_t)(n >> 8 * i)); };
    if (v.kind == Cbor::Whole || v.kind == Cbor::Bool) put((uint32_t)v.whole);
    else if (v.kind == Cbor::Real) put(int_of(&static_cast<const Value&>(param_float((float)v.real))));
    else if (v.kind == Cbor::Raw) for (const char c : v.text) put((uint8_t)c);
    else for (const Cbor& e : v.list) flat(d, e);
}

Value value_of(const Cbor& v) {
    static const std::map<std::string, uint8_t> types = {{"Bool", 0}, {"F32", 1}, {"I32", 2}, {"Vec2", 3}, {"Vec3", 4}, {"Vec4", 5}, {"Color", 6}, {"String32", 7},
        {"String64", 8}, {"Curve1", 9}, {"Curve2", 10}, {"Curve3", 11}, {"Curve4", 12}, {"BufferInt", 13}, {"BufferF32", 14}, {"String256", 15}, {"Quat", 16},
        {"U32", 17}, {"BufferU32", 18}, {"BufferBinary", 19}, {"StringRef", 20}};
    const auto type = v.keys.size() == 1 ? types.find(v.keys[0].text) : types.end();
    if (type == types.end()) throw Unreadable{"it holds a kind of value that is not known"};
    const Cbor& in = v.list[0];
    if (in.kind == Cbor::Text) return param_text(in.text, type->second);
    Value p{type->second, {}};
    if (type->second == 19) p.data = raw_bytes(in);
    else flat(p.data, in);
    return p;
}

uint32_t key_of(const Cbor& k) { return k.kind == Cbor::Text ? name_hash(k.text) : (uint32_t)k.whole; }

void mix(Object& now, const Cbor& more) {
    each(more, [&](const Cbor& k, const Cbor& v) { set_value(now, key_of(k), value_of(v)); });
}

void mix(Group& now, const Cbor& more) {
    each(more["objects"], [&](const Cbor& k, const Cbor& v) { mix(made_in(now.objects, key_of(k)), v); });
    each(more["lists"], [&](const Cbor& k, const Cbor& v) { mix(made_in(now.groups, key_of(k)), v); });
}

Group group_of(const Cbor& v) {
    Group g;
    mix(g, v);
    return g;
}

template <class T>
void sort_keys(std::vector<Keyed<T>>& all) { std::sort(all.begin(), all.end(), [](auto& a, auto& b) { return a.first < b.first; }); }

Object ordered(Object o) {
    sort_keys(o);
    return o;
}

Group ordered(Group g) {
    for (auto& [k, o] : g.objects) sort_keys(o);
    for (auto& [k, c] : g.groups) c = ordered(std::move(c));
    sort_keys(g.objects);
    sort_keys(g.groups);
    return g;
}

template <class T>
void renumber(std::vector<Keyed<T>>& all, const char* name, int from = 0, int digits = 1) {
    for (size_t i = 0; i < all.size(); i++) all[i].first = row_key(name, (int)i + from, digits);
}

std::string field(const Object& o, const char* name) { return text_of(find_in(o, name_hash(name))); }
Object& object(Group& g, const char* name) { return made_in(g.objects, name_hash(name)); }
Group& group(Group& g, const char* name) { return made_in(g.groups, name_hash(name)); }

Object* named(std::vector<Keyed<Object>>& all, const char* key, const std::string& name) {
    for (auto& [k, o] : all)
        if (field(o, key) == name) return &o;
    return nullptr;
}

void change_pairs(std::vector<Keyed<Object>>& all, const Cbor& more, const char* key, const char* value, const char* entry, bool sorted) {
    each_kept(more, [&](const Cbor& k, const Cbor& v, bool gone) {
        Object* here = named(all, key, k.text);
        if (gone) {
            if (here) std::erase_if(all, [&](auto& p) { return &p.second == here; });
            return;
        }
        if (!here) here = &all.emplace_back(0, Object{}).second;
        set_value(*here, name_hash(key), param_text(k.text, kText64));
        set_value(*here, name_hash(value), param_text(v.text, kText64));
    });
    if (sorted) std::stable_sort(all.begin(), all.end(), [&](auto& a, auto& b) { return field(a.second, key) < field(b.second, key); });
    renumber(all, entry);
}

void change_texts(Object& o, const Cbor& more, const char* entry, int from, int digits, uint8_t type) {
    each(more, [&](const Cbor& k, const Cbor& gone) {
        const auto here = std::find_if(o.begin(), o.end(), [&](auto& p) { return text_of(&p.second) == k.text; });
        if (gone.yes()) {
            if (here != o.end()) o.erase(here);
        } else if (here == o.end()) o.emplace_back(0, param_text(k.text, type));
    });
    renumber(o, entry, from, digits);
}

void whole_params(Params& p, const Cbor& r) {
    if (p.kind.empty()) p.kind = r["data_type"].text, p.version = (uint32_t)r["version"].whole;
    mix(p.root, r["param_root"]);
}

void actor_link(Params& p, const Cbor& r) {
    mix(object(p.root, "LinkTarget"), r["targets"]);
    if (r["tags"]) change_texts(object(p.root, "Tags"), r["tags"], "Tag", 0, 1, kText);
    if (r["fit_tags"]) change_texts(made_in(p.root.objects, 1115720914), r["fit_tags"], "Tag", 0, 1, kText);
}

struct Program {
    static constexpr const char* kKinds[] = {"AI", "Action", "Behavior", "Query"};
    struct Ref { int kind = -1, at = -1; bool operator==(const Ref&) const = default; };
    struct Node {
        Group parts;
        std::vector<Keyed<Ref>> children;
    };
    std::vector<Node> nodes[4];
    std::vector<Keyed<Ref>> demos;
    std::vector<std::pair<const Cbor*, Ref>> fresh;

    Ref ref_of(int v) const {
        const int whole = v;
        for (int k = 0; k < 4 && v >= 0; k++) {
            if (v < (int)nodes[k].size()) return {k, v};
            v -= (int)nodes[k].size();
        }
        return {-1, whole};
    }

    int number_of(Ref r) const {
        for (int k = 0; k < r.kind; k++) r.at += (int)nodes[k].size();
        return r.at;
    }

    explicit Program(const Group& root) {
        for (int k = 0; k < 4; k++)
            if (const Group* g = find_in(root.groups, name_hash(kKinds[k])))
                for (auto& [name, n] : g->groups) nodes[k].push_back({n, {}});
        const uint32_t child = name_hash("ChildIdx");
        for (auto& list : nodes)
            for (Node& n : list) {
                if (const Object* o = find_in(n.parts.objects, child))
                    for (auto& [key, v] : *o) n.children.emplace_back(key, ref_of((int)int_of(&v)));
                std::erase_if(n.parts.objects, [&](auto& p) { return p.first == child; });
            }
        if (const Object* o = find_in(root.objects, name_hash("DemoAIActionIdx")))
            for (auto& [key, v] : *o) demos.emplace_back(key, ref_of((int)int_of(&v)));
    }

    void write(Group& root) const {
        Object& all = object(root, "DemoAIActionIdx");
        all.clear();
        for (auto& [key, r] : demos) all.emplace_back(key, param_int((uint32_t)number_of(r)));
        for (int k = 0; k < 4; k++) {
            Group& g = group(root, kKinds[k]);
            g.groups.clear();
            for (const Node& n : nodes[k]) {
                Group& made = g.groups.emplace_back(0, n.parts).second;
                if (n.children.empty()) continue;
                Object& o = object(made, "ChildIdx");
                for (auto& [key, r] : n.children) o.emplace_back(key, param_int((uint32_t)number_of(r)));
            }
            renumber(g.groups, (std::string(kKinds[k]) + "_").c_str());
        }
    }

    Node& at(Ref r) { return nodes[r.kind][r.at]; }
    static bool same(const Cbor& a, const Cbor& b) {
        return a.kind == b.kind && a.whole == b.whole && a.real == b.real && a.text == b.text && a.list.size() == b.list.size() && a.keys.size() == b.keys.size() &&
            std::equal(a.keys.begin(), a.keys.end(), b.keys.begin(), same) && std::equal(a.list.begin(), a.list.end(), b.list.begin(), same);
    }
    static int kind_of(const Cbor& entry) {
        for (int k = 0; k < 4; k++)
            if (entry["category"].text == kKinds[k]) return k;
        throw Unreadable{"it holds a kind of behaviour that is not known"};
    }
    bool same_def(Ref r, const Cbor& entry) {
        const Object* def = find_in(at(r).parts.objects, name_hash("Def"));
        const Cbor& d = entry["def"];
        return def && field(*def, "Name") == d["name"].text && field(*def, "ClassName") == d["class_name"].text && field(*def, "GroupName") == d["group_name"].text;
    }
    int uses(Ref r) const {
        int n = (int)std::count_if(demos.begin(), demos.end(), [&](auto& p) { return p.second == r; });
        for (auto& list : nodes)
            for (const Node& node : list) n += (int)std::count_if(node.children.begin(), node.children.end(), [&](auto& p) { return p.second == r; });
        return n;
    }

    void put(Ref r, const Cbor& entry) {
        const Cbor& d = entry["def"];
        Object& def = object(at(r).parts, "Def");
        set_value(def, name_hash("Name"), param_text(d["name"].text, kText));
        set_value(def, name_hash("ClassName"), param_text(d["class_name"].text, kText32));
        set_value(def, name_hash("GroupName"), param_text(d["group_name"].text, kText));
        if (!entry["params"].list.empty()) mix(object(at(r).parts, "SInst"), entry["params"]);
        each(entry["behaviors"], [&](const Cbor& k, const Cbor& v) { set_value(object(at(r).parts, "BehaviorIdx"), key_of(k), param_int((uint32_t)v.whole)); });
        each(entry["children"], [&](const Cbor& k, const Cbor& v) {
            const Ref* here = find_in(at(r).children, key_of(k));
            const Ref now = here ? change(*here, v) : add(v);
            made_in(at(r).children, key_of(k)) = now;
        });
    }

    Ref add(const Cbor& entry) {
        for (auto& [had, r] : fresh)
            if (same(*had, entry)) return r;
        const int kind = kind_of(entry);
        const Ref r{kind, (int)nodes[kind].size()};
        nodes[kind].emplace_back();
        fresh.emplace_back(&entry, r);
        put(r, entry);
        return r;
    }

    Ref change(Ref r, const Cbor& entry) {
        if (r.kind < 0 || r.at >= (int)nodes[r.kind].size()) return add(entry);
        const int kind = kind_of(entry);
        if (kind != r.kind || (!same_def(r, entry) && uses(r) > 1)) {
            for (auto& [had, made] : fresh)
                if (same(*had, entry)) return made;
            const Ref made{kind, (int)nodes[kind].size()};
            const Node copy = at(r);
            nodes[kind].push_back(copy);
            fresh.emplace_back(&entry, made);
            r = made;
        }
        put(r, entry);
        return r;
    }
};

void ai_program(Params& p, const Cbor& r) {
    Program all(p.root);
    each(r["demos"], [&](const Cbor& k, const Cbor& v) {
        const Program::Ref* here = find_in(all.demos, key_of(k));
        const Program::Ref now = here ? all.change(*here, v) : all.add(v);
        made_in(all.demos, key_of(k)) = now;
    });
    for (const auto& [name, kind] : {std::pair{"behaviors", 2}, {"queries", 3}})
        each(r[name], [&](const Cbor& k, const Cbor& v) {
            while ((int64_t)all.nodes[kind].size() <= k.whole) all.nodes[kind].emplace_back();
            all.put({kind, (int)k.whole}, v);
        });
    each(r["roots"], [&](const Cbor& k, const Cbor& v) {
        for (int kind : {0, 1})
            for (int i = 0; i < (int)all.nodes[kind].size(); i++) {
                const Object* def = find_in(all.nodes[kind][i].parts.objects, name_hash("Def"));
                if (!def || field(*def, "Name") != k.text || (all.uses({kind, i}) && !find_in(all.demos, name_hash(k.text)))) continue;
                if (kind == Program::kind_of(v)) { all.put({kind, i}, v); return; }
                all.nodes[kind][i].parts.objects.clear();
                std::erase_if(all.nodes[kind][i].children, [](auto&) { return true; });
            }
        all.add(v);
    });
    all.write(p.root);
}

int anim_type(const std::string& name) {
    static const char* const names[] = {"AbsTemperatureBlender", "AbsTemperatureSelector", "ArmorSelector", "ArrowSelector", "AttentionSelector", "BoneBlender",
        "BoneVisibilityAsset", "BoolSelector", "ButtonSelector", "ChargeSelector", "ClearMatAnmAsset", "ComboSelector", "DiffAngleYBlender", "DiffAngleYSelector",
        "DirectionAngleBlender", "DirectionAngleSelector", "DistanceBlender", "DistanceSelector", "DungeonClearSelector", "DungeonNumberSelector", "EmotionSelector",
        "EventFlagSelector", "EyeSelector", "EyebrowSelector", "FaceEmotionSelector", "FootBLLifeSelector", "FootBRLifeSelector", "FootFLLifeSelector",
        "FootFRLifeSelector", "ForwardBentBlender", "ForwardBentSelector", "GearSelector", "GenerationSelector", "GrabTypeSelector", "GroundNormalBlender",
        "GroundNormalSelector", "GroundNormalSideBlender", "GroundNormalSideSelector", "MaskSelector", "MatVisibilityAsset", "MouthSelector", "NoAnmAsset",
        "NoLoopStickAngleBlender", "NoLoopStickAngleSelector", "NodePosSelector", "PersonalitySelector", "PostureSelector", "PreASSelector",
        "PreExclusionRandomSelector", "RandomSelector", "RideSelector", "RightStickAngleBlender", "RightStickAngleSelector", "RightStickValueBlender",
        "RightStickValueSelector", "RightStickXBlender", "RightStickXSelector", "RightStickYBlender", "RightStickYSelector", "SelfHeightSelector",
        "SelfWeightSelector", "SequencePlayContainer", "ShaderParamAsset", "ShaderParamColorAsset", "ShaderParamTexSRTAsset", "SizeBlender", "SizeSelector",
        "SkeletalAsset", "SpeedBlender", "SpeedSelector", "StickAngleBlender", "StickAngleSelector", "StickValueBlender", "StickValueSelector", "StickXBlender",
        "StickXSelector", "StickYBlender", "StickYSelector", "StressBlender", "StressSelector", "SyncPlayContainer", "TemperatureBlender", "TemperatureSelector",
        "TexturePatternAsset", "TimeSelector", "TiredBlender", "TiredSelector", "UseItemSelector", "UserAngle2Blender", "UserAngle2Selector", "UserAngleBlender",
        "UserAngleSelector", "UserSpeedBlender", "UserSpeedSelector", "VariationSelector", "WallAngleBlender", "WallAngleSelector", "WeaponDetailSelector",
        "WeaponSelector", "WeatherSelector", "WeightBlender", "WeightSelector", "WindVelocityBlender", "YSpeedBlender", "YSpeedSelector", "ZEx00ExposureBlender",
        "ZEx00ExposureSelector"};
    const auto it = std::find(std::begin(names), std::end(names), name);
    if (it == std::end(names)) throw Unreadable{"it holds a kind of animation that is not known"};
    return (int)(it - std::begin(names));
}

void put_known(Object& o, const Cbor& from, std::initializer_list<std::pair<const char*, const char*>> fields, uint8_t text) {
    for (auto& [snake, name] : fields) {
        const Cbor& v = from[snake];
        if (v.kind == Cbor::Text) o.emplace_back(name_hash(name), param_text(v.text, text));
        else if (v.kind == Cbor::Real) o.emplace_back(name_hash(name), param_float((float)v.real));
        else if (v.kind == Cbor::Whole) o.emplace_back(name_hash(name), param_int((uint32_t)v.whole));
        else if (v.kind == Cbor::Bool) o.emplace_back(name_hash(name), make(kBool, (uint32_t)v.whole));
    }
}

void anim_extension(Group& all, const std::string& kind, const Cbor& body) {
    Group& g = group(all, kind.c_str());
    const auto numbered = [&](const Cbor& map, const char* name, auto fill) {
        int i = 0;
        each_kept(map, [&](const Cbor&, const Cbor& v, bool gone) { if (!gone) fill(object(g, (name + std::to_string(i++)).c_str()), v); });
    };
    if (kind == "FrameCtrl")
        put_known(object(g, "FrameCtrl0"), body, {{"rate", "Rate"}, {"start_frame", "StartFrame"}, {"end_frame", "EndFrame"}, {"loop_stop_count", "LoopStopCount"},
            {"loop_stop_count_random", "LoopStopCountRandom"}, {"reverse_play", "ReversePlay"}, {"use_global_frame", "UseGlobalFrame"}, {"connect", "Connect"},
            {"foot_type", "FootType"}, {"anm_loop", "AnmLoop"}}, kText32);
    else if (kind == "TriggerEvents")
        numbered(body["events"], "Event", [](Object& o, const Cbor& v) { put_known(o, v, {{"type_index", "TypeIndex"}, {"frame", "Frame"}, {"value", "Value"}}, kText); });
    else if (kind == "HoldEvents")
        numbered(body["events"], "Event", [](Object& o, const Cbor& v) { put_known(o, v, {{"type_index", "TypeIndex"}, {"start_frame", "StartFrame"}, {"end_frame", "EndFrame"}, {"value", "Value"}}, kText32); });
    else if (kind == "Ranges")
        numbered(body["ranges"], "Range", [](Object& o, const Cbor& v) { put_known(o, v, {{"start", "Start"}, {"end", "End"}}, kText32); });
    else if (kind == "StringArray" || kind == "IntArray" || kind == "FloatArray") {
        Object& o = object(g, (kind + "0").c_str());
        int i = 0;
        each_kept(body["values"], [&](const Cbor&, const Cbor& v, bool gone) {
            if (gone) return;
            const uint32_t key = name_hash("Value" + std::to_string(i++));
            o.emplace_back(key, v.kind == Cbor::Text ? param_text(v.text, kText64) : kind == "FloatArray" ? param_float(v.number()) : param_int((uint32_t)v.whole));
        });
    } else if (kind == "BitIndex") put_known(object(g, "BitIndex0"), body, {{"type_index", "TypeIndex"}}, kText32);
    else if (kind == "BlenderBone") put_known(object(g, "BlenderBone0"), body, {{"value", "Value0"}}, kText32);
    else throw Unreadable{"it holds a kind of animation that is not known"};
}

void anim_sequence(Params& p, const Cbor& r) {
    p.root = {};
    std::map<int64_t, int> places;
    std::map<int64_t, const Cbor*> kept;
    each_kept(r["elements"], [&](const Cbor& k, const Cbor& v, bool gone) { if (!gone) kept[k.whole] = &v; });
    for (auto& [k, v] : kept) places.emplace(k, (int)places.size());
    Group& all = group(p.root, "Elements");
    for (auto& [k, v] : kept) {
        if (v->list.size() != 1) throw Unreadable{"it holds a kind of animation that is not known"};
        Group made;
        std::vector<const Cbor*> layers;
        for (const Cbor* l = &v->list[0]; *l; l = &(*l)["base"]) layers.push_back(l);
        const auto find = [&](const char* name) -> const Cbor& {
            for (const Cbor* l : layers)
                if (const Cbor& f = (*l)[name]) return f;
            return Cbor::nothing();
        };
        Object& own = object(made, "Parameters");
        const Cbor& type = find("type_index");
        own.emplace_back(name_hash("TypeIndex"), param_int(type.kind == Cbor::Whole ? (uint32_t)type.whole : (uint32_t)anim_type(type.text)));
        for (auto& [snake, name] : {std::pair{"file_name", "FileName"}, {"no_sync", "NoSync"}, {"judge_once", "JudgeOnce"}, {"input_limit", "InputLimit"}, {"sequence_loop", "SequenceLoop"},
                 {"init_anm_driven", "InitAnmDriven"}, {"morph", "Morph"}, {"reset_morph", "ResetMorph"}})
            for (const Cbor* l : layers) put_known(own, *l, {{snake, name}}, kText64);
        if (const Cbor& children = find("children"); !children.list.empty()) {
            Object& o = object(made, "Children");
            each_kept(children, [&](const Cbor&, const Cbor& at, bool gone) {
                const auto place = places.find(at.whole);
                if (gone) return;
                if (place == places.end()) throw Unreadable{"it is damaged"};
                o.emplace_back(name_hash("Child" + std::to_string(o.size())), param_int((uint32_t)place->second));
            });
        }
        if (const Cbor& more = find("extensions"); !more.list.empty())
            each_kept(more, [&](const Cbor& kind, const Cbor& body, bool gone) { if (!gone) anim_extension(group(made, "Extend"), kind.text, body[kind.text]); });
        all.groups.emplace_back(0, std::move(made));
    }
    renumber(all.groups, "Element");
    if (const Cbor& common = r["common_params"]) {
        Object& o = object(p.root, "CommonParams");
        each_kept(common, [&](const Cbor& k, const Cbor& v, bool gone) { if (!gone) o.emplace_back(key_of(k), value_of(v)); });
    }
}

std::string reaction_name(const Group& g) {
    const Object* o = find_in(g.objects, name_hash("CFPre"));
    return o ? field(*o, "Name") : "";
}

void anim_list(Params& p, const Cbor& r) {
    if (r["common"]) mix(object(p.root, "Common"), r["common"]);
    auto& reses = group(p.root, "AddReses").objects;
    each_kept(r["add_reses"], [&](const Cbor& k, const Cbor& v, bool gone) {
        Object* here = named(reses, "Anim", k.text);
        if (gone) {
            if (here) std::erase_if(reses, [&](auto& o) { return &o.second == here; });
            return;
        }
        if (!here) here = &reses.emplace_back(0, Object{}).second;
        here->clear();
        put_known(*here, v, {{"anim", "Anim"}, {"retarget_model", "RetargetModel"}, {"retarget_nocorrect", "RetargetNoCorrect"}}, kText64);
    });
    renumber(reses, "AddRes_");
    change_pairs(group(p.root, "ASDefines").objects, r["as_defines"], "Name", "Filename", "ASDefine_", true);
    if (!r["cf_defines"].list.empty()) {
        auto& all = group(p.root, "CFDefines").groups;
        each_kept(r["cf_defines"], [&](const Cbor& k, const Cbor& v, bool gone) {
            const auto here = std::find_if(all.begin(), all.end(), [&](auto& g) { return reaction_name(g.second) == k.text; });
            if (gone) {
                if (here != all.end()) all.erase(here);
            } else mix(here != all.end() ? here->second : all.emplace_back(0, Group{}).second, v);
        });
        renumber(all, "CFDefine_");
    }
}

void change_groups(std::vector<Keyed<Group>>& all, const Cbor& items, const char* entry) {
    for (const Cbor& item : items.list) {
        const Group g = ordered(group_of(item[0]));
        const auto here = std::find_if(all.begin(), all.end(), [&](auto& p) { return ordered(p.second) == g; });
        if (item[1].yes()) {
            if (here != all.end()) all.erase(here);
        } else if (here == all.end()) all.emplace_back(0, group_of(item[0]));
    }
    renumber(all, entry);
}

void att_client(Params& p, const Cbor& r) {
    mix(object(p.root, "AttClientParams"), r["client_params"]);
    change_groups(p.root.groups, r["checks"], "Check_");
}

void att_client_list(Params& p, const Cbor& r) {
    mix(object(p.root, "AttPos"), r["att_pos"]);
    change_pairs(group(p.root, "AttClients").objects, r["att_clients"], "Name", "FileName", "AttClient_", false);
}

void bone_control(Params& p, const Cbor& r) {
    each(r["objects"], [&](const Cbor& k, const Cbor& v) { mix(made_in(p.root.objects, key_of(k)), v); });
    auto& all = group(p.root, "BoneGroups").groups;
    each(r["bone_groups"], [&](const Cbor& k, const Cbor& bones) {
        const auto name = [](Group& g) { return field(object(g, "Param"), "GroupName"); };
        const auto it = std::find_if(all.begin(), all.end(), [&](auto& g) { return name(g.second) == k.text; });
        Group& g = it != all.end() ? it->second : all.emplace_back(0, Group{}).second;
        set_value(object(g, "Param"), name_hash("GroupName"), param_text(k.text, kText64));
        change_texts(object(g, "Bones"), bones, "Bone_", 0, 1, kText64);
    });
    renumber(all, "BoneGroup_");
}

void chemical(Params& p, const Cbor& r) {
    Group& root = group(p.root, "chemical_root");
    Object& head = made_in(root.objects, 0x490D1E28);
    if (r["unknown"]) set_value(head, 3635073347u, make(kUint, (uint32_t)r["unknown"].whole));
    auto& body = group(root, "chemical_body").objects;
    int count = (int)int_of(find_in(head, name_hash("res_shape_num")));
    each(r["body"], [&](const Cbor& k, const Cbor& v) {
        mix(made_in(body, row_key("rigid_c_", (int)k.whole, 2)), v["rigid_c"]);
        mix(made_in(body, row_key("shape_", (int)k.whole, 2)), v["shape"]);
        count = std::max(count, (int)k.whole + 1);
    });
    set_value(head, name_hash("res_shape_num"), make(kUint, (uint32_t)count));
}

void chemical_table(Params& p, const Cbor& r) {
    for (const char* name : {"world", "material", "element"}) {
        auto& all = group(p.root, name).objects;
        each_kept(r[name], [&](const Cbor& k, const Cbor& v, bool gone) {
            Object* here = named(all, "label", k.text);
            if (gone) {
                if (here) std::erase_if(all, [&](auto& o) { return &o.second == here; });
            } else mix(here ? *here : all.emplace_back(0, Object{}).second, v);
        });
        renumber(all, "");
    }
}

void write_header(Params& p, const std::vector<std::string>& names) {
    Object head;
    head.emplace_back(name_hash("TableNum"), param_int((uint32_t)names.size()));
    for (size_t i = 0; i < names.size(); i++) head.emplace_back(row_key("Table", (int)i + 1, 2), param_text(names[i], kText64));
    object(p.root, "Header") = std::move(head);
}

std::vector<std::string> table_names(Params& p) {
    std::vector<std::string> names;
    const Object head = object(p.root, "Header");
    for (int i = 1, n = (int)int_of(find_in(head, name_hash("TableNum"))); i <= n; i++) names.push_back(text_of(find_in(head, row_key("Table", i, 2))));
    return names;
}

void drop_table(Params& p, const Cbor& r) {
    std::vector<std::string> names = table_names(p);
    each(r.kind == Cbor::Map && r["table"] ? r["table"] : r, [&](const Cbor& k, const Cbor& v) {
        if (std::find(names.begin(), names.end(), k.text) == names.end()) names.push_back(k.text);
        Object made;
        mix(made, v);
        made_in(p.root.objects, name_hash(k.text)) = std::move(made);
    });
    write_header(p, names);
}

void recipe(Params& p, const Cbor& r) {
    p.root = {};
    std::vector<std::string> names;
    object(p.root, "Header");
    each_kept(r["table"] ? r["table"] : r, [&](const Cbor& k, const Cbor& v, bool gone) {
        if (gone) return;
        names.push_back(k.text);
        std::vector<std::pair<std::string, int>> rows;
        each_kept(v, [&](const Cbor& item, const Cbor& n, bool out) { if (!out && n.whole) rows.emplace_back(item.text, (int)n.whole); });
        Object made;
        made.emplace_back(name_hash("ColumnNum"), param_int((uint32_t)rows.size()));
        for (size_t i = 0; i < rows.size(); i++) {
            made.emplace_back(row_key("ItemName", (int)i + 1, 2), param_text(rows[i].first, kText64));
            made.emplace_back(row_key("ItemNum", (int)i + 1, 2), param_int((uint32_t)rows[i].second));
        }
        object(p.root, k.text.c_str()) = std::move(made);
    });
    write_header(p, names);
}

void shop(Params& p, const Cbor& r) {
    struct Column { const char *snake, *name; uint8_t type; };
    static constexpr Column kColumns[] = {{"sort", "ItemSort", 2}, {"", "ItemName", kText64}, {"num", "ItemNum", 2}, {"adjust_price", "ItemAdjustPrice", 2}, {"look_get_flag", "ItemLookGetFlg", kBool}, {"amount", "ItemAmount", 2}};
    std::vector<std::string> names = table_names(p);
    each(r["table"] ? r["table"] : r, [&](const Cbor& k, const Cbor& items) {
        const uint32_t key = name_hash(k.text);
        const auto known = std::find(names.begin(), names.end(), k.text);
        if (!items) {
            if (known != names.end()) names.erase(known);
            std::erase_if(p.root.objects, [&](auto& o) { return o.first == key; });
            return;
        }
        if (known == names.end()) names.push_back(k.text);
        Object& table = made_in(p.root.objects, key);
        std::vector<std::map<std::string, Value>> rows;
        for (int i = 1, n = (int)int_of(find_in(table, name_hash("ColumnNum"))); i <= n; i++) {
            auto& row = rows.emplace_back();
            for (auto& c : kColumns)
                {
                    const Value* v = find_in(table, row_key(c.name, i, 3));
                    row[c.name] = v ? *v : c.type == kText64 ? param_text("", kText64) : make(c.type, 0);
                }
        }
        each(items, [&](const Cbor& item, const Cbor& v) {
            const auto here = std::find_if(rows.begin(), rows.end(), [&](auto& row) { return text_of(&row["ItemName"]) == item.text; });
            if (v["delete"].yes()) {
                if (here != rows.end()) rows.erase(here);
                return;
            }
            auto& row = here != rows.end() ? *here : rows.emplace_back();
            row["ItemName"] = param_text(item.text, kText64);
            for (auto& c : kColumns)
                if (c.type != kText64) row[c.name] = make(c.type, (uint32_t)v[c.snake].whole);
        });
        std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return (int)int_of(&a.at("ItemSort")) < (int)int_of(&b.at("ItemSort")); });
        table.clear();
        table.emplace_back(name_hash("ColumnNum"), param_int((uint32_t)rows.size()));
        for (size_t i = 0; i < rows.size(); i++)
            for (auto& c : kColumns) table.emplace_back(row_key(c.name, (int)i + 1, 3), rows[i][c.name]);
    });
    write_header(p, names);
}

void life_condition(Params& p, const Cbor& r) {
    for (auto& [snake, name] : {std::pair{"invalid_weathers", "InvalidWeathers"}, {"invalid_times", "InvalidTimes"}, {"delete_weathers", "DeleteWeathers"}, {"delete_times", "DeleteTimes"}})
        if (r[snake]) change_texts(object(p.root, name), r[snake], "Item", 1, 3, kText64);
    if (r["display_dist"]) set_value(object(p.root, "DisplayDistance"), name_hash("Item"), param_float(r["display_dist"].number()));
    for (auto& [snake, name] : {std::pair{"auto_disp_dist_algo", "AutoDisplayDistanceAlgorithm"}, {"y_limit_algo", "YLimitAlgorithm"}})
        if (r[snake]) set_value(object(p.root, name), name_hash("Item"), param_text(r[snake].text, kText));
}

void model_list(Params& p, const Cbor& r) {
    mix(object(p.root, "ControllerInfo"), r["controller_info"]);
    mix(object(p.root, "Attention"), r["attention"]);
    Group& models = group(p.root, "ModelData");
    each(r["model_data"], [&](const Cbor& k, const Cbor& v) {
        Group& g = group(models, ("ModelData_" + std::to_string(k.whole)).c_str());
        set_value(object(g, "Base"), name_hash("Folder"), param_text(v["folder"].text, kText64));
        change_pairs(group(g, "Unit").objects, v["units"], "UnitName", "BindBone", "Unit_", false);
    });
    Group& targets = group(p.root, "AnmTarget");
    each(r["anm_target"], [&](const Cbor& k, const Cbor& v) { mix(group(targets, ("AnmTarget_" + std::to_string(k.whole)).c_str()), v); });
    if (r["locators"].list.empty()) return;
    std::vector<Keyed<Object>> all;
    for (int i = 0;; i++) {
        const uint32_t key = row_key("Locator_", i, 1);
        const Object* o = find_in(p.root.objects, key);
        if (!o) break;
        all.emplace_back(key, *o);
        std::erase_if(p.root.objects, [&](auto& e) { return e.first == key; });
    }
    for (const Cbor& item : r["locators"].list) {
        Object o;
        mix(o, item[0]);
        const auto here = std::find_if(all.begin(), all.end(), [&](auto& e) { return ordered(e.second) == ordered(o); });
        if (item[1].yes()) {
            if (here != all.end()) all.erase(here);
        } else if (here == all.end()) all.emplace_back(0, std::move(o));
    }
    renumber(all, "Locator_");
    p.root.objects.insert(p.root.objects.end(), all.begin(), all.end());
}

void physics(Params& p, const Cbor& r) {
    Group& set = group(p.root, "ParamSet");
    const bool fresh = set.objects.empty();
    Object& head = made_in(set.objects, 1258832850);
    if (fresh) {
        head.emplace_back(name_hash("use_rigid_body_set_num"), param_int(0));
        for (const char* name : {"use_ragdoll", "use_cloth", "use_support_bone", "use_character_controller", "use_contact_info"}) head.emplace_back(name_hash(name), make(kBool, 0));
        head.emplace_back(0xB114F72E, param_int(0));
    }
    const auto uses = [&](const char* name) { set_value(made_in(set.objects, 1258832850), name_hash(name), make(kBool, 1)); };
    if (r["use_system_group_handler"].kind == Cbor::Bool) set_value(head, name_hash("use_system_group_handler"), make(kBool, (uint32_t)r["use_system_group_handler"].whole));
    if (r["ragdoll"]) {
        set_value(object(set, "Ragdoll"), name_hash("ragdoll_setup_file_path"), param_text(r["ragdoll"].text, kText256));
        uses("use_ragdoll");
    }
    if (r["support_bone"]) {
        set_value(object(set, "SupportBone"), name_hash("support_bone_setup_file_path"), param_text(r["support_bone"].text, kText256));
        uses("use_support_bone");
    }
    if (const Cbor& c = r["rigid_contact_info"]) {
        Group& g = group(set, "RigidContactInfo");
        Object& counts = made_in(g.objects, 3387849585);
        for (auto& [list, count, entry] : {std::tuple{"contact_point_info", "contact_point_info_num", "ContactPointInfo_"}, {"collision_info", "collision_info_num", "CollisionInfo_"}}) {
            const int had = (int)int_of(find_in(made_in(g.objects, 3387849585), name_hash(count)));
            const auto& items = c[list].list;
            if (items.empty() && had) continue;
            for (int i = 0; i < had; i++) std::erase_if(g.objects, [&](auto& o) { return o.first == row_key(entry, i, 1); });
            set_value(made_in(g.objects, 3387849585), name_hash(count), param_int((uint32_t)items.size()));
            for (size_t i = 0; i < items.size(); i++) {
                Object o;
                o.emplace_back(name_hash("name"), param_text(items[i]["name"].text, kText32));
                o.emplace_back(name_hash("type"), param_text(items[i]["info_type"].text, kText32));
                if (items[i]["num"]) o.emplace_back(0xDC43AF6E, param_int((uint32_t)items[i]["num"].whole));
                g.objects.emplace_back(row_key(entry, (int)i, 1), std::move(o));
            }
        }
        (void)counts;
        uses("use_contact_info");
    }
    if (const Cbor& sets = r["rigid_body_set"]) {
        Group& g = group(set, "RigidBodySet");
        each(sets, [&](const Cbor& k, const Cbor& v) { group(g, ("RigidBodySet_" + std::to_string(k.whole)).c_str()) = group_of(v); });
        set_value(made_in(set.objects, 1258832850), name_hash("use_rigid_body_set_num"), param_int((uint32_t)g.groups.size()));
    }
    if (const Cbor& c = r["character_controller"]) {
        Group& g = group(set, "CharacterController");
        mix(made_in(g.objects, 2311816730u), c["header"]);
        each(c["forms"], [&](const Cbor& k, const Cbor& v) { mix(group(g, ("Form_" + std::to_string(k.whole)).c_str()), v); });
        set_value(made_in(g.objects, 2311816730u), name_hash("form_num"), param_int((uint32_t)g.groups.size()));
        uses("use_character_controller");
    }
    if (const Cbor& c = r["cloth"]) {
        Group& g = group(set, "Cloth");
        if (c["setup_file_path"]) set_value(made_in(g.objects, 0x2473F535), name_hash("cloth_setup_file_path"), param_text(c["setup_file_path"].text, kText256));
        mix(made_in(g.objects, 0xE216BE13), c["subwind"]);
        each(c["cloths"], [&](const Cbor& k, const Cbor& v) { mix(object(g, ("Cloth_" + std::to_string(k.whole)).c_str()), v); });
        set_value(made_in(g.objects, 0x2473F535), name_hash("cloth_num"), param_int((uint32_t)g.objects.size() - 2));
        uses("use_cloth");
    }
}

void ragdoll_blend(Params& p, const Cbor& r) {
    each(r, [&](const Cbor& k, const Cbor& v) {
        const std::string state = k["state_key"].text, system = k["system_key"].text;
        Group* here = nullptr;
        for (auto& [key, g] : p.root.groups)
            if (const Object* o = find_in(g.objects, name_hash("Setting")); o && field(*o, "StateKey") == state && field(*o, "SystemKey") == system) here = &g;
        if (!here) {
            here = &p.root.groups.emplace_back(0, Group{}).second;
            object(*here, "Setting") = {{name_hash("StateKey"), param_text(state, kText32)}, {name_hash("SystemKey"), param_text(system, kText32)}};
        }
        auto& all = group(*here, "InputWeightList").objects;
        each_kept(v, [&](const Cbor& bone, const Cbor& rate, bool gone) {
            Object* o = named(all, "RigidName", bone.text);
            if (gone) {
                if (o) std::erase_if(all, [&](auto& e) { return &e.second == o; });
                return;
            }
            if (!o) o = &all.emplace_back(0, Object{}).second;
            set_value(*o, name_hash("RigidName"), param_text(bone.text, kText32));
            set_value(*o, name_hash("BlendRate"), param_float(rate.number()));
        });
        renumber(all, "InputWeight_", 1);
    });
    renumber(p.root.groups, "State_", 1);
}

void ragdoll_config(Params& p, const Cbor& r) {
    Group& root = group(p.root, "ConfigRoot");
    mix(object(root, "AttackTypeImpulseData"), r["attack_type_impulse_data"]);
    each(r["impact_impulse_info"], [&](const Cbor& k, const Cbor& v) {
        const size_t at = (size_t)k.whole;
        while (root.groups.size() <= at) root.groups.emplace_back(0, Group{});
        mix(root.groups[at].second, v);
    });
    renumber(root.groups, "ImpactImpulseInfo", 1, 2);
}

void ragdoll_config_list(Params& p, const Cbor& r) {
    mix(object(p.root, "CommonData"), r["common_data"]);
    mix(group(p.root, "ImpulseParamList"), r["impulse_params"]);
    auto& all = group(p.root, "BodyParamList").objects;
    each_kept(r["body_param_list"], [&](const Cbor& k, const Cbor& v, bool gone) {
        Object* o = named(all, "RigidName", k.text);
        if (gone) {
            if (o) std::erase_if(all, [&](auto& e) { return &e.second == o; });
            return;
        }
        if (!o) o = &all.emplace_back(0, Object{}).second;
        set_value(*o, name_hash("RigidName"), param_text(k.text, kText64));
        if (v["friction_scale"]) set_value(*o, name_hash("FrictionScale"), param_float(v["friction_scale"].number()));
        if (v["buoyancy_scale"]) set_value(*o, name_hash("BuoyancyScale"), param_float(v["buoyancy_scale"].number()));
    });
    renumber(all, "BodyParam_");
}

Tree real_tree(float f) { return number(Tree::Float, int_of(&static_cast<const Value&>(param_float(f)))); }
Tree whole_tree(int64_t v) { return number(v > 0x7FFFFFFF ? Tree::Uint : Tree::Int, (uint32_t)v); }
Tree hash_tree(int64_t v) { return number(v < 0 || v > 0x7FFFFFFF ? Tree::Uint : Tree::Int, (uint32_t)v); }
Tree flag_tree(const Cbor& v) { return number(Tree::Bool, v.yes()); }

Tree plain_tree(const Cbor& v) {
    switch (v.kind) {
    case Cbor::Bool: return flag_tree(v);
    case Cbor::Whole: return whole_tree(v.whole);
    case Cbor::Real: return real_tree((float)v.real);
    case Cbor::Text: return words(v.text);
    default: return {};
    }
}

Tree tree_of(const Cbor& v) {
    if (v.kind != Cbor::Map || v.keys.size() != 1) return {};
    const std::string& type = v.keys[0].text;
    const Cbor& in = v.list[0];
    if (type == "String") return words(in.text);
    if (type == "Bool") return flag_tree(in);
    if (type == "I32") return number(Tree::Int, (uint32_t)in.whole);
    if (type == "U32") return number(Tree::Uint, (uint32_t)in.whole);
    if (type == "Float") return real_tree(in.number());
    Tree t;
    if (type == "Map") {
        t.type = Tree::Map;
        each(in, [&](const Cbor& k, const Cbor& e) { t.map[k.name()] = tree_of(e); });
    } else if (type == "Array") {
        t.type = Tree::List;
        for (const Cbor& e : in.list) t.list.push_back(tree_of(e));
    } else if (type == "I64" || type == "U64") {
        t.type = type == "I64" ? Tree::Long : Tree::Ulong;
        t.bits = (uint64_t)in.whole;
    } else if (type == "Double") {
        const double d = in.kind == Cbor::Real ? in.real : (double)in.whole;
        t.type = Tree::Double;
        memcpy(&t.bits, &d, 8);
    } else throw Unreadable{"it holds a kind of value that is not known"};
    return t;
}

void shallow(Tree& now, const Tree& more) {
    if (now.type != Tree::Map || more.type != Tree::Map) { now = more; return; }
    for (auto& [k, v] : more.map) {
        if (v.type == Tree::None) now.map.erase(k);
        else now.map[k] = v;
    }
}

void drop_empty(Tree& t) {
    if (t.type == Tree::Map) std::erase_if(t.map, [](auto& p) { return p.second.type == Tree::None; });
}

void as_list(Tree& t) { if (t.type != Tree::List) t = Tree{Tree::List}; }
void as_map(Tree& t) { if (t.type != Tree::Map) t = Tree{Tree::Map}; }

Tree* named(Tree& list, const char* key, const std::string& name) {
    for (Tree& t : list.list)
        if (look(t, key).text == name) return &t;
    return nullptr;
}

void remove(Tree& list, const Tree* t) { std::erase_if(list.list, [&](const Tree& e) { return &e == t; }); }

bool alike(const Tree& a, const Tree& b) {
    const auto kind = [](uint8_t t) { return t == Tree::Uint ? (uint8_t)Tree::Int : t; };
    if (kind(a.type) != kind(b.type) || a.bits != b.bits || a.text != b.text || a.list.size() != b.list.size() || a.map.size() != b.map.size()) return false;
    return std::equal(a.list.begin(), a.list.end(), b.list.begin(), alike) &&
        std::equal(a.map.begin(), a.map.end(), b.map.begin(), [](auto& x, auto& y) { return x.first == y.first && alike(x.second, y.second); });
}

void change_values(Tree& list, const Cbor& items, const std::function<Tree(const Cbor&)>& make_one) {
    as_list(list);
    for (const Cbor& item : items.list) {
        const Tree t = make_one(item[0]);
        const auto here = std::find_if(list.list.begin(), list.list.end(), [&](const Tree& e) { return alike(e, t); });
        if (item[1].yes()) {
            if (here != list.list.end()) list.list.erase(here);
        } else if (here == list.list.end()) list.list.push_back(t);
    }
}

void change_named(Tree& list, const Cbor& items, const char* key, bool whole, const std::function<Tree(const Cbor&)>& make_one) {
    as_list(list);
    std::map<std::string, size_t> places;
    for (size_t i = 0; i < list.list.size(); i++) places.emplace(look(list.list[i], key).text, i);
    std::set<size_t> gone;
    each_kept(items, [&](const Cbor& k, const Cbor& v, bool out) {
        const auto it = places.find(k.text);
        if (out) {
            if (it != places.end()) gone.insert(it->second);
            return;
        }
        Tree made = make_one(v);
        if (it == places.end()) drop_empty(made), list.list.push_back(std::move(made));
        else if (whole) drop_empty(made), list.list[it->second] = std::move(made);
        else shallow(list.list[it->second], made);
    });
    size_t i = 0;
    std::erase_if(list.list, [&](const Tree&) { return gone.count(i++) != 0; });
}

void whole_tree_file(Tree& root, const Cbor& r) {
    const Tree more = tree_of(r);
    if (root.type == Tree::None) as_map(root);
    shallow(root, more);
    drop_empty(root);
}

void actor_info(Tree& root, const Cbor& r) {
    std::map<uint32_t, Tree> all;
    as_map(root);
    for (Tree& t : list_in(root, "Actors").list) {
        const uint32_t key = name_hash(look(t, "name").text);
        all.emplace(key, std::move(t));
    }
    each_kept(r, [&](const Cbor& k, const Cbor& v, bool gone) {
        const uint32_t key = (uint32_t)k.whole;
        if (gone) { all.erase(key); return; }
        Tree t = tree_of(v);
        if (const auto it = all.find(key); it != all.end()) shallow(it->second, t);
        else if (look(t, "name").type == Tree::Text) drop_empty(t), all.emplace(key, std::move(t));
    });
    Tree &actors = list_in(root, "Actors"), &hashes = list_in(root, "Hashes");
    actors.list.clear();
    hashes.list.clear();
    for (auto& [key, t] : all) {
        hashes.list.push_back(hash_tree(key));
        actors.list.push_back(std::move(t));
    }
}

void area_data(Tree& root, const Cbor& r) {
    as_list(root);
    std::map<uint32_t, Tree> all;
    for (Tree& t : root.list) {
        const uint32_t key = (uint32_t)look(t, "AreaNumber").bits;
        all.emplace(key, std::move(t));
    }
    each_kept(r, [&](const Cbor& k, const Cbor& v, bool gone) {
        if (gone) { all.erase((uint32_t)k.whole); return; }
        Tree& t = all[(uint32_t)k.whole];
        as_map(t);
        shallow(t, tree_of(v));
        t.map["AreaNumber"] = number(Tree::Int, (uint32_t)k.whole);
    });
    root.list.clear();
    for (auto& [key, t] : all) root.list.push_back(std::move(t));
}

void sound_lists(Tree& root, const Cbor& r) {
    as_map(root);
    each_kept(r, [&](const Cbor& k, const Cbor& v, bool gone) {
        if (gone) { root.map.erase(k.text); return; }
        Tree& list = root.map[k.text];
        as_list(list);
        each(v, [&](const Cbor& bars, const Cbor& out) {
            const auto it = std::find_if(list.list.begin(), list.list.end(), [&](const Tree& t) { return t.text == bars.text; });
            if (out.yes()) {
                if (it != list.list.end()) list.list.erase(it);
            } else if (it == list.list.end()) list.list.push_back(words(bars.text));
        });
    });
}

Tree cook_groups(const Cbor& v) {
    Tree t{Tree::List};
    for (const Cbor& g : v.list) {
        if (g[1].yes()) continue;
        if (g[0].kind == Cbor::Whole) { t.list.push_back(hash_tree(g[0].whole)); continue; }
        t.list.push_back(cook_groups(g[0]));
    }
    return t;
}

Tree cook_recipe(const Cbor& v) {
    Tree t{Tree::Map};
    if (v["actors"]) t.map["Actors"] = cook_groups(v["actors"]);
    if (v["hb"]) t.map["HB"] = number(Tree::Int, (uint32_t)v["hb"].whole);
    if (v["num"]) t.map["Num"] = number(Tree::Int, (uint32_t)v["num"].whole);
    t.map["Recipe"] = hash_tree(v["recipe"].whole);
    if (v["tags"]) t.map["Tags"] = cook_groups(v["tags"]);
    return t;
}

void cook_data(Tree& root, const Cbor& r) {
    as_map(root);
    change_values(root.map["Recipes"], r["recipes"], cook_recipe);
    change_values(root.map["SingleRecipes"], r["single_recipes"], cook_recipe);
    Tree& system = root.map["System"];
    as_map(system);
    const Cbor& s = r["system"];
    each(s, [&](const Cbor& k, const Cbor& v) {
        std::string key = k.text;
        for (char& c : key) c = (char)toupper((unsigned char)c);
        if (k.text == "cei") change_values(system.map[key], v, [](const Cbor& e) {
            Tree t{Tree::Map};
            for (auto& [snake, name] : {std::pair{"bt", "BT"}, {"mr", "MR"}, {"ma", "Ma"}, {"mi", "Mi"}, {"ssa", "SSA"}}) t.map[name] = plain_tree(e[snake]);
            t.map["T"] = hash_tree(e["t"].whole);
            return t;
        });
        else if (k.text == "nmmr" || k.text == "nmssr") change_values(system.map[key], v, plain_tree);
        else if (v) system.map[key] = plain_tree(v);
    });
}

void level_series(Tree& list, const Cbor& items, const char* value) {
    std::vector<std::pair<int64_t, Tree>> made;
    each_kept(items, [&](const Cbor& k, const Cbor& v, bool gone) {
        const bool pair = k.kind == Cbor::List;
        const std::string name = pair ? k[0].text : k.text;
        const auto it = std::find_if(list.list.begin(), list.list.end(), [&](const Tree& t) { return look(t, "name").text == name && (!pair || (int32_t)look(t, "plus").bits == k[1].whole); });
        const Cbor& amount = v.kind == Cbor::List ? v[0] : v;
        if (gone) {
            if (it != list.list.end()) list.list.erase(it);
        } else if (it != list.list.end()) it->map[value] = real_tree(amount.number());
        else {
            Tree t{Tree::Map};
            t.map["name"] = words(name);
            if (pair) t.map["plus"] = number(Tree::Int, (uint32_t)k[1].whole);
            t.map[value] = real_tree(amount.number());
            made.emplace_back(v[1].whole, std::move(t));
        }
    });
    std::stable_sort(made.begin(), made.end(), [](auto& a, auto& b) { return a.first < b.first; });
    for (auto& [at, t] : made) list.list.push_back(std::move(t));
}

void level_sensor(Tree& root, const Cbor& r) {
    as_map(root);
    Tree& enemies = list_in(root, "enemy");
    each_kept(r["enemy"], [&](const Cbor& k, const Cbor& v, bool gone) {
        Tree* here = named(enemies, "species", k.text);
        if (gone) { remove(enemies, here); return; }
        if (!here) {
            enemies.list.push_back(Tree{Tree::Map});
            here = &enemies.list.back();
            here->map["species"] = words(k.text);
        }
        level_series(list_in(*here, "actors"), v, "value");
    });
    level_series(list_in(root, "flag"), r["flag"], "point");
    as_map(root.map["setting"]);
    each_kept(r["setting"], [&](const Cbor& k, const Cbor& v, bool gone) {
        if (gone) root.map["setting"].map.erase(k.text);
        else root.map["setting"].map[k.text] = real_tree((v.kind == Cbor::List ? v[0] : v).number());
    });
    Tree& weapons = list_in(root, "weapon");
    each_kept(r["weapon"], [&](const Cbor& series, const Cbor& kinds, bool all_gone) {
        if (all_gone) { std::erase_if(weapons.list, [&](const Tree& t) { return look(t, "series").text == series.text; }); return; }
        each_kept(kinds, [&](const Cbor& type, const Cbor& v, bool gone) {
            const auto it = std::find_if(weapons.list.begin(), weapons.list.end(), [&](const Tree& t) { return look(t, "series").text == series.text && look(t, "actorType").text == type.text; });
            if (gone) {
                if (it != weapons.list.end()) weapons.list.erase(it);
                return;
            }
            Tree* here = it != weapons.list.end() ? &*it : nullptr;
            if (!here) {
                weapons.list.push_back(Tree{Tree::Map});
                here = &weapons.list.back();
                here->map["series"] = words(series.text);
                here->map["actorType"] = words(type.text);
            }
            here->map["not_rank_up"] = flag_tree(v["not_rank_up"]);
            level_series(list_in(*here, "actors"), v["actors"], "value");
        });
    });
}

std::string shortest(float f) {
    char b[64];
    const auto end = std::to_chars(b, b + sizeof b, f, std::chars_format::scientific).ptr;
    std::string s(b, end), digits, out;
    if (!std::isfinite(f)) return s;
    const size_t e = s.find('e');
    int power = atoi(s.c_str() + e + 1);
    for (const char c : s.substr(0, e))
        if (isdigit((unsigned char)c)) digits += c;
    if (s[0] == '-') out = "-";
    if (power < 0) return out + "0." + std::string((size_t)(-power - 1), '0') + digits;
    if ((int)digits.size() <= power + 1) return digits == "0" ? out + "0" : out + digits + std::string((size_t)(power + 1) - digits.size(), '0');
    return out + digits.substr(0, (size_t)power + 1) + "." + digits.substr((size_t)power + 1);
}

struct Marker { const char *field, *key, *more; bool scaled = false, shaped = false; };
constexpr Marker kMarkers[] = {{"dlc_restart_pos", "DLCRestartPos", "UniqueName"}, {"collab_anchor", "FldObj_DLC_ShootingStarCollaborationAnchor", "collaboSSOpenFlagName"},
    {"korok_location", "KorokLocation", "Flag"}, {"location_marker", "LocationMarker", "MessageID"}, {"location_pointer", "LocationPointer", "MessageID"},
    {"non_auto_gen_area", "NonAutoGenArea", "", true, true}, {"non_auto_placement", "NonAutoPlacement", "", true, true}, {"road_npc_rest_station", "RoadNpcRestStation", ""},
    {"start_pos", "StartPos", "PosName"}, {"static_grudge_location", "StaticGrudgeLocation", "EyeballHashId"}, {"target_pos_marker", "TargetPosMarker", "UniqueName"},
    {"tera_water_disable", "TeraWaterDisable", "", true}, {"terrain_hide_center_tag", "TerrainHideCenterTag", "", true}};

std::string marker_id(const Marker& m, const Tree& t) {
    std::string id;
    const auto place = [&](const char* key) { for (const char* axis : {"Y", "X", "Z"}) id += shortest(real(look(look(t, key), axis)) * 100000.0f); };
    place("Translate");
    if (m.scaled) place("Scale");
    if (m.shaped) id += shortest(real(look(t, "RotateY"))) + look(t, "Shape").text;
    if (*m.more) {
        const Tree& v = look(t, m.more);
        id += v.type == Tree::Text ? v.text : v.type != Tree::None || !strcmp(m.more, "EyeballHashId") ? std::to_string((uint32_t)v.bits) : "";
    }
    return std::to_string(name_hash(id));
}

std::string marker_key(const std::string& snake) {
    static const char* const names[] = {"Scale", "Translate", "Rotate", "UniqueName", "CollaboShootingStarDirection", "CollaboShootingStarEndHour", "CollaboShootingStarStartHour",
        "collaboSSFalloutFlagName", "collaboSSOpenFlagName", "collaboSSQuestFlag", "Flag", "HiddenKorokBodyColor", "HiddenKorokLeftPlantType", "HiddenKorokMaskType",
        "HiddenKorokRightPlantType", "IsAppearCheck", "IsHiddenKorokLiftAppear", "IsInvisibleKorok", "KorokEventStartWaitFrame", "PlacementType", "RailMoveSpeed",
        "TerritoryArea", "Icon", "MessageID", "Priority", "SaveFlag", "WarpDestMapName", "WarpDestPosName", "LocationPriority", "PointerType", "ShowLevel", "EnableAutoFlower",
        "RotateY", "Shape", "NonAutoPlacementAnimal", "NonAutoPlacementBird", "NonAutoPlacementEnemy", "NonAutoPlacementFish", "NonAutoPlacementInsect", "NonAutoPlacementMaterial",
        "NonEnemySearchPlayer", "NotUseForStats", "RestHorseLeft", "RestOnlyNpc", "RestWithHorse", "Map", "PlayerState", "PosName", "EyeballHashId"};
    const auto low = [](std::string s) {
        std::erase(s, '_');
        for (char& c : s) c = (char)tolower((unsigned char)c);
        return s;
    };
    for (const char* n : names)
        if (low(n) == low(snake)) return n;
    throw Unreadable{"it holds a kind of marker that is not known"};
}

Tree marker_tree(const Cbor& v) {
    Tree t{Tree::Map};
    each(v, [&](const Cbor& k, const Cbor& e) {
        if (!e) return;
        const std::string key = marker_key(k.text);
        if (e.kind != Cbor::Map) { t.map[key] = key == "EyeballHashId" ? number(Tree::Uint, (uint32_t)e.whole) : plain_tree(e); return; }
        if (e.keys.size() == 1 && e.keys[0].text == "Map") { t.map[key] = tree_of(e); return; }
        Tree& axes = t.map[key];
        as_map(axes);
        each_kept(e, [&](const Cbor& axis, const Cbor& n, bool gone) {
            if (!gone) axes.map[axis.kind == Cbor::Text ? axis.text : std::string(1, (char)axis.whole)] = real_tree(n.number());
        });
    });
    return t;
}

void main_static(Tree& root, const Cbor& r) {
    as_map(root);
    for (const Marker& m : kMarkers) {
        const Cbor& items = r[m.field];
        if (items.list.empty()) continue;
        Tree& list = list_in(root, m.key);
        std::map<std::string, size_t> places;
        for (size_t i = 0; i < list.list.size(); i++) places.emplace(marker_id(m, list.list[i]), i);
        std::set<size_t> gone;
        each_kept(items, [&](const Cbor& k, const Cbor& v, bool out) {
            const auto it = places.find(k.name());
            if (out) {
                if (it != places.end()) gone.insert(it->second);
                return;
            }
            const Tree t = marker_tree(v);
            if (it == places.end()) { list.list.push_back(t); return; }
            for (auto& [key, e] : t.map) {
                Tree& now = list.list[it->second].map[key];
                if (e.type == Tree::Map) shallow(now, e);
                else now = e;
            }
        });
        size_t i = 0;
        std::erase_if(list.list, [&](const Tree&) { return gone.count(i++) != 0; });
    }
}

void dungeon_static(Tree& root, const Cbor& r) {
    as_map(root);
    each(r["general"], [&](const Cbor& k, const Cbor& v) { change_values(root.map[k.text], v, tree_of); });
    Tree& all = list_in(root, "StartPos");
    const auto drop = [&](const std::string& map, const std::string* name) {
        std::erase_if(all.list, [&](const Tree& t) { return look(t, "Map").text == map && (!name || look(t, "PosName").text == *name); });
    };
    each_kept(r["start_pos"], [&](const Cbor& map, const Cbor& places, bool all_gone) {
        if (all_gone) { drop(map.text, nullptr); return; }
        each_kept(places, [&](const Cbor& name, const Cbor& v, bool gone) {
            if (gone) { drop(map.text, &name.text); return; }
            const auto it = std::find_if(all.list.begin(), all.list.end(), [&](const Tree& t) { return look(t, "Map").text == map.text && look(t, "PosName").text == name.text; });
            Tree& t = it != all.list.end() ? *it : all.list.emplace_back();
            as_map(t);
            t.map["Map"] = words(map.text);
            t.map["PosName"] = words(name.text);
            for (auto& [snake, key] : {std::pair{"rotate", "Rotate"}, {"translate", "Translate"}})
                if (v[snake].kind == Cbor::Map) t.map[key] = tree_of(v[snake]);
            if (v["player_state"].kind == Cbor::Text) t.map["PlayerState"] = words(v["player_state"].text);
        });
    });
}

void map_unit(Tree& root, const Cbor& r) {
    as_map(root);
    for (auto& [snake, key] : {std::pair{"pos_x", "LocationPosX"}, {"pos_z", "LocationPosZ"}, {"size", "LocationSize"}})
        if (r[snake]) root.map[key] = real_tree(r[snake].number());
    for (auto& [snake, key] : {std::pair{"objects", "Objs"}, {"rails", "Rails"}}) {
        Tree& list = list_in(root, key);
        if (r[snake].list.empty()) continue;
        std::map<uint32_t, Tree> all;
        for (Tree& t : list.list) {
            const uint32_t id = (uint32_t)look(t, "HashId").bits;
            all.emplace(id, std::move(t));
        }
        each_kept(r[snake], [&](const Cbor& k, const Cbor& v, bool gone) {
            const uint32_t id = k.kind == Cbor::Text ? (uint32_t)strtoul(k.text.c_str(), nullptr, 10) : (uint32_t)k.whole;
            if (gone) all.erase(id);
            else all.insert_or_assign(id, tree_of(v));
        });
        list.list.clear();
        for (auto& [id, t] : all) list.list.push_back(std::move(t));
    }
}

void quests(Tree& root, const Cbor& r) { change_named(root, r, "Name", true, tree_of); }

void residents(Tree& root, const Cbor& r) {
    as_list(root);
    each_kept(r, [&](const Cbor& k, const Cbor& v, bool gone) {
        Tree* here = named(root, "name", k.text);
        if (gone) { remove(root, here); return; }
        if (!here) here = &root.list.emplace_back(Tree{Tree::Map});
        here->map["name"] = words(k.text);
        if (v["only_res"].kind == Cbor::Bool) here->map["only_res"] = flag_tree(v["only_res"]);
        if (v["scale"].kind == Cbor::Map) here->map["scale"] = tree_of(v["scale"]);
    });
}

void resident_events(Tree& root, const Cbor& r) {
    as_list(root);
    each_kept(r, [&](const Cbor& entry, const Cbor& files, bool all_gone) {
        if (all_gone) { std::erase_if(root.list, [&](const Tree& t) { return look(t, "entry").text == entry.text; }); return; }
        each(files, [&](const Cbor& file, const Cbor& gone) {
            const auto it = std::find_if(root.list.begin(), root.list.end(), [&](const Tree& t) { return look(t, "entry").text == entry.text && look(t, "file").text == file.text; });
            if (gone.yes()) {
                if (it != root.list.end()) root.list.erase(it);
            } else if (it == root.list.end()) {
                Tree& t = root.list.emplace_back(Tree{Tree::Map});
                t.map["entry"] = words(entry.text);
                t.map["file"] = words(file.text);
            }
        });
    });
}

void shop_places(Tree& root, const Cbor& r) {
    as_map(root);
    for (auto& [snake, key] : {std::pair{"area_info", "ShopAreaInfo"}, {"sold_out_info", "SoldOutInfo"}}) {
        Tree& part = root.map[key];
        as_map(part);
        Tree &hashes = list_in(part, "Hashes"), &values = list_in(part, "Values");
        std::map<uint32_t, Tree> all;
        for (size_t i = 0; i < std::min(hashes.list.size(), values.list.size()); i++) all.emplace((uint32_t)hashes.list[i].bits, std::move(values.list[i]));
        each_kept(r[snake], [&](const Cbor& k, const Cbor& v, bool gone) {
            const uint32_t id = (uint32_t)(k.kind == Cbor::Map && !k.list.empty() ? k.list[0].whole : k.whole);
            if (gone) { all.erase(id); return; }
            Tree& t = all[id];
            as_map(t);
            shallow(t, tree_of(v));
        });
        hashes.list.clear();
        values.list.clear();
        for (auto& [id, t] : all) {
            hashes.list.push_back(hash_tree(id));
            values.list.push_back(std::move(t));
        }
    }
}

void tips(Tree& root, const Cbor& r) {
    change_named(root, r, "MessageId", false, [](const Cbor& v) {
        Tree t{Tree::Map};
        for (auto& [snake, key] : {std::pair{"condition_entry", "ConditionEntry"}, {"condition_file", "ConditionFile"}, {"interval", "Interval"}, {"interval_option", "IntervalOption"}, {"message_id", "MessageId"}, {"priority", "Priority"}})
            if (v[snake]) t.map[key] = plain_tree(v[snake]);
        return t;
    });
}

void locations(Tree& root, const Cbor& r) {
    as_list(root);
    each_kept(r, [&](const Cbor& name, const Cbor& items, bool all_gone) {
        if (all_gone) { std::erase_if(root.list, [&](const Tree& t) { return look(t, "MessageID").text == name.text; }); return; }
        change_values(root, items, [&](const Cbor& v) {
            Tree t{Tree::Map};
            t.map["MessageID"] = words(name.text);
            t.map["ShowLevel"] = number(Tree::Int, (uint32_t)v["show_level"].whole);
            t.map["Translate"] = tree_of(v["translate"]);
            t.map["Type"] = number(Tree::Int, (uint32_t)v["ltype"].whole);
            return t;
        });
    });
    std::stable_sort(root.list.begin(), root.list.end(), [](const Tree& a, const Tree& b) { return look(a, "MessageID").text < look(b, "MessageID").text; });
}

void traverse_list(Tree& root, const Cbor& r) {
    as_map(root);
    each_kept(r, [&](const Cbor& k, const Cbor& items, bool all_gone) {
        if (all_gone) { root.map.erase(k.text); return; }
        Tree& list = list_in(root, k.text.c_str());
        each_kept(items, [&](const Cbor& id, const Cbor& name, bool gone) {
            const auto it = std::find_if(list.list.begin(), list.list.end(), [&](const Tree& t) { return (uint32_t)look(t, "HashId").bits == (uint32_t)id.whole; });
            if (gone) {
                if (it != list.list.end()) list.list.erase(it);
                return;
            }
            Tree& t = it != list.list.end() ? *it : list.list.emplace_back(Tree{Tree::Map});
            t.map["HashId"] = number(Tree::Uint, (uint32_t)id.whole);
            t.map["UnitConfigName"] = words(name.text);
        });
    });
}

void effects(Tree& root, const Cbor& r) {
    as_list(root);
    if (root.list.empty()) root.list.push_back(Tree{Tree::Map});
    each(r, [&](const Cbor& k, const Cbor& v) {
        Tree& t = root.list[0].map[k.text];
        const Cbor& levels = v["Normal"];
        if (!levels) return;
        as_list(t);
        if (t.list.size() < 2) {
            t.list.assign(2, Tree{Tree::Map});
            t.list[0].map["special"] = number(Tree::Bool, 0);
        }
        Tree& values = list_in(t.list[1], "values");
        for (const Cbor& item : levels.list) {
            const size_t at = (size_t)item[0][0].whole;
            if (item[1].yes() || at > 64) continue;
            while (values.list.size() <= at) values.list.push_back(Tree{Tree::Map});
            values.list[at].map["val"] = real_tree(item[0][1].number());
        }
    });
}

using ParamsChange = void (*)(Params&, const Cbor&);
using TreeChange = void (*)(Tree&, const Cbor&);
const std::map<std::string, ParamsChange> kParams = {{"ActorLink", actor_link}, {"AIProgram", ai_program}, {"AnimSeq", anim_sequence}, {"ASList", anim_list}, {"AttClient", att_client},
    {"AttClientList", att_client_list}, {"Awareness", whole_params}, {"BoneControl", bone_control}, {"Chemical", chemical}, {"ChemicalRes", chemical_table}, {"DamageParam", whole_params},
    {"Demo", whole_params}, {"DropTable", drop_table}, {"GeneralParamList", whole_params}, {"GenericAamp", whole_params}, {"LifeCondition", life_condition}, {"Lod", whole_params},
    {"ModelList", model_list}, {"Physics", physics}, {"RagdollBlendWeight", ragdoll_blend}, {"RagdollConfig", ragdoll_config}, {"RagdollConfigList", ragdoll_config_list},
    {"Recipe", recipe}, {"ShopData", shop}, {"UMii", whole_params}, {"WorldInfo", whole_params}};
const std::map<std::string, TreeChange> kTrees = {{"ActorInfo", actor_info}, {"AISchedule", whole_tree_file}, {"AnimationInfo", whole_tree_file}, {"AreaData", area_data},
    {"BarslistInfo", sound_lists}, {"CookData", cook_data}, {"EventInfo", whole_tree_file}, {"GenericByml", whole_tree_file}, {"LazyTraverseList", traverse_list}, {"LevelSensor", level_sensor},
    {"Location", locations}, {"MainStatic", main_static}, {"MapUnit", map_unit}, {"QuestProduct", quests}, {"ResidentActors", residents}, {"ResidentEvents", resident_events},
    {"ShopGameDataInfo", shop_places}, {"Static", dungeon_static}, {"StatusEffectList", effects}, {"Tips", tips}};

Tree flag_of(const Cbor& v) {
    Tree t{Tree::Map};
    for (auto& [snake, key] : {std::pair{"category", "Category"}, {"data_name", "DataName"}, {"delete_rev", "DeleteRev"}, {"hash_value", "HashValue"}, {"is_event_associated", "IsEventAssociated"},
             {"is_one_trigger", "IsOneTrigger"}, {"is_program_readable", "IsProgramReadable"}, {"is_program_writable", "IsProgramWritable"}, {"is_save", "IsSave"}, {"reset_type", "ResetType"}})
        if (v[snake]) t.map[key] = v[snake].kind == Cbor::Whole ? number(Tree::Int, (uint32_t)v[snake].whole) : plain_tree(v[snake]);
    for (auto& [snake, key] : {std::pair{"init_value", "InitValue"}, {"max_value", "MaxValue"}, {"min_value", "MinValue"}}) t.map[key] = tree_of(v[snake]);
    return t;
}

Bytes flags(const Cbor& r, const Bytes& base) {
    Tree notes{Tree::Map};
    each(r, [&](const Cbor& kind, const Cbor& part) {
        Tree group{Tree::Map}, add{Tree::Map}, del{Tree::List};
        each_kept(part["flags"], [&](const Cbor& name, const Cbor& v, bool gone) {
            if (gone) del.list.push_back(words(name.text));
            else add.map[name.text] = flag_of(v);
        });
        group.map["add"] = std::move(add);
        group.map["del"] = std::move(del);
        notes.map[kind.text] = std::move(group);
    });
    Bytes d = base;
    put_flags(d, notes);
    return d;
}

Bytes saved(const Cbor& r, const Bytes& base) {
    Tree notes{Tree::Map}, add{Tree::List}, del{Tree::List};
    each(r["game_data.sav"]["flags"], [&](const Cbor& flag, const Cbor& gone) {
        if (gone.yes()) { del.list.push_back(number(Tree::Int, (uint32_t)flag["hash"].whole)); return; }
        Tree t{Tree::Map};
        t.map["DataName"] = words(flag["name"].text);
        t.map["HashValue"] = number(Tree::Int, (uint32_t)flag["hash"].whole);
        add.list.push_back(std::move(t));
    });
    notes.map["add"] = std::move(add);
    notes.map["del"] = std::move(del);
    Bytes d = base;
    put_saved(d, notes);
    return d;
}

Bytes messages(const Cbor& r, const Bytes* base, bool only_new) {
    Archive a;
    if (base) a = read_archive(*base);
    each(r, [&](const Cbor& k, const Cbor& v) {
        const std::string name = k.text + ".msbt";
        Archive::File* f = a.find(name);
        if (!f) a.files.push_back({name, {}, 8}), f = &a.files.back();
        put_messages(f->data, Json::read(v.text)["entries"], only_new);
    });
    return write_archive(a);
}

Bytes layouts(const Cbor& r, const Bytes* base) {
    Archive a;
    if (base) a = read_archive(*base);
    each(r, [&](const Cbor& k, const Cbor& v) {
        Archive::File* f = a.find(k.text);
        if (!f) {
            const bool picture = k.text.ends_with(".bflim") || k.text.ends_with(".bffnt");
            a.files.push_back({k.text, {}, picture ? 0x2000u : k.text.ends_with(".bnsh") || k.text.ends_with(".bnsh_fsh") ? 0x1000u : 4u});
            f = &a.files.back();
        }
        f->data = raw_bytes(v);
    });
    return write_archive(a);
}
}

Bytes ukmm_apply(const std::string& kind, const Cbor& r, const Bytes* base, bool only_new) {
    if (const auto it = kParams.find(kind); it != kParams.end()) {
        Params p;
        if (base) p = read_params(*base);
        else p.root_name = name_hash("param_root"), p.kind = it->second == whole_params ? "" : "xml";
        it->second(p, r);
        return write_params(p);
    }
    if (const auto it = kTrees.find(kind); it != kTrees.end()) {
        TreeFile f;
        if (base) f = read_tree(*base);
        it->second(f.root, r);
        return write_tree(f);
    }
    if (kind == "MessagePack") return messages(r, base, only_new);
    if (kind == "LayoutArchive" || kind == "FontArchive") return layouts(r, base);
    if (kind == "BinaryOverride") return raw_bytes(r.kind == Cbor::Map ? r["data"] : r[0]);
    if (!base) throw Unreadable{"the game's own file for it is missing"};
    if (kind == "GameDataPack") return flags(r, *base);
    if (kind == "SaveDataPack") return saved(r, *base);
    throw Unreadable{"this kind of file is not known"};
}
