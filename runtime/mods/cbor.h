#pragma once
#include "formats.h"

#include <cstring>

struct Cbor {
    enum Kind : uint8_t { None, Bool, Whole, Real, Text, Raw, List, Map } kind = None;
    int64_t whole = 0;
    double real = 0;
    std::string text;
    std::vector<Cbor> list;
    std::vector<Cbor> keys;

    static const Cbor& nothing() { static const Cbor none; return none; }
    explicit operator bool() const { return kind != None; }
    const Cbor& operator[](std::string_view key) const {
        if (kind == Map)
            for (size_t i = 0; i < keys.size(); i++)
                if (keys[i].kind == Text && keys[i].text == key) return list[i];
        return nothing();
    }
    const Cbor& operator[](size_t i) const { return i < list.size() ? list[i] : nothing(); }
    bool yes() const { return kind == Bool && whole; }
    std::string name() const { return kind == Text ? text : kind == Whole ? std::to_string(whole) : ""; }
    float number() const { return kind == Real ? (float)real : (float)whole; }

    static Cbor read(const formats::Bytes& d) {
        size_t at = 0;
        Cbor v = Reader{d.data(), d.size()}.item(at, 0);
        if (at != d.size()) throw formats::Unreadable{"it is damaged"};
        return v;
    }

  private:
    struct Reader {
        const uint8_t* d;
        size_t size;

        uint64_t count(size_t& at, int bits) const {
            if (bits < 24) return bits;
            const size_t n = bits < 28 ? 1u << (bits - 24) : 0;
            if (!n || at + n > size) throw formats::Unreadable{"it is damaged"};
            uint64_t v = 0;
            for (size_t i = 0; i < n; i++) v = v << 8 | d[at++];
            return v;
        }

        bool small(size_t& at, uint64_t n, bool open, std::string& out) const {
            size_t p = at;
            std::string got;
            for (uint64_t i = 0; open || i < n; i++) {
                if (p >= size) return false;
                const uint8_t head = d[p++];
                if (open && head == 0xFF) break;
                if (head < 24) got += (char)head;
                else if (head == 24 && p < size) got += (char)d[p++];
                else return false;
            }
            at = p;
            out = std::move(got);
            return true;
        }

        Cbor item(size_t& at, int depth) const {
            if (at >= size || depth > 200) throw formats::Unreadable{"it is damaged"};
            const uint8_t head = d[at++];
            const int type = head >> 5, bits = head & 31;
            const bool open = bits == 31;
            Cbor v;
            if (type == 7) {
                if (bits == 20 || bits == 21) v.kind = Bool, v.whole = bits == 21;
                else if (bits == 26 || bits == 27) {
                    const uint64_t raw = count(at, bits);
                    v.kind = Real;
                    if (bits == 27) memcpy(&v.real, &raw, 8);
                    else {
                        const uint32_t narrow = (uint32_t)raw;
                        float f;
                        memcpy(&f, &narrow, 4);
                        v.real = f;
                    }
                } else if (bits != 22 && bits != 23) throw formats::Unreadable{"it is damaged"};
                return v;
            }
            const uint64_t n = open ? 0 : count(at, bits);
            const auto closed = [&] {
                if (!open || at >= size || d[at] != 0xFF) return false;
                at++;
                return true;
            };
            switch (type) {
            case 0: v.kind = Whole, v.whole = (int64_t)n; break;
            case 1: v.kind = Whole, v.whole = -1 - (int64_t)n; break;
            case 2: case 3:
                if (open || n > size - at) throw formats::Unreadable{"it is damaged"};
                v.kind = type == 2 ? Raw : Text;
                v.text.assign((const char*)d + at, (size_t)n);
                at += (size_t)n;
                break;
            case 4:
                if ((open || n >= 64) && small(at, n, open, v.text) && v.text.size() >= 64) { v.kind = Raw; break; }
                v.kind = List;
                if (!v.text.empty()) {
                    for (const char c : v.text) {
                        Cbor e;
                        e.kind = Whole, e.whole = (uint8_t)c;
                        v.list.push_back(std::move(e));
                    }
                    v.text.clear();
                    break;
                }
                for (uint64_t i = 0; open ? !closed() : i < n; i++) v.list.push_back(item(at, depth + 1));
                break;
            case 5:
                v.kind = Map;
                for (uint64_t i = 0; open ? !closed() : i < n; i++) {
                    v.keys.push_back(item(at, depth + 1));
                    v.list.push_back(item(at, depth + 1));
                }
                break;
            default: throw formats::Unreadable{"it is damaged"};
            }
            return v;
        }
    };
};
