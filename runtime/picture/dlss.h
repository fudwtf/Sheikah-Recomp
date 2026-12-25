#pragma once

#include "cemu/vk.h"

#include <vector>

struct SheikahDlssImage
{
	VkImage image = VK_NULL_HANDLE;
	VkImageView view = VK_NULL_HANDLE;
	VkFormat format = VK_FORMAT_UNDEFINED;
	VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
	uint32 w = 0, h = 0;
};

struct SheikahDlssIn
{
	SheikahDlssImage color, depth, motion, out;
	float jx = 0, jy = 0;
	float near_ = 0.1f, fov = 1.0f, ms = 16.0f;
	bool reset = false;
};

constexpr int kSheikahFramesMax = 3;

struct SheikahFramesIn
{
	SheikahDlssImage color, depth, motion, out[kSheikahFramesMax];
	float clipToPrev[4][4], prevToClip[4][4], viewToClip[4][4], clipToView[4][4];
	float place[3]{}, up[3]{}, right[3]{}, forward[3]{};
	float jx = 0, jy = 0, near_ = 0.1f, far_ = 100000.0f, fov = 1.0f;
	int count = 1;
	bool reset = false;
};

bool sheikah_dlss_ready();
std::string sheikah_dlss_problem();

void sheikah_dlss_extensions(VkInstance instance, VkPhysicalDevice gpu, std::vector<const char*>& used);
const void* sheikah_dlss_features(const void* next);
void sheikah_dlss_device(VkInstance instance, VkPhysicalDevice gpu, VkDevice device);

bool sheikah_dlss_start(VkCommandBuffer cmd, uint32 inW, uint32 inH, uint32 outW, uint32 outH);
bool sheikah_dlss_run(VkCommandBuffer cmd, const SheikahDlssIn& in);
void sheikah_dlss_stop();
bool sheikah_dlss_stale();

bool sheikah_dlss_frames_ready();
int sheikah_dlss_frames_max();
std::string sheikah_dlss_frames_problem();
bool sheikah_dlss_frames_start(VkCommandBuffer cmd, uint32 inW, uint32 inH, uint32 outW, uint32 outH, VkFormat format);
bool sheikah_dlss_frames_make(VkCommandBuffer cmd, const SheikahFramesIn& in);
void sheikah_dlss_frames_stop();
