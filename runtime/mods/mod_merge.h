#pragma once
#include "mod_notes.h"
#include "core/runtime.h"

#include <functional>
#include <map>

struct MergeFrom {
    int mod = 0;
    fs::path file;
    std::string from_language, to_language;
    bool partial = false;
};
struct MergeItem {
    std::string path;
    fs::path original;
    std::vector<MergeFrom> from;
};
struct MergeNote {
    std::vector<int> mods;
    int clashes = 0;
    bool joined = false;
    std::string why;
};
struct MergeResult {
    std::map<std::string, fs::path> files;
    std::map<std::string, MergeNote> notes;
    int heavier_mb = 0;
};
constexpr const char* kSizeTable = "content/System/Resource/ResourceSizeTable.product.srsizetable";
struct MergeNotes {
    std::vector<NotesFrom> from;
    NotesGame game;
    std::function<fs::path(const std::string&)> original;
};
MergeResult mods_merge(std::vector<MergeItem> items, const MergeNotes& extra, const fs::path& size_table, const fs::path& cache, const std::function<void(int, int)>& progress);
bool mod_file_for_switch(const fs::path& file);
