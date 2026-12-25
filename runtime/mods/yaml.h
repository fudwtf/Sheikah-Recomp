#pragma once
#include "formats.h"

#include <cstdlib>
#include <cstring>

struct Yaml {
    static formats::Tree read(std::string_view in) {
        Yaml y{in};
        if (in.substr(0, 3) == "\xEF\xBB\xBF") y.at = 3;
        y.blank();
        if (in.substr(y.at, 3) == "---") y.line(), y.blank();
        if (y.at >= in.size()) return {};
        const formats::Tree t = y.node(0);
        y.blank();
        if (y.at < in.size() && in.substr(y.at, 3) != "...") y.bad();
        return t;
    }

  private:
    using Tree = formats::Tree;
    std::string_view in;
    size_t at = 0;
    explicit Yaml(std::string_view text) : in(text) {}

    [[noreturn]] void bad() const { throw formats::Unreadable{"its notes are damaged"}; }
    char now(size_t more = 0) const { return at + more < in.size() ? in[at + more] : '\n'; }
    static bool gap(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }
    void line() { while (at < in.size() && in[at] != '\n') at++; }
    void spaces() { while (at < in.size() && (in[at] == ' ' || in[at] == '\t')) at++; }
    size_t column() const { const size_t n = at ? in.rfind('\n', at - 1) : std::string_view::npos; return n == std::string_view::npos ? at : at - n - 1; }
    void blank() {
        for (;; at++) {
            while (at < in.size() && gap(in[at])) at++;
            if (now() != '#' || at >= in.size()) return;
            line();
        }
    }
    bool dash() const { return now() == '-' && gap(now(1)); }
    bool ends() { spaces(); return at >= in.size() || in[at] == '\n' || in[at] == '\r' || in[at] == '#'; }

