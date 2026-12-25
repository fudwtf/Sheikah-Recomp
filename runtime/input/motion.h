#pragma once

#include "cemu/vk.h"

struct SheikahMotionIn
{
	sheikah_vk::Bind cur, depth;
	uint32 w = 0, h = 0;
	float reproj[16]{};
	float jx = 0, jy = 0;
	bool reset = false;
};

struct SheikahMotion
{
	VkImageView view = VK_NULL_HANDLE;
	VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	uint32 w = 0, h = 0;
};

bool sheikah_motion_update(VkCommandBuffer cmd, const SheikahMotionIn& in, SheikahMotion& out);
