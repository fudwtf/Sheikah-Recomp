#include "mod_ukmm.h"
#include "format_tools.h"
#include "ukmm_records.h"
#include "yaml.h"

#include "os/os.h"

#include <zstd.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <unordered_map>

namespace fs = std::filesystem;
using namespace formats;

namespace {
constexpr size_t kDictionarySize = 112640;
constexpr const char* kDictionaryHash = "e0410c5721898d834aa172c82b850285b9d08a25134d29356be80e91c75d85fe";
constexpr const char* kDictionaryUrl = "https://raw.githubusercontent.com/GingerAvalanche/ukmm/0fdf3ff6f0e66774db2a0fc2a10906a226b2562e/crates/uk-mod/data/zsdic";
constexpr const char* kDlc = "Aoc/0010/";
constexpr const char* kDlcPack = "Pack/AocMainField.pack";

fs::path wide(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string narrow(const fs::path& p) {
    const std::u8string s = p.generic_u8string();
    return std::string(s.begin(), s.end());
}

std::optional<Bytes> read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) return {};
    Bytes d((size_t)f.tellg());
    f.seekg(0);
    f.read((char*)d.data(), (std::streamsize)d.size());
    if (!f) return {};
    return d;
}

void write_file(const fs::path& p, const void* data, size_t size) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary);
    f.write((const char*)data, (std::streamsize)size);
    f.close();
    if (!f) throw Unreadable{"the drive may be full"};
}

bool right_dictionary(const Bytes& d) {
    return d.size() == kDictionarySize && os::sha256(d.data(), d.size()) == kDictionaryHash;
}

std::string plain_name(std::string name) {
    for (size_t at = 0; (at = name.find(".s", at)) != std::string::npos; at++) name.erase(at + 1, 1);
    return name;
}

bool squeezed(const std::string& name) {
    const size_t dot = name.rfind('.');
    return dot != std::string::npos && name.compare(dot, 2, ".s") == 0 && name.compare(dot, std::string::npos, ".sarc") != 0 && !name.ends_with(".sharcb") && !name.ends_with(".sharc");
}

bool safe(const std::string& name) {
    if (name.empty() || name[0] == '/' || name.find_first_of(":\\") != std::string::npos) return false;
    for (size_t at = 0; at <= name.size();) {
        const size_t end = std::min(name.find('/', at), name.size());
        const std::string part = name.substr(at, end - at);
        if (part.empty() || part.find_first_not_of('.') == std::string::npos) return false;
        at = end + 1;
    }
    return true;
}

uint32_t alignment(const std::string& name) {
    const std::string kind = plain_name(name).substr(std::min(name.size(), name.rfind('.') + 1));
    if (kind == "gtx" || kind == "bflim" || kind == "bfres") return 0x2000;
    if (kind == "sharcb") return 0x1000;
    if (kind == "bdemo" || kind == "bfevtm" || kind == "esetlist") return 0x100;
    if (kind == "baglmf") return 0x80;
    if (kind.starts_with("hk")) return 0x10;
    if (kind == "msbt" || kind == "bfevfl") return 8;
    return 4;
}

std::string swapped(std::string text, const std::string& from, const std::string& to) {
    if (!from.empty())
        for (size_t at = 0; (at = text.find(from, at)) != std::string::npos; at += to.size()) text.replace(at, from.size(), to);
    return text;
}

struct Job {
    std::string path, layer, theirs, ours;
    bool dlc = false, only_new = false, field = false;
};

struct Converter {
    fs::path package, to;
    const UkmmGame& game;
    std::shared_ptr<ZSTD_DDict> dictionary;
    std::once_flag scanned;
    std::unordered_map<std::string, std::pair<fs::path, std::vector<std::string>>> nested;

    Bytes open(const fs::path& p) const {
        const auto raw = read_file(p);
        if (!raw) throw Unreadable{"it is missing"};
        const unsigned long long size = ZSTD_getFrameContentSize(raw->data(), raw->size());
        if (size > 1ull << 30) throw Unreadable{"it is damaged"};
        Bytes d((size_t)size);
        const std::unique_ptr<ZSTD_DCtx, size_t (*)(ZSTD_DCtx*)> work(ZSTD_createDCtx(), ZSTD_freeDCtx);
        const size_t got = ZSTD_getDictID_fromFrame(raw->data(), raw->size()) ? ZSTD_decompress_usingDDict(work.get(), d.data(), d.size(), raw->data(), raw->size(), dictionary.get())
                                                                              : ZSTD_decompressDCtx(work.get(), d.data(), d.size(), raw->data(), raw->size());
        if (ZSTD_isError(got) || got != d.size()) throw Unreadable{"it could not be unpacked"};
        return d;
    }

