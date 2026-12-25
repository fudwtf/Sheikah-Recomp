#pragma once

#include "input/motion.h"
#include "vendor.h"

class LatteTextureView;
class LatteTextureViewVk;

extern int g_sheikahGen, g_sheikahGenTimes;

struct SheikahGenIn
{
	sheikah_vk::Bind depth;
	SheikahMotion motion;
	uint32 w = 0, h = 0;
	float reproj[16]{};
	float jx = 0, jy = 0;
	SheikahDlssImage image;
	float view[12]{}, proj[16]{};
	VkImageAspectFlags parts = VK_IMAGE_ASPECT_DEPTH_BIT;
	float near_ = 0.1f, far_ = 100000.0f, fov = 1.0f, ms = 16.0f;
	bool moved = false, reset = true;
};

bool sheikah_copy_picture(VkCommandBuffer cmd, LatteTextureView* from, sheikah_vk::Image& to, bool halfFloat = false);
void sheikah_gen_motion(VkCommandBuffer cmd, LatteTextureView* color, const SheikahGenIn& in);
int sheikah_gen_times();
int sheikah_gen_frame(VkCommandBuffer cmd, LatteTextureViewVk* final, VkImageView* views, VkSampler& linear, VkSampler& nearest, uint32& generation);
