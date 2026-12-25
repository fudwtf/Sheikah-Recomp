#pragma once
#include "formats.h"

#include <cstdio>
#include <cstring>

namespace formats {
inline Tree number(uint8_t type, uint32_t v) {
    Tree t;
    t.type = type;
    t.bits = v;
    return t;
}

inline Tree words(const std::string& s) {
    Tree t;
    t.type = Tree::Text;
    t.text = s;
    return t;
}

inline const Tree& look(const Tree& t, const std::string& key) {
    static const Tree none;
    const auto it = t.map.find(key);
    return it == t.map.end() ? none : it->second;
}

inline float real(const Tree& t) {
    if (t.type != Tree::Float) return (float)(int32_t)t.bits;
    const uint32_t bits = (uint32_t)t.bits;
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

inline Tree& list_in(Tree& root, const char* key) {
    Tree& t = root.map[key];
    if (t.type != Tree::List) t = Tree{Tree::List};
    return t;
}

template <class T>
T* find_in(std::vector<Keyed<T>>& all, uint32_t key) {
    for (auto& [k, v] : all)
        if (k == key) return &v;
    return nullptr;
}
template <class T>
const T* find_in(const std::vector<Keyed<T>>& all, uint32_t key) { return find_in(const_cast<std::vector<Keyed<T>>&>(all), key); }

inline std::string text_of(const Params::Value* v) { return v ? std::string((const char*)v->data.data(), v->data.empty() ? 0 : v->data.size() - 1) : ""; }

inline void set_value(Params::Object& o, uint32_t key, const Params::Value& v) {
    if (Params::Value* now = find_in(o, key)) *now = v;
    else o.emplace_back(key, v);
}

inline Params::Value param_int(uint32_t v) { return {2, {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)}}; }
inline Params::Value param_float(float f) {
    uint32_t v;
    memcpy(&v, &f, 4);
    Params::Value p = param_int(v);
    p.type = 1;
    return p;
}
inline Params::Value param_text(const std::string& s, uint8_t type) {
    Params::Value p{type, Bytes(s.begin(), s.end())};
    p.data.push_back(0);
    return p;
}
inline uint32_t int_of(const Params::Value* v) { return v && v->data.size() >= 4 ? v->data[0] | v->data[1] << 8 | v->data[2] << 16 | (uint32_t)v->data[3] << 24 : 0; }

inline uint32_t row_key(const char* field, int row, int digits) {
    char b[48];
    snprintf(b, sizeof b, "%s%0*d", field, digits, row);
    return name_hash(b);
}

template <class T>
T& made_in(std::vector<Keyed<T>>& all, uint32_t key) {
    if (T* t = find_in(all, key)) return *t;
    all.emplace_back(key, T{});
    return all.back().second;
}
}