    std::optional<fs::path> entry(const std::string& layer, const std::string& name, bool dlc) const {
        std::error_code ec;
        const fs::path home = layer.empty() ? package : package / "options" / wide(layer);
        if (dlc)
            if (const fs::path p = os::any_case(home / kDlc / wide(name)); fs::is_regular_file(p, ec)) return p;
        if (const fs::path p = os::any_case(home / wide(name)); fs::is_regular_file(p, ec)) return p;
        return {};
    }

    void scan_pack(const fs::path& host, const Bytes& raw, std::vector<std::string>& chain, std::vector<std::pair<std::string, std::vector<std::string>>>& found) const {
        const Bytes d = unpack(raw);
        if (!starts_with(d, "SARC")) return;
        for (const Archive::File& f : read_archive(d).files) {
            chain.push_back(f.name);
            found.emplace_back(plain_name(f.name), chain);
            if (chain.size() < 4 && (f.name.ends_with("pack") || f.name.ends_with("arc"))) scan_pack(host, f.data, chain, found);
            chain.pop_back();
        }
    }

    void scan() {
        std::vector<fs::path> packs;
        std::error_code ec;
        for (const fs::path& root : game.folders)
            for (const char* part : {"Actor/Pack", "Event", "Pack"})
                for (auto it = fs::recursive_directory_iterator(root / part, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
                    if (const std::string name = narrow(it->path().filename()); name.ends_with("pack") && it->is_regular_file(ec)) packs.push_back(it->path());
        std::vector<std::vector<std::pair<std::string, std::vector<std::string>>>> found(packs.size());
        run((int)packs.size(), [&](int i) {
            std::vector<std::string> chain;
            try {
                if (const auto raw = read_file(packs[i])) scan_pack(packs[i], *raw, chain, found[i]);
            } catch (Unreadable&) {}
        });
        for (size_t i = 0; i < packs.size(); i++)
            for (auto& [name, chain] : found[i]) nested.try_emplace(name, packs[i], std::move(chain));
    }

    std::optional<Bytes> game_copy(const std::string& path, bool dlc) {
        fs::path p = dlc ? game.file("aoc/0010/" + path) : fs::path();
        if (p.empty()) p = game.file("content/" + path);
        if (!p.empty()) return read_file(p);
        std::call_once(scanned, [&] { scan(); });
        const auto it = nested.find(plain_name(path));
        if (it == nested.end()) return {};
        auto d = read_file(it->second.first);
        for (const std::string& step : it->second.second) {
            if (!d) return {};
            Archive a = read_archive(unpack(*d));
            const Archive::File* f = a.find(step);
            if (!f) return {};
            d = f->data;
        }
        return d;
    }

    std::optional<Bytes> build(const Job& job, const std::string& path, const Bytes* base, int depth) {
        if (depth > 8) throw Unreadable{"it is damaged"};
        const auto from = entry(job.layer, plain_name(swapped(path, job.ours, job.theirs)), job.dlc);
        std::optional<Bytes> own;
        if (!base) {
            own = game_copy(path, job.dlc);
            if (!own && !job.layer.empty()) {
                Job main = job;
                main.layer.clear();
                own = build(main, path, nullptr, depth + 1);
            }
            if (own) base = &*own;
        }
        if (!from) {
            const bool holds = base && (path.ends_with("pack") || path.ends_with("arc"));
            const Bytes inside = holds ? unpack(*base) : Bytes();
            if (starts_with(inside, "SARC"))
                if (auto made = contents(job, inside, depth)) return squeezed(path) ? pack(*made) : *made;
            return depth ? own : std::nullopt;
        }
        const Cbor data = Cbor::read(open(*from));
        if (data.kind != Cbor::Map || data.keys.size() != 1) throw Unreadable{"it is of an unknown kind"};
        const std::string& kind = data.keys[0].text;
        const Cbor& body = data.list[0];
        Bytes made;
        if (kind == "Binary") made = raw_bytes(body);
        else if (kind == "Sarc") made = archive(job, body, base, depth);
        else if (kind == "Mergeable" && body.keys.size() == 1) {
            const Bytes plain = base ? unpack(*base) : Bytes();
            made = ukmm_apply(body.keys[0].text, body.list[0], base ? &plain : nullptr, job.only_new);
        } else throw Unreadable{"it is of an unknown kind"};
        const bool small = base ? starts_with(*base, "Yaz0") : squeezed(path);
        return small && !starts_with(made, "Yaz0") ? pack(made) : made;
    }

    std::optional<Bytes> contents(const Job& job, const Bytes& base, int depth) {
        Archive a = read_archive(base);
        bool changed = false;
        for (Archive::File& f : a.files)
            if (auto made = build(job, f.name, &f.data, depth + 1)) f.data = std::move(*made), changed = true;
        if (!changed) return {};
        return write_archive(a);
    }

    Bytes archive(const Job& job, const Cbor& body, const Bytes* base, int depth) {
        Archive a;
        if (base) a = read_archive(unpack(*base));
        const Cbor& files = body["files"];
        std::set<std::string> gone;
        for (size_t i = 0; i < files.keys.size(); i++) {
            const std::string name = swapped(files.keys[i].text, job.theirs, job.ours);
            if (files.list[i].yes()) gone.insert(name);
            else if (!a.find(name)) a.files.push_back({name, {}, alignment(name)}), a.files.back().align |= 1u << 31;
        }
        std::erase_if(a.files, [&](const Archive::File& f) { return gone.count(f.name) != 0; });
        std::set<std::string> missing;
        for (Archive::File& f : a.files) {
            const bool fresh = f.align >> 31;
            f.align &= ~(1u << 31);
            if (auto made = build(job, f.name, fresh ? nullptr : &f.data, depth + 1)) f.data = std::move(*made);
            else if (fresh) missing.insert(f.name);
        }
        std::erase_if(a.files, [&](const Archive::File& f) { return missing.count(f.name) != 0; });
        return write_archive(a);
    }

    fs::path place(const Job& job, const std::string& path) const {
        return (job.layer.empty() ? to : to / "options" / wide(job.layer)) / (job.dlc ? "aoc/0010" : "content") / wide(path);
    }

    void field_pack(const Job& job) {
        const fs::path p = game.file(std::string("aoc/0010/") + kDlcPack);
        const auto raw = p.empty() ? std::nullopt : read_file(p);
        if (!raw) return;
        Archive a = read_archive(*raw);
        bool changed = false;
        for (Archive::File& f : a.files)
            if (const auto made = read_file(place(job, f.name))) f.data = *made, changed = true;
        if (!changed) return;
        const Bytes d = write_archive(a);
        write_file(place(job, kDlcPack), d.data(), d.size());
    }

    static void run(int count, const std::function<void(int)>& work) {
        std::atomic<int> next{0};
        std::vector<std::thread> all;
        const int threads = std::clamp((int)std::thread::hardware_concurrency() - 2, 1, 16);
        for (int t = 0; t < std::min(threads, count); t++)
            all.emplace_back([&] {
                os::lower_priority(1);
                for (int i; (i = next++) < count;) work(i);
            });
        for (std::thread& t : all) t.join();
    }
};

Tree read_notes(const fs::path& p) {
    const auto d = read_file(p);
    if (!d) return {};
    return Yaml::read(std::string_view((const char*)d->data(), d->size()));
}

std::string json_text(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') out += '\\', out += c;
        else if (c == '\n') out += "\\n";
        else if ((unsigned char)c >= 32) out += c;
    }
    return out + '"';
}

std::string one_line(std::string s) {
    for (char& c : s)
        if ((unsigned char)c < 32) c = ' ';
    return s;
}

bool chosen(const Tree& group, const Tree& option) {
    const auto is = [&](const Tree& t) { return t.type == Tree::Text && (t.text == look(option, "path").text || t.text == look(option, "name").text); };
    const Tree& many = look(group, "defaults");
    return is(look(group, "default")) || is(many) || std::any_of(many.list.begin(), many.list.end(), is);
}

std::vector<std::string> write_info(const Tree& meta, const fs::path& to) {
    std::vector<std::string> layers;
    std::string multi, single;
    for (const Tree& group : look(meta, "option_groups").list) {
        const bool many = look(group, "type").text != "Exclusive";
        std::string items;
        for (const Tree& o : look(group, "options").list) {
            const std::string folder = look(o, "path").text, name = look(o, "name").text;
            if (!safe(folder)) continue;
            if (std::find(layers.begin(), layers.end(), folder) == layers.end()) layers.push_back(folder);
            std::string& out = many ? multi : items;
            out += (out.empty() ? "" : ", ") + std::string("{\"folder\": ") + json_text(folder) + ", \"name\": " + json_text(name.empty() ? folder : name) + ", \"desc\": " + json_text(look(o, "description").text) +
                ", \"default\": " + (chosen(group, o) ? "true" : "false") + "}";
        }
        if (!many && !items.empty())
            single += (single.empty() ? "" : ", ") + std::string("{\"name\": ") + json_text(look(group, "name").text) + ", \"desc\": " + json_text(look(group, "description").text) + ", \"required\": \"" +
                (look(group, "required").bits ? "true" : "false") + "\", \"options\": [" + items + "]}";
    }
    const std::string info = "{\"name\": " + json_text(look(meta, "name").text) + ", \"desc\": " + json_text(look(meta, "description").text) + ", \"options\": {\"multi\": [" + multi + "], \"single\": [" + single + "]}}\n";
    write_file(to / "info.json", info.data(), info.size());
    std::string ini;
    for (const char* key : {"name", "version", "author", "description"}) ini += std::string(key) + " = " + one_line(look(meta, key).text) + "\n";
    write_file(to / "mod.ini", ini.data(), ini.size());
    return layers;
}
}

