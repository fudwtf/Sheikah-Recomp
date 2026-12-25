#pragma once
#include "cemu/vk.h"

#include "Cafe/HW/Latte/ISA/RegDefines.h"
#include "Cafe/HW/Latte/ISA/LatteReg.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace rt
{
	struct Calls
	{
		PFN_vkCreateAccelerationStructureKHR create_shape;
		PFN_vkDestroyAccelerationStructureKHR destroy_shape;
		PFN_vkGetAccelerationStructureBuildSizesKHR shape_size;
		PFN_vkGetAccelerationStructureDeviceAddressKHR shape_address;
		PFN_vkGetBufferDeviceAddress buffer_address;
		PFN_vkCreateComputePipelines create_pipeline;
		PFN_vkCmdBuildAccelerationStructuresKHR build;
		PFN_vkCmdDispatch dispatch;
		PFN_vkCmdFillBuffer fill;
		PFN_vkCmdPipelineBarrier barrier;
		PFN_vkCmdBindPipeline pipeline;
		PFN_vkCmdBindDescriptorSets sets;
		PFN_vkCmdPushConstants push;
		PFN_vkCmdClearColorImage clear;
	};
	extern Calls vk;

	constexpr uint32 kSlots = 4;

	struct Buffer
	{
		VkBuffer buffer = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkDeviceAddress address = 0;
		uint64 size = 0;
		uint8* data = nullptr;

		bool create(uint64 bytes, VkBufferUsageFlags usage, bool from_cpu);
		void destroy();
	};

	uint64 now_recording();
	bool finished(uint64 commands);
	void wait_until_finished(uint64 commands);
	void settle(VkCommandBuffer cmd);

	class Tape
	{
	  public:
		using Step = std::function<void(VkCommandBuffer)>;
		void add(Step step) { m_steps.push_back(std::move(step)); }
		void play(VkCommandBuffer cmd);

	  private:
		std::vector<Step> m_steps;
	};

	class Pool
	{
	  public:
		struct Piece
		{
			uint32 chunk = 0;
			uint64 offset = 0, size = 0;
		};
		void setup(uint64 chunk_size, uint64 most, VkBufferUsageFlags usage, bool from_cpu);
		std::optional<Piece> take(uint64 size);
		void give(const Piece& piece) { m_free[piece.size].push_back(piece); }
		const Buffer& buffer(const Piece& piece) const { return m_chunks[piece.chunk]; }
		void clear();
		uint64 total() const { return m_chunks.size() * m_chunk_size; }

	  private:
		std::vector<Buffer> m_chunks;
		std::map<uint64, std::vector<Piece>> m_free;
		uint64 m_chunk_size = 0, m_most = 0, m_top = 0;
		VkBufferUsageFlags m_usage = 0;
		bool m_from_cpu = false;
	};

	struct Shape
	{
		VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
		VkDeviceAddress address = 0;
		Pool::Piece body, indices;
		uint64 build_scratch = 0, update_scratch = 0, content = 0;
		uint32 triangles = 0, places = 0, lowest = 0, step = 0;
		uint32 used_frame = 0, placed_frame = ~0u, updates = 0;
		bool solid = true, ready = false;
	};

	struct Geometry
	{
		uint64 identity = 0;
		const void* indices = nullptr;
		Latte::LATTE_VGT_DMA_INDEX_TYPE::E_INDEX_TYPE type{};
		uint32 count = 0, first = 0, copies = 1;
		bool solid = true;
	};

	struct Placed
	{
		Shape* shape;
		uint32 at;
		bool caster;
	};

	class Shapes
	{
	  public:
		bool setup(uint32 scratch_alignment);
		void close();
		void begin(uint32 frame, uint32 slot);
		Placed* place(const Geometry& geometry, bool caster);
		bool build(Tape& tape);

		VkAccelerationStructureKHR scene() const { return m_scene; }
		VkDeviceAddress places() const { return m_places.address; }
		uint32 room() const { return (uint32)(m_places.size / kPlaceSize); }
		bool casters_missing() const { return m_caster_missing * 32 > m_caster_total; }

	  private:
		static constexpr uint64 kPlaceSize = 16;
		struct Family
		{
			uint32 frame = ~0u, used = 0;
			std::vector<std::unique_ptr<Shape>> shapes;
		};
		struct Grave
		{
			uint64 commands;
			std::unique_ptr<Shape> shape;
		};

		std::unique_ptr<Shape> create(const Geometry& geometry, uint64 content);
		void bury(std::unique_ptr<Shape> shape);
		void release(Shape& shape);
		void forget_unused(uint32 frames, size_t families);

		Pool m_bodies, m_indices;
		Buffer m_places, m_old_places, m_scratch, m_scene_body, m_instances[kSlots];
		uint64 m_old_places_commands = 0, m_places_wanted = 0, m_alignment = 256;
		VkAccelerationStructureKHR m_scene = VK_NULL_HANDLE;
		std::unordered_map<uint64, Family> m_families;
		std::vector<Placed> m_waiting;
		std::vector<Grave> m_graves;
		size_t m_cursor = 0;
		uint32 m_frame = 0, m_slot = 0, m_next_place = 0, m_instance_count = 0;
		uint64 m_caster_total = 0, m_caster_missing = 0;
		bool m_full = false, m_built = false;
	};
}
