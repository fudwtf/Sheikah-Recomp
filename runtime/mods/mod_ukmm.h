#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

struct UkmmGame {
    std::function<std::filesystem::path(const std::string&)> file;
    std::vector<std::filesystem::path> folders;
    std::vector<std::string> languages;
};
struct UkmmResult { int made = 0, failed = 0; std::string first_problem; };

bool ukmm_needs_dictionary(const std::filesystem::path& package);
bool ukmm_dictionary_ready(const std::filesystem::path& file);
std::string ukmm_dictionary_get(const std::filesystem::path& file);
UkmmResult ukmm_convert(const std::filesystem::path& package, const std::filesystem::path& to, const std::filesystem::path& dictionary, const UkmmGame& game,
                        const std::function<void(int, int)>& progress);
