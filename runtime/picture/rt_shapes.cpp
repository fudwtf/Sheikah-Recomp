#include "rt_shapes.h"

#include "core/bridge.h"
#include "menu/ui.h"

#include <algorithm>
#include <bit>
#include <cstring>

void sheikah_recorder_run(void (*fn)(void*), const void* data, uint32_t size, bool wait);

namespace rt
{
	Calls vk{};

	namespace
	{
		constexpr uint64 kMega = 1ull << 20;
		constexpr uint32 kMostInstances = 16000, kMostSpan = 2000000, kNewTriangles = 500000, kRenewTriangles = 40000, kStale = 200;
		constexpr uint64 kScratchSize = 80 * kMega;
		constexpr VkBuildAccelerationStructureFlagsKHR kShapeFlags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;

		VkDevice device() { return sheikah_vk::device(); }
		uint64 aligned(uint64 v, uint64 to) { return (v + to - 1) / to * to; }

		VkAccelerationStructureGeometryKHR triangles_of(const Shape& shape)
		{
			VkAccelerationStructureGeometryKHR g{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR, nullptr, VK_GEOMETRY_TYPE_TRIANGLES_KHR };
			g.flags = shape.solid ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
			VkAccelerationStructureGeometryTrianglesDataKHR& t = g.geometry.triangles;
			t = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR };
			t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
			t.vertexStride = 16;
			t.maxVertex = shape.places - 1;
			t.indexType = VK_INDEX_TYPE_UINT32;
			return g;
		}

		VkAccelerationStructureGeometryKHR instances_at(VkDeviceAddress address)
		{
			VkAccelerationStructureGeometryKHR g{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR, nullptr, VK_GEOMETRY_TYPE_INSTANCES_KHR };
			g.geometry.instances = { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR };
			g.geometry.instances.data.deviceAddress = address;
			return g;
		}

