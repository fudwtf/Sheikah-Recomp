#pragma once
#include <cstring>
#include <span>
#include <vector>

class PipelineCompiler;
class VKRObjectRenderPass;
struct LatteDecompilerShader;

inline constexpr uint8 kPartOnly = 0x81;

inline void add_tail(std::vector<uint8>& entry, uint64 base, uint64 aux)
{
	const uint64 tail[] = { base, aux };
	entry.insert(entry.end(), (const uint8*)tail, (const uint8*)tail + sizeof tail);
}

void sheikah_parts_enable(bool on);
bool sheikah_parts_on();
bool sheikah_parts_link(PipelineCompiler& compiler, const VkGraphicsPipelineCreateInfo& whole);
void sheikah_parts_keep(PipelineCompiler& compiler, const VkGraphicsPipelineCreateInfo& whole);
void sheikah_parts_note(const LatteDecompilerShader* pixel, const VKRObjectRenderPass* pass, uint32 depth_control, std::span<const uint8> entry);
std::vector<std::vector<uint8>> sheikah_parts_rest();
