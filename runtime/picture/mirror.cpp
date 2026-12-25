#include "Cafe/HW/Latte/Core/LatteTexture.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureVk.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureViewVk.h"

#include "gen.h"
#include "cemu/vk.h"

#include "core/bridge.h"

using namespace sheikah_vk;

bool g_sheikahMirror = false;

bool sheikah_mirror_wants() { return g_sheikahMirror; }

void sheikah_mirror_apply(VkCommandBuffer cmd, LatteTextureView* color)
{
	static Image copy;
	static bool failed = false;
	if (failed || !color)
		return;
	if (!sheikah_copy_picture(cmd, color, copy))
	{
		failed = true;
		logf("mirror: the picture could not be copied, the world stays as it is");
		return;
	}
	auto* tex = static_cast<LatteTextureVk*>(color->baseTexture);
	const VkImage to = tex->GetImageObj()->m_image;
	change_layout(cmd, copy.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	change_layout(cmd, to, tex->GetDefaultLayout(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, color->firstMip, color->firstSlice);
	VkImageBlit r{};
	r.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	r.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, (uint32)color->firstMip, (uint32)color->firstSlice, 1 };
	r.srcOffsets[0] = { (sint32)copy.w, 0, 0 };
	r.srcOffsets[1] = { 0, (sint32)copy.h, 1 };
	r.dstOffsets[0] = { 0, 0, 0 };
	r.dstOffsets[1] = { (sint32)copy.w, (sint32)copy.h, 1 };
	vkCmdBlitImage(cmd, copy.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r, VK_FILTER_NEAREST);
	change_layout(cmd, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, tex->GetDefaultLayout(), color->firstMip, color->firstSlice);
	change_layout(cmd, copy.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	tex->GetImageObj()->flagForCurrentCommandBuffer();
}
