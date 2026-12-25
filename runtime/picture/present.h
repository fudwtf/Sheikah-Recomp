#pragma once

#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.h"

#include <vector>

class LatteTextureView;
class LatteTextureViewVk;

constexpr VkFormat kSheikahDrawFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr VkImageLayout kSheikahDrawLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

extern int g_sheikahHdr;
extern float g_sheikahHdrPaper, g_sheikahHdrPeak;

int sheikah_hdr_state();
bool sheikah_hdr_pick(const std::vector<VkSurfaceFormatKHR>& formats, VkSurfaceFormatKHR& out);
bool sheikah_hdr_attach(VkSurfaceFormatKHR format, VkExtent2D extent, const std::vector<VkImageView>& targets, VkImage& drawImage, VkImageView& drawView);
void sheikah_hdr_detach();
void sheikah_hdr_encode(VkCommandBuffer cmd, uint32_t target);

