#pragma once
#include "formats.h"
#include "core/runtime.h"

#include <functional>
#include <map>

struct NotesFrom {
    int mod = 0;
    fs::path folder;
};
struct NoteEdit {
    int mod = 0;
    std::string inside;
    std::function<void(formats::Bytes&)> change;
    bool creates = false, optional = false;
};
struct ModNotes {
    std::map<std::string, std::vector<NoteEdit>> files;
    std::vector<std::pair<std::string, uint32_t>> sizes;
};
struct NotesGame {
    bool dlc = false;
    std::vector<std::string> languages;
};
ModNotes read_mod_notes(const std::vector<NotesFrom>& from, const NotesGame& game);
formats::Bytes apply_notes(const formats::Bytes& whole, const std::vector<NoteEdit>& edits, std::string& why);
std::string notes_left_out(const fs::path& folder);
void join_animations(formats::Params::Group& now, const formats::Params::Group* base, formats::Params::Group& more);
void join_flags(formats::Bytes& now, const formats::Bytes& base, const formats::Bytes& mod);
void join_saved(formats::Bytes& now, const formats::Bytes& base, const formats::Bytes& mod);
struct Json;
void put_flags(formats::Bytes& d, const formats::Tree& notes);
void put_saved(formats::Bytes& d, const formats::Tree& notes);
void put_messages(formats::Bytes& d, const Json& lines, bool only_new);
