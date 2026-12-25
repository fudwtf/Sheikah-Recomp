#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace formats {
using Bytes = std::vector<uint8_t>;
struct Unreadable { const char* why; };

bool starts_with(const Bytes& d, const char* magic);
Bytes unpack(const Bytes& d);
Bytes pack(const Bytes& d);
uint32_t unpacked_size(const Bytes& d);
uint32_t name_hash(std::string_view s);
bool made_for_switch(const Bytes& d);

struct Archive {
    struct File { std::string name; Bytes data; uint32_t align = 4; };
    std::vector<File> files;
    File* find(const std::string& name);
};
Archive read_archive(const Bytes& d);
Bytes write_archive(const Archive& a);

struct Tree {
    enum : uint8_t { Text = 0xA0, List = 0xC0, Map = 0xC1, Bool = 0xD0, Int = 0xD1, Float = 0xD2, Uint = 0xD3, Long = 0xD4, Ulong = 0xD5, Double = 0xD6, None = 0xFF };
    uint8_t type = None;
    uint64_t bits = 0;
    std::string text;
    std::vector<Tree> list;
    std::map<std::string, Tree> map;
    bool operator==(const Tree& o) const = default;
};
struct TreeFile { Tree root; uint16_t version = 2; };
TreeFile read_tree(const Bytes& d);
Bytes write_tree(const TreeFile& f);

template <class T>
struct Keyed {
    uint32_t first = 0;
    T second;
    bool operator==(const Keyed& o) const { return first == o.first && second == o.second; }
};

struct Params {
    struct Value { uint8_t type = 0; Bytes data; bool operator==(const Value&) const = default; };
    using Object = std::vector<Keyed<Value>>;
    struct Group {
        std::vector<Keyed<Object>> objects;
        std::vector<Keyed<Group>> groups;
        bool operator==(const Group& o) const;
    };
    Group root;
    uint32_t root_name = 0, version = 0;
    std::string kind;
};
Params read_params(const Bytes& d);
Bytes write_params(const Params& p);

struct Messages {
    struct Line { Bytes text, extra; bool operator==(const Line&) const = default; };
    std::vector<std::string> order;
    std::map<std::string, Line> lines;
    Bytes head, other;
    uint32_t buckets = 101, extra_size = 0;
    bool extra = false, extra_text = false;
};
Messages read_messages(const Bytes& d);
Bytes write_messages(const Messages& m);

struct Sizes {
    std::map<uint32_t, uint32_t> hashed;
    std::map<std::string, uint32_t> named;
    void raise(const std::string& path, uint32_t size);
};
Sizes read_sizes(const Bytes& d);
Bytes write_sizes(const Sizes& s);
uint32_t memory_needed(const std::string& path, uint32_t size, const Bytes* plain = nullptr);
}