    static void put(std::string& out, uint32_t c) {
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) out += (char)(0xC0 | c >> 6), out += (char)(0x80 | (c & 63));
        else if (c < 0x10000) out += (char)(0xE0 | c >> 12), out += (char)(0x80 | (c >> 6 & 63)), out += (char)(0x80 | (c & 63));
        else out += (char)(0xF0 | c >> 18), out += (char)(0x80 | (c >> 12 & 63)), out += (char)(0x80 | (c >> 6 & 63)), out += (char)(0x80 | (c & 63));
    }

    std::string quoted() {
        const char mark = in[at++];
        std::string out;
        for (;; ) {
            if (at >= in.size()) bad();
            const char c = in[at++];
            if (c == mark) {
                if (mark == '\'' && now() == '\'' && at < in.size()) { out += '\'', at++; continue; }
                return out;
            }
            if (c == '\n' || c == '\r') {
                while (!out.empty() && out.back() == ' ') out.pop_back();
                int breaks = c == '\n';
                for (; at < in.size() && gap(in[at]); at++) breaks += in[at] == '\n';
                if (breaks < 2) out += ' ';
                else out.append((size_t)breaks - 1, '\n');
                continue;
            }
            if (c != '\\' || mark == '\'') { out += c; continue; }
            const char e = now();
            at++;
            const auto hex = [&](int n) {
                put(out, (uint32_t)strtoul(std::string(in.substr(std::min(at, in.size()), n)).c_str(), nullptr, 16));
                at += n;
            };
            switch (e) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case '0': out += '\0'; break;
            case 'e': out += '\x1b'; break;
            case 'N': put(out, 0x85); break;
            case '_': put(out, 0xA0); break;
            case 'x': hex(2); break;
            case 'u': hex(4); break;
            case 'U': hex(8); break;
            case '\n': while (at < in.size() && gap(in[at])) at++; break;
            default: out += e;
            }
        }
    }

    std::string plain(bool flow) {
        const size_t from = at;
        for (; at < in.size() && in[at] != '\n' && in[at] != '\r'; at++) {
            if (in[at] == ':' && (gap(now(1)) || (flow && strchr(",]}", now(1))))) break;
            if (flow && strchr(",[]{}", in[at])) break;
            if (in[at] == '#' && at > from && gap(in[at - 1])) break;
        }
        size_t to = at;
        while (to > from && gap(in[to - 1])) to--;
        return std::string(in.substr(from, to - from));
    }

    bool key_here() {
        const size_t from = at;
        if (now() == '"' || now() == '\'') quoted();
        else if (now() == '{' || now() == '[' || now() == '!') return false;
        else plain(false);
        spaces();
        const bool yes = now() == ':' && at < in.size() && gap(now(1));
        at = from;
        return yes;
    }

    static Tree number(uint8_t type, uint64_t bits) {
        Tree t;
        t.type = type;
        t.bits = bits;
        return t;
    }

    static Tree real(const std::string& s, bool twice) {
        std::string v = s;
        const size_t dot = v.find('.');
        if (dot != std::string::npos && dot + 1 < v.size() && isalpha((unsigned char)v[dot + 1])) v.erase(dot, 1);
        const double d = strtod(v.c_str(), nullptr);
        const float f = strtof(v.c_str(), nullptr);
        uint64_t wide;
        uint32_t narrow;
        memcpy(&wide, &d, 8);
        memcpy(&narrow, &f, 4);
        return twice ? number(Tree::Double, wide) : number(Tree::Float, narrow);
    }

    Tree scalar(const std::string& s, const std::string& tag) const {
        const char* end = s.c_str() + s.size();
        char* stop = nullptr;
        if (tag == "!u" || tag == "!ul") return number(tag == "!u" ? Tree::Uint : Tree::Ulong, strtoull(s.c_str(), nullptr, 0));
        if (tag == "!l") return number(Tree::Long, (uint64_t)strtoll(s.c_str(), nullptr, 0));
        if (tag == "!f64") return real(s, true);
        if (s == "true" || s == "false") return number(Tree::Bool, s == "true");
        if (s.empty() || s == "null" || s == "~") return {};
        if (isdigit((unsigned char)s[0]) || (strchr("+-.", s[0]) && s.size() > 1)) {
            const long long whole = strtoll(s.c_str(), &stop, s.find("0x") != std::string::npos ? 16 : 10);
            if (stop == end) return number(Tree::Int, (uint32_t)whole);
            const size_t sign = s[0] == '-' || s[0] == '+';
            if (s.compare(sign, 4, ".inf") == 0 || s == ".nan") return real(s, false);
            strtod(s.c_str(), &stop);
            if (stop == end) return real(s, false);
        }
        return words(s);
    }

    static Tree words(std::string s) {
        Tree t;
        t.type = Tree::Text;
        t.text = std::move(s);
        return t;
    }

    std::string label() {
        std::string out;
        while (now() == '!' && at < in.size()) {
            out.clear();
            while (at < in.size() && !gap(in[at]) && in[at] != ',') out += in[at++];
            spaces();
        }
        return out;
    }

    Tree flow(int depth) {
        if (depth > 64) bad();
        blank();
        const std::string tag = label();
        if (now() == '"' || now() == '\'') return words(quoted());
        if (now() != '{' && now() != '[') return scalar(plain(true), tag);
        const bool map = in[at++] == '{';
        Tree t;
        t.type = map ? Tree::Map : Tree::List;
        for (;;) {
            blank();
            if (at >= in.size()) bad();
            if (in[at] == (map ? '}' : ']')) { at++; return t; }
            if (in[at] == ',') { at++; continue; }
            const size_t before = at;
            if (map) {
                std::string key = now() == '"' || now() == '\'' ? quoted() : plain(true);
                blank();
                if (now() == ':') at++;
                t.map[std::move(key)] = flow(depth + 1);
            } else t.list.push_back(flow(depth + 1));
            if (at == before) bad();
        }
    }

    Tree after(size_t home, int depth, bool in_map) {
        spaces();
        const std::string tag = label();
        if (!ends()) {
            if (!in_map && (dash() || key_here())) return node(depth);
            Tree t;
            if (now() == '{' || now() == '[') t = flow(depth);
            else if (now() == '"' || now() == '\'') t = words(quoted());
            else t = scalar(plain(false), tag);
            if (!ends()) bad();
            return t;
        }
        blank();
        if (at >= in.size()) return {};
        const size_t here = column();
        if (here > home || (in_map && here == home && dash())) return node(depth);
        return {};
    }

    Tree node(int depth) {
        if (depth > 64) bad();
        const size_t home = column();
        Tree t;
        if (dash()) {
            t.type = Tree::List;
            while (at < in.size() && column() == home && dash()) {
                at++;
                t.list.push_back(after(home, depth + 1, false));
                blank();
            }
            return t;
        }
        if (!key_here()) return after(home, depth, true);
        t.type = Tree::Map;
        while (at < in.size() && column() == home && !dash() && key_here()) {
            std::string key = now() == '"' || now() == '\'' ? quoted() : plain(false);
            spaces();
            at++;
            t.map[std::move(key)] = after(home, depth + 1, true);
            blank();
        }
        return t;
    }
};
