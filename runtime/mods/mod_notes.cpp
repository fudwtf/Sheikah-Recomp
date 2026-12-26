#include "mod_notes.h"
#include "format_tools.h"
#include "core/json.h"
#include "yaml.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <set>

using namespace formats;

namespace {
constexpr size_t kFlagsPerFile = 4096, kSavedPerFile = 8192;

std::string read_text(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

void mix(Tree& now, const Tree& more) {
    if (now.type != Tree::Map || more.type != Tree::Map) { now = more; return; }
    for (auto& [k, v] : more.map) {
        const auto [it, fresh] = now.map.try_emplace(k, v);
        if (!fresh) mix(it->second, v);
    }
}

template <class F>
auto on_tree(F change) {
    return [change](Bytes& d) {
        TreeFile f = read_tree(d);
        change(f.root);
        d = write_tree(f);
    };
}

void change_actors(Tree& root, const Tree& notes) {
    Tree& actors = list_in(root, "Actors");
    std::map<uint32_t, size_t> known;
    for (size_t i = 0; i < actors.list.size(); i++) known[name_hash(look(actors.list[i], "name").text)] = i;
    for (auto& [key, more] : notes.map) {
        const auto it = known.find((uint32_t)strtoul(key.c_str(), nullptr, 10));
        if (it == known.end()) {
            if (look(more, "name").type == Tree::Text) actors.list.push_back(more);
            continue;
        }
        Tree& actor = actors.list[it->second];
        const uint64_t size = look(actor, "instSize").bits;
        mix(actor, more);
        if (size > look(actor, "instSize").bits) actor.map["instSize"].bits = size;
    }
    std::sort(actors.list.begin(), actors.list.end(), [](const Tree& a, const Tree& b) { return name_hash(look(a, "name").text) < name_hash(look(b, "name").text); });
    Tree& hashes = list_in(root, "Hashes");
    hashes.list.clear();
    for (const Tree& a : actors.list) {
        const uint32_t h = name_hash(look(a, "name").text);
        hashes.list.push_back(number(h >> 31 ? Tree::Uint : Tree::Int, h));
    }
}

void change_placed(Tree& list, const Tree& notes) {
    if (notes.type != Tree::Map) return;
    std::map<uint32_t, Tree> all;
    for (Tree& t : list.list) {
        const uint32_t id = (uint32_t)look(t, "HashId").bits;
        all.emplace(id, std::move(t));
    }
    for (const Tree& id : look(notes, "del").list) all.erase((uint32_t)id.bits);
    for (auto& [id, t] : look(notes, "mod").map) all.insert_or_assign((uint32_t)strtoul(id.c_str(), nullptr, 10), t);
    for (const Tree& t : look(notes, "add").list) all.insert_or_assign((uint32_t)look(t, "HashId").bits, t);
    list.list.clear();
    for (auto& [id, t] : all) list.list.push_back(std::move(t));
}

void change_map(Tree& root, const Tree& notes) {
    const bool split = notes.map.count("Objs") || notes.map.count("Rails");
    change_placed(list_in(root, "Objs"), split ? look(notes, "Objs") : notes);
    const Tree& rails = look(notes, "Rails");
    if (split && std::any_of(rails.map.begin(), rails.map.end(), [](auto& p) { return !p.second.list.empty() || !p.second.map.empty(); }))
        change_placed(list_in(root, "Rails"), rails);
}

std::string place_key(const Tree& t) {
    const Tree& at = look(t, "Translate");
    std::string key;
    for (const char* axis : {"X", "Y", "Z"}) key += std::to_string((long long)std::ceil(real(look(at, axis))));
    for (auto& [k, v] : t.map) {
        std::string low = k;
        for (char& c : low) c = (char)tolower((unsigned char)c);
        if (low.find("name") != std::string::npos) return key + v.text;
    }
    return key;
}

template <class Key>
void change_list(Tree& list, const Tree& notes, Key key_of) {
    std::map<std::string, size_t> known;
    for (size_t i = 0; i < list.list.size(); i++) known.emplace(key_of(list.list[i]), i);
    std::set<size_t> gone;
    for (auto& [key, t] : notes.map) {
        const auto it = known.find(key);
        if (look(t, "remove").bits) {
            if (it != known.end()) gone.insert(it->second);
        } else if (it != known.end()) list.list[it->second] = t;
        else list.list.push_back(t);
    }
    size_t i = 0;
    std::erase_if(list.list, [&](const Tree&) { return gone.count(i++) != 0; });
}

void change_markers(Tree& root, const Tree& notes) {
    for (auto& [kind, items] : notes.map) change_list(list_in(root, kind.c_str()), items, place_key);
}

void change_entrances(Tree& root, const Tree& notes) {
    Tree& all = list_in(root, "StartPos");
    for (auto& [key, t] : notes.map) {
        const size_t cut = key.find("___");
        const std::string map = key.substr(0, cut), name = cut == std::string::npos ? "Entrance_1" : key.substr(cut + 3);
        const auto it = std::find_if(all.list.begin(), all.list.end(), [&](const Tree& o) { return look(o, "Map").text == map && look(o, "PosName").text == name; });
        if (it != all.list.end()) mix(*it, t);
        else if (look(t, "Map").type == Tree::Text) all.list.push_back(t);
    }
}

void change_areas(Tree& root, const Tree& notes) {
    for (auto& [key, t] : notes.map) {
        const uint32_t id = (uint32_t)strtoul(key.c_str(), nullptr, 10);
        const auto it = std::find_if(root.list.begin(), root.list.end(), [&](const Tree& a) { return look(a, "AreaNumber").bits == id; });
        if (it != root.list.end()) { mix(*it, t); continue; }
        root.list.push_back(t);
        root.list.back().map["AreaNumber"] = number(Tree::Int, id);
    }
    std::stable_sort(root.list.begin(), root.list.end(), [](const Tree& a, const Tree& b) { return look(a, "AreaNumber").bits < look(b, "AreaNumber").bits; });
}

void change_quests(Tree& root, const Tree& notes) {
    const auto find = [&](const std::string& name) { return std::find_if(root.list.begin(), root.list.end(), [&](const Tree& q) { return look(q, "Name").text == name; }); };
    for (const Tree& name : look(notes, "del").list)
        if (const auto it = find(name.text); it != root.list.end()) root.list.erase(it);
    for (auto& [name, q] : look(notes, "mod").map) {
        if (const auto it = find(name); it != root.list.end()) *it = q;
        else root.list.push_back(q);
    }
    for (Tree q : look(notes, "add").list) {
        const std::string before = look(q, "prev_quest").text;
        q.map.erase("prev_quest");
        if (const auto same = find(look(q, "Name").text); same != root.list.end()) { *same = q; continue; }
        const auto it = before == "--index_zero" ? root.list.begin() : find(before);
        root.list.insert(before != "--index_zero" && it != root.list.end() ? it + 1 : it, q);
    }
}

void change_flags(Bytes& d, const Tree& notes) {
    Archive a = read_archive(d);
    struct Part { TreeFile tree; std::string kind; bool changed = false; };
    for (auto& [group, wanted] : notes.map) {
        const Tree &add = look(wanted, "add"), &del = look(wanted, "del");
        if (add.map.empty() && del.list.empty()) continue;
        std::map<int, Part> parts;
        for (auto& f : a.files) {
            const size_t from = f.name.rfind('/') + 1, end = f.name.rfind('_');
            if (end == std::string::npos || end < from || f.name.substr(from, end - from) != group) continue;
            TreeFile t = read_tree(f.data);
            if (t.root.map.size() != 1) continue;
            std::string kind = t.root.map.begin()->first;
            parts.emplace(atoi(f.name.c_str() + end + 1), Part{std::move(t), kind});
        }
        if (parts.empty()) continue;
        std::set<std::string> gone, placed;
        for (const Tree& name : del.list) gone.insert(name.text);
        for (auto& [i, p] : parts) {
            auto& list = p.tree.root.map.begin()->second.list;
            p.changed = std::erase_if(list, [&](const Tree& t) { return gone.count(look(t, "DataName").text) != 0; }) != 0;
            for (Tree& t : list) {
                const auto it = add.map.find(look(t, "DataName").text);
                if (it == add.map.end()) continue;
                placed.insert(it->first);
                if (t == it->second) continue;
                t = it->second;
                p.changed = true;
            }
        }
        for (auto& [name, t] : add.map) {
            if (placed.count(name) || gone.count(name)) continue;
            Part* last = &parts.rbegin()->second;
            if (last->tree.root.map.begin()->second.list.size() >= kFlagsPerFile) {
                Part next{last->tree, last->kind};
                next.tree.root.map.begin()->second.list.clear();
                last = &parts.emplace(parts.rbegin()->first + 1, std::move(next)).first->second;
            }
            last->tree.root.map.begin()->second.list.push_back(t);
            last->changed = true;
        }
        for (auto& [i, p] : parts) {
            if (!p.changed) continue;
            const std::string name = "/" + group + "_" + std::to_string(i) + ".bgdata";
            Archive::File* f = a.find(name);
            if (!f) a.files.push_back({name, {}, 4}), f = &a.files.back();
            f->data = write_tree(p.tree);
        }
    }
    d = write_archive(a);
}

void change_saved(Bytes& d, const Tree& notes) {
    Archive a = read_archive(d);
    std::map<int, TreeFile> game, rest;
    for (auto& f : a.files) {
        const size_t at = f.name.rfind('_');
        if (at == std::string::npos) throw Unreadable{"its save list is laid out in another way"};
        TreeFile t = read_tree(f.data);
        const auto& list = look(t.root, "file_list").list;
        if (list.size() != 2) throw Unreadable{"its save list is laid out in another way"};
        const bool main = look(list[0], "file_name").text == "game_data.sav";
        (main ? game : rest).emplace(atoi(f.name.c_str() + at + 1), std::move(t));
    }
    if (game.empty()) throw Unreadable{"its save list is laid out in another way"};
    std::map<int32_t, Tree> all;
    for (auto& [i, t] : game)
        for (const Tree& e : t.root.map["file_list"].list[1].list) all.emplace((int32_t)look(e, "HashValue").bits, e);
    for (const Tree& id : look(notes, "del").list) all.erase((int32_t)id.bits);
    for (const Tree& e : look(notes, "add").list) all.insert_or_assign((int32_t)look(e, "HashValue").bits, e);
    TreeFile empty = game.begin()->second;
    empty.root.map["file_list"].list[1].list.clear();
    std::vector<TreeFile> out;
    for (auto& [id, e] : all) {
        if (out.empty() || out.back().root.map["file_list"].list[1].list.size() >= kSavedPerFile) out.push_back(empty);
        out.back().root.map["file_list"].list[1].list.push_back(std::move(e));
    }
    for (auto& [i, t] : rest) out.push_back(std::move(t));
    a.files.clear();
    for (size_t i = 0; i < out.size(); i++) {
        for (Tree& info : out[i].root.map["save_info"].list) info.map["directory_num"] = number(Tree::Int, (uint32_t)out.size());
        a.files.push_back({"/saveformat_" + std::to_string(i) + ".bgsvdata", write_tree(out[i]), 4});
    }
    d = write_archive(a);
}

struct Letters {
    Bytes d;
    void u8(uint32_t v) { d.push_back((uint8_t)v); }
    void u16(uint32_t v) { u8(v >> 8), u8(v); }
    void u32(uint32_t v) { u16(v >> 16), u16(v); }
    void text(const std::string& s) {
        for (size_t i = 0; i < s.size();) {
            const uint8_t c = (uint8_t)s[i];
            const int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            uint32_t v = more ? c & (0x3F >> more) : c;
            for (int k = 1; k <= more; k++) v = v << 6 | ((i + k < s.size() ? s[i + k] : 0) & 63);
            i += more + 1;
            if (v < 0x10000) u16(v);
            else u16(0xD800 + ((v - 0x10000) >> 10)), u16(0xDC00 + ((v - 0x10000) & 0x3FF));
        }
    }
    void measured(const std::string& s) {
        Letters l;
        l.text(s);
        u16((uint32_t)l.d.size());
        d.insert(d.end(), l.d.begin(), l.d.end());
    }
};

uint32_t whole(const Json& j) { return (uint32_t)strtoul(j.text.c_str(), nullptr, 10); }

int one_of(const std::string& want, std::initializer_list<const char*> names) {
    int i = 0;
    for (const char* n : names) {
        if (want == n) return i;
        i++;
    }
    return -1;
}

int button(const Json& icon) {
    static const std::map<std::string, int> known = {{"l_stick_forward", 0}, {"l_stick_back", 1}, {"l_stick_left", 2}, {"l_stick_right", 3},
        {"r_stick_vertical", 4}, {"r_stick_horizontal", 5}, {"d_pad_up", 6}, {"d_pad_down", 7}, {"d_pad_left", 8}, {"d_pad_right", 9}, {"y", 13},
        {"b", 17}, {"l", 20}, {"r", 21}, {"plus", 23}, {"minus", 24}, {"right_arrow", 25}, {"left_arrow", 26}, {"up_arrow", 27},
        {"l_stick_press", 33}, {"r_stick_press", 34}, {"gamepad", 36}, {"a", 10}, {"x", 12}, {"zl", 14}};
    if (icon.kind == Json::Number) return (int)whole(icon);
    if (icon.kind == Json::Map && !icon.list.empty()) return (int)whole(icon.list[0]);
    const auto it = known.find(icon.text);
    return it == known.end() ? -1 : it->second;
}

void put_code(Letters& out, const Json& c) {
    const std::string& kind = c["kind"].text;
    int group = -1, type = 0;
    Letters body;
    if (kind == "set_colour" || kind == "reset_colour") {
        const int colour = kind == "reset_colour" ? 0xFFFF : one_of(c["colour"].text, {"red", "light_green1", "blue", "grey", "light_green4", "orange", "light_grey"});
        if (colour < 0) return;
        group = 0, type = 3;
        body.u16((uint32_t)colour);
    } else if (kind == "font") {
        group = 0, type = 1;
        body.u16(c["font_kind"].text == "hylian" ? 0 : 0xFFFF);
    } else if (kind == "text_size") {
        group = 0, type = 2;
        body.u16(whole(c["percent"]));
    } else if (kind == "pause") {
        const Json& length = c["length"];
        if (length.kind == Json::Text) {
            group = 5, type = one_of(length.text, {"short", "long", "longer"});
            if (type < 0) return;
        } else {
            group = 1, type = 0;
            body.u32(whole(c["frames"]));
        }
    } else if (kind == "auto_advance") {
        group = 1, type = 3;
        body.u32(whole(c["frames"]));
    } else if (kind == "icon") {
        const int icon = button(c["icon"]);
        if (icon < 0) return;
        group = 1, type = 7;
        body.u8((uint32_t)icon), body.u8(0xCD);
    } else if (kind == "choice") {
        const auto& labels = c["choice_labels"].list;
        if (labels.size() < 2 || labels.size() > 4) return;
        group = 1, type = (int)labels.size() + 2;
        for (const Json& l : labels) body.u16(whole(l));
        body.u8(whole(c["selected_index"])), body.u8(whole(c["cancel_index"]));
    } else if (kind == "single_choice") {
        group = 1, type = 10;
        body.u16(whole(c["label"]));
        body.u8(1), body.u8(0xCD);
    } else if (kind == "variable") {
        group = 2, type = (int)whole(c["variable_kind"]);
        body.measured(c["name"].text);
        body.u16(0);
    } else if (kind == "sound" || kind == "sound2") {
        group = kind == "sound" ? 3 : 4, type = 1;
        for (const Json& b : c["unknown"].list) body.u8(whole(b));
    } else if (kind == "animation") {
        group = 4, type = 2;
        body.measured(c["name"].text);
    } else if (kind == "localisation") {
        type = one_of(c["localisation_kind"].text, {"gender", "plural"}) + 5;
        if (type < 5) return;
        group = 201;
        for (const Json& o : c["options"].list) body.measured(o.text);
        body.u16(0);
    } else return;
    out.u16(0x0E), out.u16((uint32_t)group), out.u16((uint32_t)type), out.u16((uint32_t)body.d.size());
    out.d.insert(out.d.end(), body.d.begin(), body.d.end());
}

Messages::Line line_of(const Json& entry) {
    Messages::Line line;
    Letters text, extra;
    for (const Json& part : entry["contents"].list) {
        if (part["text"].kind == Json::Text) text.text(part["text"].text);
        else put_code(text, part["control"]);
    }
    text.u16(0);
    extra.text(entry["attributes"].text);
    extra.u16(0);
    line.text = std::move(text.d);
    line.extra = std::move(extra.d);
    return line;
}

void change_messages(Bytes& d, const Json& lines, bool only_new) {
    Messages m;
    if (d.empty()) {
        m.head.assign(32, 0);
        memcpy(m.head.data(), "MsgStdBn\xFE\xFF\0\0\x01\x03", 14);
        m.extra = true;
        for (const Json& l : lines.list)
            if (l["attributes"].kind == Json::Text) m.extra_size = 4, m.extra_text = true;
    } else m = read_messages(d);
    for (size_t i = 0; i < lines.keys.size(); i++) {
        const std::string& name = lines.keys[i];
        Messages::Line line = line_of(lines.list[i]);
        const auto it = m.lines.find(name);
        if (it != m.lines.end() && only_new) continue;
        if (!m.extra_text) line.extra = it != m.lines.end() ? it->second.extra : Bytes();
        if (it == m.lines.end()) {
            if (!m.other.empty()) throw Unreadable{"its lines are laid out in another way"};
            m.order.push_back(name);
        }
        m.lines[name] = std::move(line);
    }
    d = write_messages(m);
}

void mix_params(Params::Group& now, const Params::Group& more) {
    for (auto& [k, o] : more.objects) {
        Params::Object* here = find_in(now.objects, k);
        if (!here) { now.objects.emplace_back(k, o); continue; }
        for (auto& [name, v] : o) set_value(*here, name, v);
    }
    for (auto& [k, g] : more.groups) {
        if (Params::Group* here = find_in(now.groups, k)) mix_params(*here, g);
        else now.groups.emplace_back(k, g);
    }
}

struct Listed { const char *list, *entry, *name; bool sorted; };
constexpr Listed kAnimLists[] = {{"ASDefines", "ASDefine_", "Name", true}, {"AddReses", "AddRes_", "Anim", false}};

template <class T, class F>
void join_listed(std::vector<Keyed<T>>& now, const std::vector<Keyed<T>>* base, const std::vector<Keyed<T>>& more, const char* entry, bool sorted, F name, std::function<void(T&, const T*, const T&)> change) {
    const auto look = [&](auto& in, const std::string& want) { return std::find_if(in.begin(), in.end(), [&](auto& p) { return name(p.second) == want; }); };
    for (auto& [k, v] : more) {
        const std::string want = name(v);
        if (want.empty()) continue;
        const T* before = nullptr;
        if (base)
            if (const auto it = look(*base, want); it != base->end()) before = &it->second;
        if (before && *before == v) continue;
        const auto here = look(now, want);
        if (here != now.end()) change(here->second, before, v);
        else now.emplace_back(0, v);
    }
    if (sorted) std::stable_sort(now.begin(), now.end(), [&](auto& a, auto& b) { return name(a.second) < name(b.second); });
    for (size_t i = 0; i < now.size(); i++) now[i].first = name_hash(entry + std::to_string(i));
}

void take_values(Params::Object& now, const Params::Object*, const Params::Object& more) {
    for (auto& [k, v] : more) set_value(now, k, v);
}

void join_reaction(Params::Group& now, const Params::Group* base, const Params::Group& more) {
    const uint32_t posts = name_hash("CFPosts"), excepts = name_hash("CFExcepts");
    if (const Params::Group* g = find_in(more.groups, posts)) {
        const Params::Group* old = base ? find_in(base->groups, posts) : nullptr;
        join_listed<Params::Object>(made_in(now.groups, posts).objects, old ? &old->objects : nullptr, g->objects, "CFPost_", false,
            [](const Params::Object& o) { return text_of(find_in(o, name_hash("Name"))); }, take_values);
    }
    if (const Params::Object* o = find_in(more.objects, excepts)) {
        Params::Object& mine = made_in(now.objects, excepts);
        for (auto& [k, v] : *o)
            if (std::none_of(mine.begin(), mine.end(), [&](auto& p) { return text_of(&p.second) == text_of(&v); })) mine.emplace_back(name_hash("Name_" + std::to_string(mine.size())), v);
    }
}

const char* const kShopFields[] = {"ItemSort", "ItemName", "ItemNum", "ItemAdjustPrice", "ItemLookGetFlg", "ItemAmount"};

void change_shop(Bytes& d, const Params::Group& notes) {
    Params p = read_params(d);
    Params::Object* header = find_in(p.root.objects, name_hash("Header"));
    if (!header) throw Unreadable{"its shop is laid out in another way"};
    const Params::Group none;
    const Params::Group* more = find_in(notes.groups, name_hash("Additions"));
    const Params::Group* less = find_in(notes.groups, name_hash("Removals"));
    if (!more) more = &none;
    if (!less) less = &none;
    std::set<uint32_t> tables;
    for (const Params::Group* g : {more, less})
        for (auto& [k, t] : g->groups) tables.insert(k);
    for (const uint32_t key : tables) {
        Params::Object* table = find_in(p.root.objects, key);
        if (!table) {
            const Params::Object* names = find_in(more->objects, name_hash("TableNames"));
            std::string name;
            if (names)
                for (auto& [k, v] : *names)
                    if (name_hash(text_of(&v)) == key) name = text_of(&v);
            if (name.empty() || !find_in(more->groups, key)) continue;
            const uint32_t count = int_of(find_in(*header, name_hash("TableNum"))) + 1;
            set_value(*header, name_hash("TableNum"), param_int(count));
            set_value(*header, row_key("Table", (int)count, 2), param_text(name, 8));
            p.root.objects.emplace_back(key, Params::Object{});
            table = &p.root.objects.back().second;
            header = find_in(p.root.objects, name_hash("Header"));
        }
        std::vector<std::map<std::string, Params::Value>> rows;
        const int count = (int)int_of(find_in(*table, name_hash("ColumnNum")));
        uint32_t next = 0;
        for (int i = 1; i <= count; i++) {
            auto& row = rows.emplace_back();
            for (const char* field : kShopFields)
                if (const Params::Value* v = find_in(*table, row_key(field, i, 3))) row[field] = *v;
            next = std::max(next, int_of(row.count("ItemSort") ? &row["ItemSort"] : nullptr) + 1);
        }
        const auto find = [&](uint32_t item) { return std::find_if(rows.begin(), rows.end(), [&](auto& r) { return r.count("ItemName") && name_hash(text_of(&r["ItemName"])) == item; }); };
        if (const Params::Group* g = find_in(less->groups, key))
            for (auto& [item, o] : g->objects)
                if (const auto it = find(item); it != rows.end()) rows.erase(it);
        if (const Params::Group* g = find_in(more->groups, key))
            for (auto& [item, o] : g->objects) {
                if (text_of(find_in(o, name_hash("ItemName"))).empty()) continue;
                auto it = find(item);
                if (it == rows.end()) {
                    rows.emplace_back()["ItemSort"] = param_int(next++);
                    it = rows.end() - 1;
                }
                for (const char* field : kShopFields)
                    if (const Params::Value* v = find_in(o, name_hash(field)); v && strcmp(field, "ItemSort")) (*it)[field] = *v;
            }
        table->clear();
        table->emplace_back(name_hash("ColumnNum"), param_int((uint32_t)rows.size()));
        for (size_t i = 0; i < rows.size(); i++)
            for (const char* field : kShopFields)
                if (const auto v = rows[i].find(field); v != rows[i].end()) table->emplace_back(row_key(field, (int)i + 1, 3), v->second);
    }
    d = write_params(p);
}

Tree flags_by_name(const Archive& a) {
    Tree out;
    out.type = Tree::Map;
    for (auto& f : a.files) {
        const size_t from = f.name.rfind('/') + 1, end = f.name.rfind('_');
        if (end == std::string::npos || end < from) continue;
        const Tree t = read_tree(f.data).root;
        if (t.map.size() != 1) continue;
        Tree& group = out.map[f.name.substr(from, end - from)];
        group.type = Tree::Map;
        for (const Tree& e : t.map.begin()->second.list) group.map.emplace(look(e, "DataName").text, e);
    }
    return out;
}

std::map<std::string, std::string> flag_kinds(const Archive& a) {
    std::map<std::string, std::string> out;
    for (auto& f : a.files) {
        const size_t from = f.name.rfind('/') + 1, end = f.name.rfind('_');
        if (end == std::string::npos || end < from) continue;
        const Tree t = read_tree(f.data).root;
        if (t.map.size() == 1) out.emplace(f.name.substr(from, end - from), t.map.begin()->first);
    }
    return out;
}

Tree saved_by_id(const Archive& a) {
    Tree out;
    out.type = Tree::Map;
    for (auto& f : a.files) {
        const Tree t = read_tree(f.data).root;
        const auto& list = look(t, "file_list").list;
        if (list.size() != 2 || look(list[0], "file_name").text != "game_data.sav") continue;
        for (const Tree& e : list[1].list) out.map.emplace(std::to_string(look(e, "HashValue").bits), e);
    }
    return out;
}

void change_drops(Bytes& d, const Json& tables) {
    Params p = read_params(d);
    p.root.objects.clear();
    Params::Object header;
    header.emplace_back(name_hash("TableNum"), param_int((uint32_t)tables.keys.size()));
    for (size_t i = 0; i < tables.keys.size(); i++) header.emplace_back(row_key("Table", (int)i + 1, 2), param_text(tables.keys[i], 8));
    p.root.objects.emplace_back(name_hash("Header"), header);
    for (size_t i = 0; i < tables.keys.size(); i++) {
        const Json &t = tables.list[i], &items = t["items"];
        Params::Object o;
        o.emplace_back(name_hash("RepeatNumMin"), param_int(whole(t["repeat_num_min"])));
        o.emplace_back(name_hash("RepeatNumMax"), param_int(whole(t["repeat_num_max"])));
        o.emplace_back(name_hash("ApproachType"), param_int(whole(t["approach_type"])));
        o.emplace_back(name_hash("OccurrenceSpeedType"), param_int(whole(t["occurrence_speed_type"])));
        o.emplace_back(name_hash("ColumnNum"), param_int((uint32_t)items.keys.size()));
        for (size_t k = 0; k < items.keys.size(); k++) {
            o.emplace_back(row_key("ItemName", (int)k + 1, 2), param_text(items.keys[k], 8));
            o.emplace_back(row_key("ItemProbability", (int)k + 1, 2), param_float(strtof(items.list[k].text.c_str(), nullptr)));
        }
        p.root.objects.emplace_back(name_hash(tables.keys[i]), o);
    }
    d = write_params(p);
}

struct Reader {
    const NotesGame& game;
    ModNotes out;
    int mod = 0;

    void edit(const std::string& path, std::function<void(Bytes&)> change, bool creates = false, bool optional = false) {
        const size_t cut = path.find("//");
        out.files[path.substr(0, cut)].push_back({mod, cut == std::string::npos ? "" : path.substr(cut + 2), std::move(change), creates, optional});
    }

    template <class F>
    void tree(const std::string& path, F change, bool optional = false) { edit(path, on_tree(change), false, optional); }

    void yaml(const std::string& name, const Tree& t) {
        const std::string boot = "content/Pack/Bootup.pack//", aoc = "aoc/0010/";
        if (name == "actorinfo") tree("content/Actor/ActorInfo.product.sbyml", [t](Tree& r) { change_actors(r, t); });
        else if (name == "gamedata") edit(boot + "GameData/gamedata.ssarc", [t](Bytes& d) { change_flags(d, t); });
        else if (name == "savedata") edit(boot + "GameData/savedataformat.ssarc", [t](Bytes& d) { change_saved(d, t); });
        else if (name == "eventinfo") tree(boot + "Event/EventInfo.product.sbyml", [t](Tree& r) { for (auto& [k, v] : t.map) r.map[k] = v; });
        else if (name == "residents") tree(boot + "Actor/ResidentActors.byml", [t](Tree& r) { change_list(r, t, [](const Tree& a) { return look(a, "name").text; }); });
        else if (name == "areadata") tree(boot + "Ecosystem/AreaData.sbyml", [t](Tree& r) { change_areas(r, t); });
        else if (name == "effects") tree(boot + "Ecosystem/StatusEffectList.sbyml", [t](Tree& r) { if (!r.list.empty()) mix(r.list[0], t.type == Tree::List && !t.list.empty() ? t.list[0] : t); });
        else if (name == "quests") tree("content/Pack/TitleBG.pack//Quest/QuestProduct.sbquestpack", [t](Tree& r) { change_quests(r, t); });
        else if (name == "mainstatic") tree((game.dlc ? aoc : boot) + "Map/MainField/Static.smubin", [t](Tree& r) { change_markers(r, t); });
        else if (name == "dstatic") tree((game.dlc ? aoc : boot) + "Map/CDungeon/Static.smubin", [t](Tree& r) { change_entrances(r, t); });
        else if (name == "map")
            for (auto& [unit, part] : t.map) {
                const std::string file = "Map/MainField/" + unit.substr(0, unit.find('_')) + "/" + unit + ".smubin";
                const auto change = [part = part](Tree& r) { change_map(r, part); };
                const bool fixed = unit.ends_with("_Static");
                if (!game.dlc) tree((fixed ? "content/Pack/TitleBG.pack//" : "content/") + file, change);
                else {
                    tree(aoc + file, change);
                    if (fixed) tree(aoc + "Pack/AocMainField.pack//" + file, change, true);
                }
            }
    }

    void texts(const Json& all) {
        for (const std::string& mine : game.languages) {
            const auto pick = [&](const std::string& ending) {
                for (size_t i = 0; i < all.keys.size(); i++)
                    if (all.keys[i].size() == 4 && all.keys[i].ends_with(ending)) return (int)i;
                return -1;
            };
            int from = -1;
            for (size_t i = 0; i < all.keys.size(); i++)
                if (all.keys[i] == mine) from = (int)i;
            if (from < 0) from = pick(mine.substr(2));
            if (from < 0) from = pick("en");
            if (from < 0 && !all.keys.empty()) from = 0;
            if (from < 0) return;
            const bool foreign = !all.keys[from].ends_with(mine.substr(2));
            const Json& files = all.list[from];
            for (size_t i = 0; i < files.keys.size(); i++) {
                std::string file = files.keys[i];
                if (file.ends_with(".msyt")) file.replace(file.size() - 4, 4, "msbt");
                edit("content/Pack/Bootup_" + mine + ".pack//Message/Msg_" + mine + ".product.ssarc//" + file,
                    [lines = files.list[i], foreign](Bytes& d) { change_messages(d, lines, foreign); }, true);
            }
        }
    }

    void params(const fs::path& file, const std::string& kind) {
        const std::string raw = read_text(file);
        const Params p = read_params(Bytes(raw.begin(), raw.end()));
        for (auto& [name, table] : p.root.objects)
            for (auto& [k, v] : table) {
                const std::string path = text_of(&v);
                const Params::Group* g = find_in(p.root.groups, name_hash(path));
                if (!g || path.find('/') == std::string::npos) continue;
                if (kind == "shop") edit(path, [g = *g](Bytes& d) { change_shop(d, g); });
                else if (kind == "aslist") edit(path, [g = *g](Bytes& d) {
                    Params now = read_params(d);
                    Params::Group other = g;
                    join_animations(now.root, nullptr, other);
                    mix_params(now.root, other);
                    d = write_params(now);
                });
                else edit(path, [g = *g](Bytes& d) {
                    Params now = read_params(d);
                    mix_params(now.root, g);
                    d = write_params(now);
                });
            }
    }

    void folder(const NotesFrom& from) {
        mod = from.mod;
        std::error_code ec;
        std::vector<fs::path> files;
        for (auto& e : fs::directory_iterator(from.folder, ec))
            if (e.is_regular_file(ec)) files.push_back(e.path());
        std::sort(files.begin(), files.end());
        for (auto& file : files) {
            const std::string name = u8s(file.stem()), kind = u8s(file.extension());
            try {
                if (kind == ".yml") yaml(name, Yaml::read(read_text(file)));
                else if (kind == ".aamp" && (name == "shop" || name == "deepmerge" || name == "aslist")) params(file, name);
                else if (kind == ".json") {
                    const Json all = Json::read(read_text(file));
                    if (name == "texts") texts(all);
                    else if (name == "rstb")
                        for (size_t i = 0; i < all.keys.size(); i++) out.sizes.emplace_back(all.keys[i], whole(all.list[i]));
                    else if (name == "drops")
                        for (size_t i = 0; i < all.keys.size(); i++)
                            edit((all.keys[i].starts_with("content/") || all.keys[i].starts_with("aoc/") ? "" : "content/") + all.keys[i], [t = all.list[i]](Bytes& d) { change_drops(d, t); });
                }
            } catch (Unreadable& e) {
                logf("mods: %s: %s", u8s(file).c_str(), e.why);
            }
        }
    }
};
}

void join_animations(Params::Group& now, const Params::Group* base, Params::Group& more) {
    const auto take = [&](const char* list) {
        const uint32_t key = name_hash(list);
        Params::Group found;
        if (Params::Group* g = find_in(more.groups, key)) found = std::move(*g);
        std::erase_if(more.groups, [&](auto& p) { return p.first == key; });
        return found;
    };
    const auto old = [&](const char* list) { return base ? find_in(base->groups, name_hash(list)) : nullptr; };
    for (const Listed& l : kAnimLists) {
        const Params::Group mine = take(l.list), *before = old(l.list);
        if (mine.objects.empty()) continue;
        join_listed<Params::Object>(made_in(now.groups, name_hash(l.list)).objects, before ? &before->objects : nullptr, mine.objects, l.entry, l.sorted,
            [&](const Params::Object& o) { return text_of(find_in(o, name_hash(l.name))); }, take_values);
    }
    const Params::Group mine = take("CFDefines"), *before = old("CFDefines");
    if (mine.groups.empty()) return;
    join_listed<Params::Group>(made_in(now.groups, name_hash("CFDefines")).groups, before ? &before->groups : nullptr, mine.groups, "CFDefine_", true,
        [](const Params::Group& g) {
            const Params::Object* pre = find_in(g.objects, name_hash("CFPre"));
            return pre ? text_of(find_in(*pre, name_hash("Name"))) : "";
        }, join_reaction);
}

void join_flags(Bytes& now, const Bytes& base, const Bytes& mod) {
    const Archive old = read_archive(base), theirs = read_archive(mod);
    const Tree was = flags_by_name(old), has = flags_by_name(theirs);
    const std::map<std::string, std::string> old_kinds = flag_kinds(old), kinds = flag_kinds(theirs);
    Tree notes;
    notes.type = Tree::Map;
    for (auto& [group, flags] : has.map) {
        std::vector<std::string> homes;
        for (auto& [g, kind] : old_kinds)
            if (kind == kinds.at(group)) homes.insert(g == group ? homes.begin() : homes.end(), g);
        if (homes.empty()) continue;
        for (auto& [name, e] : flags.map) {
            const auto home = std::find_if(homes.begin(), homes.end(), [&, n = name](const std::string& g) { return was.map.at(g).map.count(n) != 0; });
            const std::string& to = home == homes.end() ? homes.front() : *home;
            if (!(look(was.map.at(to), name) == e)) notes.map[to].map["add"].map.emplace(name, e);
        }
    }
    change_flags(now, notes);
}

void join_saved(Bytes& now, const Bytes& base, const Bytes& mod) {
    const Tree was = saved_by_id(read_archive(base)), has = saved_by_id(read_archive(mod));
    Tree notes;
    notes.type = Tree::Map;
    for (auto& [id, e] : has.map)
        if (!was.map.count(id)) notes.map["add"].list.push_back(e);
    if (notes.map.count("add")) change_saved(now, notes);
}

ModNotes read_mod_notes(const std::vector<NotesFrom>& from, const NotesGame& game) {
    Reader r{game};
    for (auto& f : from) r.folder(f);
    return std::move(r.out);
}

Bytes apply_notes(const Bytes& whole, const std::vector<NoteEdit>& edits, std::string& why) {
    Bytes plain = unpack(whole);
    std::vector<std::pair<std::string, std::vector<NoteEdit>>> deeper;
    const Bytes before = plain;
    const auto failed = [&](const std::string& at, const char* text) { why += (why.empty() ? "" : "; ") + (at.empty() ? "" : at + ": ") + text; };
    for (const NoteEdit& e : edits) {
        if (e.inside.empty()) {
            try { e.change(plain); } catch (Unreadable& u) { failed("", u.why); }
            continue;
        }
        const size_t cut = e.inside.find("//");
        const std::string name = e.inside.substr(0, cut);
        NoteEdit rest = e;
        rest.inside = cut == std::string::npos ? "" : e.inside.substr(cut + 2);
        auto it = std::find_if(deeper.begin(), deeper.end(), [&](auto& d) { return d.first == name; });
        if (it == deeper.end()) deeper.push_back({name, {}}), it = deeper.end() - 1;
        it->second.push_back(std::move(rest));
    }
    if (!deeper.empty()) {
        Archive a = read_archive(plain);
        for (auto& [name, list] : deeper) {
            Archive::File* f = a.find(name);
            if (!f) f = a.find("/" + name);
            if (!f) {
                const bool creates = std::any_of(list.begin(), list.end(), [](const NoteEdit& e) { return e.creates && e.inside.empty(); });
                if (!creates) {
                    if (!std::all_of(list.begin(), list.end(), [](const NoteEdit& e) { return e.optional; })) failed(name, "it is not there");
                    continue;
                }
                a.files.push_back({name, {}, 4});
                f = &a.files.back();
            }
            std::string inner;
            try { f->data = apply_notes(f->data, list, inner); } catch (Unreadable& u) { inner = u.why; }
            if (!inner.empty()) failed(name, inner.c_str());
        }
        std::erase_if(a.files, [](const Archive::File& f) { return f.data.empty() && f.name.ends_with(".msbt"); });
        plain = write_archive(a);
    }
    if (plain == before) return whole;
    return starts_with(whole, "Yaz0") ? pack(plain) : std::move(plain);
}

std::string notes_left_out(const fs::path& folder) {
    static const std::set<std::string> done = {"actorinfo.yml", "gamedata.yml", "savedata.yml", "eventinfo.yml", "residents.yml", "areadata.yml", "effects.yml", "quests.yml",
        "mainstatic.yml", "dstatic.yml", "map.yml", "shop.aamp", "deepmerge.aamp", "aslist.aamp", "texts.json", "rstb.json", "drops.json", "packs.json"};
    std::string left;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(folder, ec)) {
        const std::string name = u8s(e.path().filename());
        if (!e.is_regular_file(ec) || done.count(name) || e.file_size(ec) < 5 || name == "rstb.log" || name == "packs.log") continue;
        left += (left.empty() ? "" : ", ") + name;
    }
    return left;
}

void put_flags(Bytes& d, const Tree& notes) { change_flags(d, notes); }
void put_saved(Bytes& d, const Tree& notes) { change_saved(d, notes); }
void put_messages(Bytes& d, const Json& lines, bool only_new) { change_messages(d, lines, only_new); }
