#pragma once
#include "Common/precompiled.h"

#include <vulkan/vulkan.h>

struct LatteDecompilerShader;
class LatteTexture;
class LatteTextureView;
class LatteTextureViewVk;

bool sheikah_color_float(bool isDepth, uint32 format, uint32 width, uint32 height);
bool sheikah_compose_wants(const LatteDecompilerShader* ps, LatteTextureView* color);
void sheikah_compose_apply(VkCommandBuffer cmd, const LatteDecompilerShader* ps, LatteTextureView* color, LatteTextureViewVk* const* bound);
bool sheikah_grade_wants();
void sheikah_grade_apply(VkCommandBuffer cmd, LatteTextureView* color);
void sheikah_texture_renew(LatteTexture* tex);