bool ukmm_needs_dictionary(const fs::path& package) {
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(package, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        uint8_t head[18] = {};
        std::ifstream f(it->path(), std::ios::binary);
        f.read((char*)head, sizeof head);
        const size_t got = (size_t)f.gcount();
        if (got > 4 && !memcmp(head, "\x28\xB5\x2F\xFD", 4)) return ZSTD_getDictID_fromFrame(head, got) != 0;
    }
    return false;
}

bool ukmm_dictionary_ready(const fs::path& file) {
    const auto d = read_file(file);
    return d && right_dictionary(*d);
}

std::string ukmm_dictionary_get(const fs::path& file) {
    Bytes d;
    if (!os::download(kDictionaryUrl, kDictionarySize, d)) return "UKMM's file could not be downloaded. Check your internet connection.";
    if (!right_dictionary(d)) return "The download was not complete or not the right file. Try again.";
    try { write_file(file, d.data(), d.size()); } catch (Unreadable&) { return "UKMM's file could not be saved, the drive may be full."; }
    return "";
}

UkmmResult ukmm_convert(const fs::path& package, const fs::path& to, const fs::path& dictionary, const UkmmGame& game, const std::function<void(int, int)>& progress) {
    const Tree meta = read_notes(package / "meta.yml");
    if (look(meta, "platform").text == "Switch") throw Unreadable{"this is the mod's Switch version. Get its Wii U version."};
    Converter all{package, to, game, {}, {}, {}};
    if (const auto d = read_file(dictionary)) all.dictionary = {ZSTD_createDDict(d->data(), d->size()), ZSTD_freeDDict};
    std::vector<std::string> layers = write_info(meta, to);
    layers.insert(layers.begin(), "");

    std::vector<Job> jobs, fields;
    for (const std::string& layer : layers) {
        const Tree list = read_notes((layer.empty() ? package : package / "options" / wide(layer)) / "manifest.yml");
        std::vector<std::string> spoken;
        bool field = false, field_whole = false;
        for (const Tree& t : look(list, "content").list) {
            if (!safe(t.text)) continue;
            Job job{t.text, layer};
            const std::string& p = t.text;
            if (p.starts_with("Pack/Bootup_") && p.size() == 21 && p.ends_with(".pack")) { spoken.push_back(p.substr(12, 4)); continue; }
            jobs.push_back(job);
        }
        for (const std::string& ours : spoken.empty() ? std::vector<std::string>() : game.languages) {
            const auto find = [&](const std::string& want, size_t from) { return std::find_if(spoken.begin(), spoken.end(), [&](const std::string& s) { return s.substr(from) == want.substr(from); }); };
            auto best = find(ours, 0);
            if (best == spoken.end()) best = find(ours, 2);
            const bool same_words = best != spoken.end();
            if (!same_words) best = find("USen", 2);
            if (best == spoken.end()) best = spoken.begin();
            Job job{"Pack/Bootup_" + ours + ".pack", layer, *best == ours ? "" : *best, *best == ours ? "" : ours};
            job.only_new = !same_words;
            jobs.push_back(job);
        }
        for (const Tree& t : look(list, "aoc").list) {
            if (!safe(t.text)) continue;
            Job job{t.text, layer};
            job.dlc = true;
            field |= t.text.starts_with("Map/MainField/");
            field_whole |= t.text == kDlcPack;
            jobs.push_back(job);
        }
        if (field && !field_whole) {
            Job job{kDlcPack, layer};
            job.dlc = job.field = true;
            fields.push_back(job);
        }
    }
    if (jobs.empty()) throw Unreadable{"its list of files is empty."};

    UkmmResult result;
    std::mutex lock;
    std::atomic<int> done{0};
    const int total = (int)(jobs.size() + fields.size());
    const auto work = [&](const Job& job) {
        std::string why;
        try {
            if (job.field) all.field_pack(job);
            else if (const auto made = all.build(job, job.path, nullptr, 0))
                write_file(all.place(job, job.path), made->data(), made->size());
        } catch (Unreadable& e) { why = e.why; } catch (std::exception& e) { why = e.what(); }
        std::lock_guard l(lock);
        if (why.empty()) result.made++;
        else {
            result.failed++;
            if (result.failed <= 20) result.first_problem += (result.first_problem.empty() ? "" : "\n") + job.path + ": " + why;
        }
        progress(++done, total);
    };
    Converter::run((int)jobs.size(), [&](int i) { work(jobs[i]); });
    Converter::run((int)fields.size(), [&](int i) { work(fields[i]); });
    return result;
}
