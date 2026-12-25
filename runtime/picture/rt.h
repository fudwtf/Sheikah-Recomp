#pragma once

#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.h"

#include <string>
#include <vector>

class CachedFBOVk;
class LatteTextureViewVk;
struct LatteDecompilerShader;

extern bool g_sheikahRt;

void sheikah_rt_extensions(VkPhysicalDevice gpu, std::vector<const char*>& used);
const void* sheikah_rt_features(const void* next);
void sheikah_rt_device(VkDevice device);

uint64 sheikah_rt_salt(const std::string& source);
void sheikah_rt_edit(LatteDecompilerShader* shader, std::string& source);
bool sheikah_rt_reads(uint64 psHash);
VkDescriptorSetLayout sheikah_rt_set_layout(bool empty);

constexpr uint32 kSheikahRtPush = 84;

void sheikah_rt_frame(VkCommandBuffer cmd);
bool sheikah_rt_wants(uint64 psHash, CachedFBOVk* fbo);
void sheikah_rt_passes(VkCommandBuffer cmd, uint64 psHash, CachedFBOVk* fbo, LatteTextureViewVk* const* textures);
void sheikah_rt_draw(VkCommandBuffer cmd, VkPipelineLayout layout, LatteDecompilerShader* vs, LatteDecompilerShader* ps, LatteDecompilerShader* gs,
	CachedFBOVk* fbo, uint32 baseVertex, uint32 baseInstance, uint32 instances, uint32 count, const void* indices, uint32 indexType);