		VkAccelerationStructureBuildGeometryInfoKHR order(VkAccelerationStructureTypeKHR type, VkBuildAccelerationStructureFlagsKHR flags)
		{
			VkAccelerationStructureBuildGeometryInfoKHR i{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
			i.type = type;
			i.flags = flags;
			i.geometryCount = 1;
			return i;
		}

		VkAccelerationStructureBuildSizesInfoKHR size_of(VkAccelerationStructureBuildGeometryInfoKHR info, const VkAccelerationStructureGeometryKHR& g, uint32 count)
		{
			VkAccelerationStructureBuildSizesInfoKHR sizes{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
			info.pGeometries = &g;
			vk.shape_size(device(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &count, &sizes);
			return sizes;
		}

		VkAccelerationStructureKHR create_in(const Buffer& buffer, uint64 offset, uint64 size, VkAccelerationStructureTypeKHR type)
		{
			VkAccelerationStructureCreateInfoKHR ci{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
			ci.buffer = buffer.buffer;
			ci.offset = offset;
			ci.size = size;
			ci.type = type;
			VkAccelerationStructureKHR made = VK_NULL_HANDLE;
			return vk.create_shape(device(), &ci, nullptr, &made) == VK_SUCCESS ? made : VK_NULL_HANDLE;
		}

		class Fingerprint
		{
		  public:
			Fingerprint& add(uint64 v)
			{
				m_value = std::rotl(m_value ^ v * 0xff51afd7ed558ccdull, 29) * 0xc4ceb9fe1a85ec53ull;
				return *this;
			}
			operator uint64() const { return m_value ^ m_value >> 31; }

		  private:
			uint64 m_value = 0x2545f4914f6cdd1dull;
		};

		bool is_wide(Latte::LATTE_VGT_DMA_INDEX_TYPE::E_INDEX_TYPE t)
		{
			using T = Latte::LATTE_VGT_DMA_INDEX_TYPE::E_INDEX_TYPE;
			return t == T::U32_BE || t == T::U32_LE;
		}

		uint64 content_of(const Geometry& g)
		{
			Fingerprint f;
			f.add(g.count).add(g.copies).add(g.solid);
			if (!g.indices)
				return f.add(g.first);
			const size_t bytes = size_t(g.count) * (is_wide(g.type) ? 4 : 2), words = bytes / 8, samples = std::min<size_t>(words, 14);
			const uint8* at = static_cast<const uint8*>(g.indices);
			auto word = [&](size_t offset, size_t length) {
				uint64 v = 0;
				memcpy(&v, at + offset, length);
				f.add(v);
			};
			for (size_t i = 0; i < samples; i++)
				word(i * words / samples * 8, 8);
			word(bytes - std::min<size_t>(bytes, 8), std::min<size_t>(bytes, 8));
			return f.add((uint64)g.type);
		}

		template <typename T, bool swap> std::pair<uint32, uint32> unpack(const void* from, uint32* to, uint32 count)
		{
			const T* in = static_cast<const T*>(from);
			uint32 low = ~0u, high = 0;
			for (uint32 i = 0; i < count; i++)
			{
				const T v = !swap ? in[i] : sizeof(T) == 2 ? (T)__builtin_bswap16((uint16)in[i]) : (T)__builtin_bswap32(in[i]);
				to[i] = v;
				low = std::min<uint32>(low, v);
				high = std::max<uint32>(high, v);
			}
			return { low, high };
		}

		std::pair<uint32, uint32> unpack(const Geometry& g, uint32* to)
		{
			using T = Latte::LATTE_VGT_DMA_INDEX_TYPE::E_INDEX_TYPE;
			switch (g.type)
			{
			case T::U16_BE: return unpack<uint16, true>(g.indices, to, g.count);
			case T::U16_LE: return unpack<uint16, false>(g.indices, to, g.count);
			case T::U32_BE: return unpack<uint32, true>(g.indices, to, g.count);
			default: return unpack<uint32, false>(g.indices, to, g.count);
			}
		}
	}

	uint64 now_recording() { return VulkanRenderer::GetInstance()->GetCurrentCommandBufferId(); }
	bool finished(uint64 commands) { return VulkanRenderer::GetInstance()->HasCommandBufferFinished(commands); }
	void wait_until_finished(uint64 commands)
	{
		if (!finished(commands))
			VulkanRenderer::GetInstance()->WaitCommandBufferFinished(commands);
	}

	void settle(VkCommandBuffer cmd)
	{
		const VkMemoryBarrier all{ VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
		vk.barrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &all, 0, nullptr, 0, nullptr);
	}

	void Tape::play(VkCommandBuffer cmd)
	{
		struct Reel
		{
			VkCommandBuffer cmd;
			std::vector<Step> steps;
		};
		Reel* const reel = new Reel{ cmd, std::move(m_steps) };
		m_steps.clear();
		sheikah_recorder_run([](void* data) {
			const std::unique_ptr<Reel> r(*static_cast<Reel**>(data));
			settle(r->cmd);
			for (const Step& step : r->steps)
			{
				step(r->cmd);
				settle(r->cmd);
			}
		}, &reel, sizeof reel, false);
	}

	bool Buffer::create(uint64 bytes, VkBufferUsageFlags usage, bool from_cpu)
	{
		VkBufferCreateInfo info{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
		info.size = size = bytes;
		info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
		if (vkCreateBuffer(device(), &info, nullptr, &buffer) != VK_SUCCESS)
			return false;
		VkMemoryRequirements needs;
		vkGetBufferMemoryRequirements(device(), buffer, &needs);
		VkPhysicalDeviceMemoryProperties kinds;
		vkGetPhysicalDeviceMemoryProperties(VulkanRenderer::GetInstance()->GetPhysicalDevice(), &kinds);
		constexpr VkMemoryPropertyFlags kWritable = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
		const VkMemoryPropertyFlags wishes[] = { from_cpu ? kWritable | VK_MEMORY_PROPERTY_HOST_CACHED_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, kWritable };
		const VkMemoryAllocateFlagsInfo flags{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, nullptr, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
		for (uint32 wish = 0; wish < (from_cpu ? 2u : 1u) && !memory; wish++)
			for (uint32 kind = 0; kind < kinds.memoryTypeCount && !memory; kind++)
				if ((needs.memoryTypeBits >> kind & 1) && (kinds.memoryTypes[kind].propertyFlags & wishes[wish]) == wishes[wish])
				{
					const VkMemoryAllocateInfo ask{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags, needs.size, kind };
					if (vkAllocateMemory(device(), &ask, nullptr, &memory) != VK_SUCCESS)
						memory = VK_NULL_HANDLE;
				}
		if (!memory || vkBindBufferMemory(device(), buffer, memory, 0) != VK_SUCCESS || (from_cpu && vkMapMemory(device(), memory, 0, VK_WHOLE_SIZE, 0, (void**)&data) != VK_SUCCESS))
		{
			destroy();
			return false;
		}
		const VkBufferDeviceAddressInfo where{ VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, nullptr, buffer };
		address = vk.buffer_address(device(), &where);
		return true;
	}

	void Buffer::destroy()
	{
		vkDestroyBuffer(device(), buffer, nullptr);
		vkFreeMemory(device(), memory, nullptr);
		*this = {};
	}

	void Pool::setup(uint64 chunk_size, uint64 most, VkBufferUsageFlags usage, bool from_cpu)
	{
		m_chunk_size = m_top = chunk_size;
		m_most = most;
		m_usage = usage;
		m_from_cpu = from_cpu;
	}

	std::optional<Pool::Piece> Pool::take(uint64 size)
	{
		size = std::max<uint64>(size, 256);
		size = aligned(size, std::max<uint64>(std::bit_floor(size) / 4, 256));
		for (auto it = m_free.lower_bound(size); it != m_free.end() && it->first <= size * 2; ++it)
			if (!it->second.empty())
			{
				const Piece piece = it->second.back();
				it->second.pop_back();
				return piece;
			}
		if (size > m_chunk_size)
			return std::nullopt;
		if (m_top + size > m_chunk_size)
		{
			Buffer chunk;
			if (total() + m_chunk_size > m_most || !chunk.create(m_chunk_size, m_usage, m_from_cpu))
				return std::nullopt;
			if (m_chunk_size - m_top >= 256)
				give({ (uint32)m_chunks.size() - 1, m_top, m_chunk_size - m_top });
			m_chunks.push_back(chunk);
			m_top = 0;
		}
		const Piece piece{ (uint32)m_chunks.size() - 1, m_top, size };
		m_top += size;
		return piece;
	}

	void Pool::clear()
	{
		for (Buffer& b : m_chunks)
			b.destroy();
		m_chunks.clear();
		m_free.clear();
		m_top = m_chunk_size;
	}

	void Shapes::close()
	{
		auto drop = [](const std::unique_ptr<Shape>& s) {
			if (s && s->handle)
				vk.destroy_shape(device(), s->handle, nullptr);
		};
		for (auto& [key, family] : m_families)
			for (const auto& s : family.shapes)
				drop(s);
		for (const Grave& g : m_graves)
			drop(g.shape);
		m_families.clear();
		m_graves.clear();
		m_waiting.clear();
		if (m_scene)
			vk.destroy_shape(device(), std::exchange(m_scene, VK_NULL_HANDLE), nullptr);
		m_bodies.clear();
		m_indices.clear();
		for (Buffer* b : { &m_places, &m_old_places, &m_scratch, &m_scene_body })
			b->destroy();
		for (Buffer& b : m_instances)
			b.destroy();
		m_built = m_full = false;
		m_cursor = 0;
	}

	bool Shapes::setup(uint32 scratch_alignment)
	{
		constexpr VkBufferUsageFlags kRead = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, kHold = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;
		m_alignment = std::max<uint64>(m_alignment, scratch_alignment);
		VkPhysicalDeviceMemoryProperties kinds;
		vkGetPhysicalDeviceMemoryProperties(VulkanRenderer::GetInstance()->GetPhysicalDevice(), &kinds);
		uint64 video = 0;
		for (uint32 i = 0; i < kinds.memoryHeapCount; i++)
			if (kinds.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
				video = std::max<uint64>(video, kinds.memoryHeaps[i].size);
		m_bodies.setup(128 * kMega, std::clamp(video / 7, 512 * kMega, 1536 * kMega), kHold, false);
		m_indices.setup(64 * kMega, 256 * kMega, kRead, true);

		const auto sizes = size_of(order(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR), instances_at(0), kMostInstances);
		if (sizes.buildScratchSize + m_alignment > kScratchSize || !m_scene_body.create(sizes.accelerationStructureSize, kHold, false) ||
			!m_places.create(64 * kMega, kRead | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false) || !m_scratch.create(kScratchSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false))
			return false;
		for (Buffer& b : m_instances)
			if (!b.create(kMostInstances * sizeof(VkAccelerationStructureInstanceKHR), kRead, true))
				return false;
		m_scene = create_in(m_scene_body, 0, sizes.accelerationStructureSize, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR);
		return m_scene != VK_NULL_HANDLE;
	}

	void Shapes::release(Shape& shape)
	{
		vk.destroy_shape(device(), shape.handle, nullptr);
		m_bodies.give(shape.body);
		m_indices.give(shape.indices);
	}

	void Shapes::bury(std::unique_ptr<Shape> shape)
	{
		if (shape)
			m_graves.push_back({ now_recording(), std::move(shape) });
	}

	void Shapes::forget_unused(uint32 frames, size_t families)
	{
		const size_t buckets = m_families.bucket_count();
		std::vector<uint64> empty;
		for (size_t i = 0; i < std::min(families, buckets); i++)
		{
			m_cursor = (m_cursor + 1) % buckets;
			for (auto it = m_families.begin(m_cursor); it != m_families.end(m_cursor); ++it)
			{
				auto& shapes = it->second.shapes;
				while (!shapes.empty() && m_frame - shapes.back()->used_frame > frames)
				{
					bury(std::move(shapes.back()));
					shapes.pop_back();
				}
				if (shapes.empty())
					empty.push_back(it->first);
			}
		}
		for (const uint64 key : empty)
			m_families.erase(key);
	}

	void Shapes::begin(uint32 frame, uint32 slot)
	{
		m_frame = frame;
		m_slot = slot;
		std::erase_if(m_graves, [this](Grave& grave) {
			if (!finished(grave.commands))
				return false;
			release(*grave.shape);
			return true;
		});
		if (m_old_places.buffer && finished(m_old_places_commands))
			m_old_places.destroy();
		if (m_places_wanted * kPlaceSize > m_places.size && !m_old_places.buffer && m_places.size < 256 * kMega)
		{
			Buffer bigger;
			const uint64 size = std::min(aligned(m_places_wanted * kPlaceSize * 5 / 4, 16 * kMega), 256 * kMega);
			if (bigger.create(size, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false))
			{
				m_old_places = std::exchange(m_places, bigger);
				m_old_places_commands = now_recording();
				logf("rt: %llu MB for places", (unsigned long long)(size / kMega));
			}
		}
		if (std::exchange(m_full, false))
		{
			logf("rt: %llu MB of shapes in use, dropping the ones out of sight", (unsigned long long)(m_bodies.total() / kMega));
			forget_unused(3, ~size_t(0));
		}
		else
			forget_unused(300, 256);
		m_waiting.clear();
		m_next_place = m_instance_count = 0;
		m_places_wanted = m_caster_total = m_caster_missing = 0;
		m_built = false;
	}

	std::unique_ptr<Shape> Shapes::create(const Geometry& g, uint64 content)
	{
		const uint32 all = g.count * g.copies;
		const std::optional<Pool::Piece> indices = m_indices.take(uint64(all) * 4);
		if (!indices)
		{
			m_full = true;
			return nullptr;
		}
		auto shape = std::make_unique<Shape>();
		uint32* const to = reinterpret_cast<uint32*>(m_indices.buffer(*indices).data + indices->offset);
		uint32 span = g.count;
		if (g.indices)
		{
			const auto [low, high] = unpack(g, to);
			shape->lowest = low;
			span = high - low + 1;
		}
		if (uint64(span) * g.copies > kMostSpan)
		{
			m_indices.give(*indices);
			return nullptr;
		}
		for (uint32 i = 0; i < g.count; i++)
			to[i] = g.indices ? to[i] - shape->lowest : i;
		for (uint32 i = g.count; i < all; i++)
			to[i] = to[i - g.count] + span;
		shape->indices = *indices;
		shape->content = content;
		shape->solid = g.solid;
		shape->step = span;
		shape->places = span * g.copies;
		shape->triangles = all / 3;
		const auto sizes = size_of(order(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, kShapeFlags), triangles_of(*shape), shape->triangles);
		const std::optional<Pool::Piece> body = m_bodies.take(sizes.accelerationStructureSize);
		if (body)
			shape->handle = create_in(m_bodies.buffer(*body), body->offset, sizes.accelerationStructureSize, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR);
		if (!shape->handle)
		{
			m_full |= !body;
			if (body)
				m_bodies.give(*body);
			m_indices.give(*indices);
			return nullptr;
		}
		shape->body = *body;
		shape->build_scratch = aligned(sizes.buildScratchSize, m_alignment);
		shape->update_scratch = aligned(sizes.updateScratchSize, m_alignment);
		const VkAccelerationStructureDeviceAddressInfoKHR where{ VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, nullptr, shape->handle };
		shape->address = vk.shape_address(device(), &where);
		return shape;
	}

	Placed* Shapes::place(const Geometry& g, bool caster)
	{
		const uint32 triangles = g.count / 3 * g.copies;
		m_caster_total += caster ? triangles : 0;
		auto missing = [&]() -> Placed* {
			m_caster_missing += caster ? triangles : 0;
			return nullptr;
		};
		if (m_waiting.size() >= kMostInstances)
			return missing();
		Family& family = m_families[g.identity];
		if (std::exchange(family.frame, m_frame) != m_frame)
			family.used = 0;
		if (family.used == family.shapes.size())
			family.shapes.emplace_back();
		std::unique_ptr<Shape>& shape = family.shapes[family.used];
		if (const uint64 content = content_of(g); !shape || shape->content != content)
		{
			std::unique_ptr<Shape> fresh = create(g, content);
			if (!fresh)
			{
				if (!shape)
					family.shapes.pop_back();
				return missing();
			}
			bury(std::exchange(shape, std::move(fresh)));
		}
		family.used++;
		shape->used_frame = m_frame;
		m_places_wanted += shape->places;
		if (uint64(m_next_place) + shape->places > room())
			return missing();
		m_waiting.push_back({ shape.get(), m_next_place, caster });
		m_next_place += shape->places;
		return &m_waiting.back();
	}

	bool Shapes::build(Tape& tape)
	{
		if (m_waiting.empty())
			return m_built;
		struct Work
		{
			std::vector<VkAccelerationStructureGeometryKHR> geometry;
			std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
			std::vector<VkAccelerationStructureBuildGeometryInfoKHR> orders;
		};
		auto work = std::make_shared<Work>();
		const uint64 scratch = aligned(m_scratch.address, m_alignment), scratch_end = m_scratch.address + m_scratch.size;
		uint64 next = scratch;
		uint32 fresh = 0, renewed = 0;
		auto* const instances = reinterpret_cast<VkAccelerationStructureInstanceKHR*>(m_instances[m_slot].data);
		for (const auto& [shape, at, caster] : m_waiting)
		{
			if (shape->placed_frame == m_frame || m_instance_count >= kMostInstances)
				continue;
			const bool late = fresh && fresh + shape->triangles > kNewTriangles;
			const bool renew = !shape->ready || (shape->updates > kStale && !late && renewed < kRenewTriangles);
			const uint64 needs = renew ? shape->build_scratch : shape->update_scratch;
			if ((!shape->ready && late) || next + needs > scratch_end)
			{
				m_caster_missing += caster ? shape->triangles : 0;
				continue;
			}
			fresh += renew ? shape->triangles : 0;
			renewed += renew && shape->ready ? shape->triangles : 0;
			VkAccelerationStructureBuildGeometryInfoKHR o = order(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, kShapeFlags);
			o.mode = renew ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR : VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
			o.srcAccelerationStructure = renew ? VK_NULL_HANDLE : shape->handle;
			o.dstAccelerationStructure = shape->handle;
			o.scratchData.deviceAddress = next;
			next += needs;
			VkAccelerationStructureGeometryKHR g = triangles_of(*shape);
			g.geometry.triangles.vertexData.deviceAddress = m_places.address + at * kPlaceSize;
			g.geometry.triangles.indexData.deviceAddress = m_indices.buffer(shape->indices).address + shape->indices.offset;
			work->orders.push_back(o);
			work->geometry.push_back(g);
			work->ranges.push_back({ shape->triangles, 0, 0, 0 });
			shape->updates = renew ? 0 : shape->updates + 1;
			shape->ready = true;
			shape->placed_frame = m_frame;

			VkAccelerationStructureInstanceKHR instance{};
			for (int i = 0; i < 3; i++)
				instance.transform.matrix[i][i] = 1;
			instance.mask = caster ? 2 : 1;
			instance.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
			instance.accelerationStructureReference = shape->address;
			instances[m_instance_count++] = instance;
		}
		m_waiting.clear();
		if (!work->orders.empty())
			tape.add([work](VkCommandBuffer cmd) {
				std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> ranges(work->orders.size());
				for (size_t i = 0; i < ranges.size(); i++)
				{
					work->orders[i].pGeometries = &work->geometry[i];
					ranges[i] = &work->ranges[i];
				}
				vk.build(cmd, (uint32)ranges.size(), work->orders.data(), ranges.data());
			});
		tape.add([scene = m_scene, from = m_instances[m_slot].address, count = m_instance_count, scratch](VkCommandBuffer cmd) {
			const VkAccelerationStructureGeometryKHR g = instances_at(from);
			VkAccelerationStructureBuildGeometryInfoKHR o = order(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR);
			o.dstAccelerationStructure = scene;
			o.pGeometries = &g;
			o.scratchData.deviceAddress = scratch;
			const VkAccelerationStructureBuildRangeInfoKHR range{ count };
			const VkAccelerationStructureBuildRangeInfoKHR* const ranges = &range;
			vk.build(cmd, 1, &o, &ranges);
		});
		m_built = true;
		return true;
	}
}
