#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

struct CheckRoot
{
	std::filesystem::path dir;
	std::string label;
	int kind = 0;
};

struct CheckIssue { std::string file, why; };

struct CheckProgress
{
	std::atomic<uint64_t> bytes{ 0 }, total{ 0 };
	std::atomic<uint32_t> files{ 0 }, file_total{ 0 };
	std::mutex m;
	std::vector<CheckIssue> issues;
};

std::string check_game_data(const uint8_t* d, size_t n, const std::string& ext);
bool check_game_files(const std::vector<CheckRoot>& roots, int threads, const std::atomic<bool>& cancel, CheckProgress& out);
