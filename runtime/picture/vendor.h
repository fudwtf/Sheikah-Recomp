#pragma once

#include "dlss.h"

enum { kVendorNone = 0, kVendorFsr = 2, kVendorDlss = 3, kVendorXess = 4 };

extern int g_sheikahVendor;

bool sheikah_vendor_ready();
bool sheikah_vendor_reads(VkFormat format);
std::string sheikah_vendor_problem(int vendor);
bool sheikah_vendor_start(VkCommandBuffer cmd, uint32 inW, uint32 inH, uint32 outW, uint32 outH);
bool sheikah_vendor_run(VkCommandBuffer cmd, const SheikahDlssIn& in);
void sheikah_vendor_stop();

void sheikah_vendor_extensions(VkInstance instance, VkPhysicalDevice gpu, std::vector<const char*>& used);
const void* sheikah_vendor_features(const void* next);
const VkPhysicalDeviceFeatures* sheikah_vendor_basics(const VkPhysicalDeviceFeatures* basics);
void sheikah_vendor_device(VkInstance instance, VkPhysicalDevice gpu, VkDevice device);

struct SheikahFrameIn
{
	SheikahDlssImage depth, motion;
	float jx = 0, jy = 0, scaleX = 1, scaleY = 1, near_ = 0.1f, fov = 1.0f, ms = 16.0f;
	float place[3]{}, up[3]{}, right[3]{}, forward[3]{};
	uint64 id = 0;
};

bool sheikah_fsr_offered();
bool sheikah_fsr_frames_start(uint32 inW, uint32 inH, uint32 outW, uint32 outH, VkFormat format);
void sheikah_fsr_frames_prepare(VkCommandBuffer cmd, const SheikahFrameIn& in);
void sheikah_fsr_frames_make(VkCommandBuffer cmd, const SheikahDlssImage& shown, const SheikahDlssImage& plain, const SheikahDlssImage& to, uint64 id, bool reset);
bool sheikah_fsr_frames_broken();
void sheikah_fsr_frames_stop();
