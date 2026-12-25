#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

struct Processes
{
	using Line = std::function<void(const std::string&)>;
	using Settings = std::vector<std::pair<std::string, std::string>>;

	int run(const std::vector<std::string>& args, const std::filesystem::path& folder, const Settings& env, const std::atomic<bool>& cancel, const Line& on_line);
	void stop();

private:
	std::mutex m;
	std::vector<intptr_t> running;
};

struct Lines
{
	const Processes::Line& on_line;
	std::string pending;

	void add(const char* text, size_t size);
	void end();
};

bool replace_file(const std::filesystem::path& from, const std::filesystem::path& to);
void open_folder(const std::filesystem::path& folder);
void start_game(const std::filesystem::path& program, const std::filesystem::path& folder);
bool shortcut_possible();
bool make_shortcut(const std::filesystem::path& program, const std::filesystem::path& folder, const std::filesystem::path& user);
