#pragma once
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct Json {
    enum Kind { Null, Bool, Number, Text, List, Map } kind = Null;
    std::string text;
    std::vector<Json> list;
    std::vector<std::string> keys;

    const Json& operator[](std::string_view key) const {
        static const Json none;
        for (size_t i = 0; i < keys.size(); i++)
            if (keys[i] == key) return list[i];
        return none;
    }
    bool yes() const { return kind == Bool && text == "true"; }

    static Json read(std::string_view in) {
        size_t at = 0;
        if (in.substr(0, 3) == "\xEF\xBB\xBF") at = 3;
        return value(in, at, 0);
    }

  private:
    static void blank(std::string_view in, size_t& at) { while (at < in.size() && (in[at] == ' ' || in[at] == '\t' || in[at] == '\n' || in[at] == '\r')) at++; }
    static void put(std::string& out, uint32_t c) {
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) out += (char)(0xC0 | c >> 6), out += (char)(0x80 | (c & 63));
        else if (c < 0x10000) out += (char)(0xE0 | c >> 12), out += (char)(0x80 | (c >> 6 & 63)), out += (char)(0x80 | (c & 63));
        else out += (char)(0xF0 | c >> 18), out += (char)(0x80 | (c >> 12 & 63)), out += (char)(0x80 | (c >> 6 & 63)), out += (char)(0x80 | (c & 63));
    }
    static uint32_t hex(std::string_view in, size_t& at) {
        const uint32_t v = (uint32_t)strtoul(std::string(in.substr(at, 4)).c_str(), nullptr, 16);
        at += 4;
        return v;
    }
    static std::string words(std::string_view in, size_t& at) {
        std::string out;
        for (at++; at < in.size() && in[at] != '"';) {
            if (in[at] != '\\') { out += in[at++]; continue; }
            if (++at >= in.size()) break;
            const char c = in[at++];
            if (c == 'u') {
                uint32_t v = hex(in, at);
                if (v >= 0xD800 && v < 0xDC00 && in.substr(at, 2) == "\\u") {
                    at += 2;
                    v = 0x10000 + ((v - 0xD800) << 10) + (hex(in, at) - 0xDC00);
                }
                put(out, v);
            } else out += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' || c == 'f' ? ' ' : c;
        }
        at++;
        return out;
    }
    static Json value(std::string_view in, size_t& at, int depth) {
        Json j;
        blank(in, at);
        if (at >= in.size() || depth > 64) return j;
        const char open = in[at];
        if (open == '"') {
            j.kind = Text;
            j.text = words(in, at);
        } else if (open == '{' || open == '[') {
            j.kind = open == '{' ? Map : List;
            for (at++; blank(in, at), at < in.size() && in[at] != '}' && in[at] != ']';) {
                const size_t before = at;
                if (in[at] == ',') { at++; continue; }
                if (j.kind == List) j.list.push_back(value(in, at, depth + 1));
                else {
                    if (in[at] != '"') break;
                    std::string key = words(in, at);
                    blank(in, at);
                    if (at < in.size() && in[at] == ':') at++;
                    j.keys.push_back(std::move(key));
                    j.list.push_back(value(in, at, depth + 1));
                }
                if (at == before) break;
            }
            at++;
        } else {
            while (at < in.size() && std::string_view(",]} \t\r\n").find(in[at]) == std::string_view::npos) j.text += in[at++];
            j.kind = j.text == "true" || j.text == "false" ? Bool : j.text == "null" ? Null : Number;
        }
        return j;
    }
};
