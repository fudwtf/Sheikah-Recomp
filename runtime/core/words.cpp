#include "words.h"
#include "runtime.h"
#include "os/os.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

fs::path sheikah_asset_dir(const char* name);

namespace {
std::string g_code = "en";
std::unordered_map<std::string, std::string> g_words, g_found;
std::vector<std::pair<std::string, std::string>> g_forms;
std::mutex g_lock;

std::string without_numbers(const std::string& s, std::string* numbers = nullptr) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        if (!isdigit((unsigned char)s[i])) { out += s[i++]; continue; }
        std::string n;
        while (i < s.size() && isdigit((unsigned char)s[i])) n += s[i++];
        if (numbers) *numbers += n + '\n';
        out += '#';
    }
    return out;
}

void note(const std::string& s) {
    static const char* file = getenv("SHEIKAH_WORDS_DUMP");
    if (file) std::ofstream(file, std::ios::app | std::ios::binary) << s << '\n';
}

std::string for_system(std::string s) {
#ifndef _WIN32
    if (const size_t at = s.find("Recycle Bin"); at != std::string::npos) s.replace(at, 11, os::kBin);
    if (const size_t at = s.find("Windows"); at != std::string::npos && (!at || !strchr("4#", s[at - 1]))) s.replace(at, 7, os::kName);
#endif
    return s;
}

bool as_written(const char* text) {
#ifdef _WIN32
    return g_words.empty();
#else
    return g_words.empty() && !strstr(text, "Windows") && !strstr(text, "Recycle Bin");
#endif
}

bool has_part(std::string_view form) {
    return form.size() > 2 && form[0] == '{' && form[2] == '}' && (isdigit((unsigned char)form[1]) || islower((unsigned char)form[1]));
}

bool fits(std::string_view form, std::string_view s, std::string& numbers, std::map<char, std::string>& parts) {
    for (; !form.empty(); form.remove_prefix(1)) {
        if (has_part(form)) {
            const size_t before = numbers.size();
            for (size_t n = form.size() == 3 ? s.size() : 1; n <= s.size(); n++) {
                if (n && fits(form.substr(3), s.substr(n), numbers, parts)) { parts[form[1]] = s.substr(0, n); return true; }
                numbers.resize(before);
            }
            return false;
        }
        size_t n = 0;
        if (form[0] == '#') while (n < s.size() && isdigit((unsigned char)s[n])) n++;
        else n = !s.empty() && s[0] == form[0];
        if (!n) return false;
        if (form[0] == '#') (numbers += s.substr(0, n)) += '\n';
        s.remove_prefix(n);
    }
    return s.empty();
}

std::string find(const std::string& s);

std::string fill(const std::string& to, const std::string& numbers, const std::map<char, std::string>& parts = {}) {
    std::string out;
    size_t at = 0;
    for (size_t i = 0; i < to.size(); i++) {
        const size_t end = numbers.find('\n', at);
        if (to[i] == '#' && end != std::string::npos) {
            out.append(numbers, at, end - at);
            at = end + 1;
        } else if (const auto part = has_part(std::string_view(to).substr(i)) ? parts.find(to[i + 1]) : parts.end(); part != parts.end()) {
            out += isdigit((unsigned char)part->first) ? part->second : find(part->second);
            i += 2;
        } else out += to[i];
    }
    return out;
}

std::string find(const std::string& s) {
    if (s.empty()) return s;
    if (const auto it = g_words.find(s); it != g_words.end()) return it->second;
    std::string numbers;
    const std::string key = without_numbers(s, &numbers);
    if (const auto it = numbers.empty() ? g_words.end() : g_words.find(key); it != g_words.end()) return fill(it->second, numbers);
    for (const std::string between : {"\n", "   ", " | "})
        if (const size_t at = s.find(between); at != std::string::npos) return find(s.substr(0, at)) + between + find(s.substr(at + between.size()));
    for (const auto& [from, to] : g_forms) {
        std::map<char, std::string> parts;
        numbers.clear();
        if (fits(from, s, numbers, parts)) return fill(to, numbers, parts);
    }
    if (const size_t colon = s.find(": "); colon != std::string::npos) {
        const std::string rest = s.substr(colon + 2), told = find(rest);
        if (const auto head = g_words.find(s.substr(0, colon + 1)); head != g_words.end()) return head->second + " " + told;
        if (const auto head = g_words.find(s.substr(0, colon)); head != g_words.end()) return head->second + ": " + told;
        return s.substr(0, colon + 2) + told;
    }
    note(s);
    return s;
}
}

void words_language(const std::string& code) {
    std::lock_guard lock(g_lock);
    if (code == g_code) {
        if (g_found.size() > 4096) g_found.clear();
        return;
    }
    g_code = code;
    g_words.clear();
    g_found.clear();
    g_forms.clear();
    std::ifstream f(sheikah_asset_dir("languages") / u8p(code + ".txt"), std::ios::binary);
    for (std::string line; std::getline(f, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (const size_t tab = line.find('\t'); tab != std::string::npos) g_words.emplace(line.substr(0, tab), line.substr(tab + 1));
    }
    for (const auto& word : g_words)
        for (size_t i = 0; i < word.first.size(); i++)
            if (has_part(std::string_view(word.first).substr(i))) { g_forms.push_back(word); break; }
    const auto rank = [](const std::string& form) { return std::pair(!has_part(form), form.size()); };
    std::sort(g_forms.begin(), g_forms.end(), [&](const auto& a, const auto& b) { return std::pair(rank(a.first), a.first) > std::pair(rank(b.first), b.first); });
    if (code != "en") logf("menu: %zu texts in \"%s\"", g_words.size(), code.c_str());
}

const char* tr(const char* text) {
    std::lock_guard lock(g_lock);
    if (!text || !*text || as_written(text)) return text;
    const auto [it, added] = g_found.try_emplace(text);
    if (added) {
        const std::string all = text;
        const size_t id = all.find("##");
        it->second = for_system(id == std::string::npos ? find(all) : (id ? find(all.substr(0, id)) : "") + all.substr(id));
    }
    return it->second.c_str();
}

std::string tr(const std::string& text) { return tr(text.c_str()); }

std::string trf(const char* text, std::initializer_list<std::string> parts) {
    std::string out;
    const std::string form = tr(text);
    for (size_t i = 0; i < form.size(); i++) {
        if (form[i] == '{' && i + 2 < form.size() && form[i + 2] == '}' && (size_t)(form[i + 1] - '0') < parts.size()) {
            out += parts.begin()[form[i + 1] - '0'];
            i += 2;
        } else out += form[i];
    }
    return out;
}

std::string words_of(const std::string& code) {
    std::ifstream f(sheikah_asset_dir("languages") / u8p(code + ".txt"), std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}

std::string words_lower(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        const unsigned char c = s[i];
        if (c < 0x80) { out += (char)tolower(c); continue; }
        if ((c & 0xE0) != 0xC0 || i + 1 >= s.size()) { out += (char)c; continue; }
        unsigned u = (c & 0x1F) << 6 | (s[++i] & 0x3F);
        if ((u >= 0xC0 && u <= 0xDE && u != 0xD7) || (u >= 0x410 && u <= 0x42F)) u += 32;
        else if (u >= 0x400 && u <= 0x40F) u += 80;
        out += (char)(0xC0 | u >> 6);
        out += (char)(0x80 | (u & 0x3F));
    }
    return out;
}
