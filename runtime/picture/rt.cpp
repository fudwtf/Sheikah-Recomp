#include "rt.h"
#include "rt_shaders.h"
#include "rt_shapes.h"
#include "rt_text.h"

#include "Cafe/HW/Latte/Core/FetchShader.h"
#include "Cafe/HW/Latte/Core/LatteAsyncCommands.h"
#include "Cafe/HW/Latte/Core/LatteShader.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/CachedFBOVk.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureViewVk.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/LatteTextureVk.h"

#include "core/bridge.h"
#include "menu/ui.h"

#include <glslang/Public/ShaderLang.h>
#include <glslang/SPIRV/GlslangToSpv.h>

#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <numeric>

#include "util/containers/flat_hash_map.hpp"

extern ska::flat_hash_map<uint64, LatteDecompilerShader*> sPixelShaders;

using sheikah_vk::Image;

bool g_sheikahRt = false;
static bool s_remade = false;
extern uint32 g_sheikahPresents;
const TBuiltInResource* sheikah_shader_limits();

namespace
{
	constexpr uint32 kNever = ~0u;
	constexpr uint64 kTextVersion = 0x7273686b00030000ull, kSceneCopy = 0x10584c6fc5857351ull;
	constexpr uint32 kCells = 1u << 22;
	constexpr VkFormat kColour = VK_FORMAT_R16G16B16A16_SFLOAT;

	bool s_possible = false, s_working = false;
	uint32 s_scratch_alignment = 256;

	struct Choice
	{
		bool on = false, shadows = false, mirror = false, shine = false, bounce = false, memory = false;
		bool full_size = false;

		static Choice now()
		{
			const Settings& s = settings();
			return { s.rt, s.rt_shadows, s.rt_reflections, s.rt_opaque, s.rt_indirect, s.rt_offscreen, s.rt_resolution != 0 };
		}
		bool reflects() const { return mirror || shine; }
		bool colours() const { return reflects() || bounce; }
		uint32 bits() const { return shadows | mirror << 1 | shine << 2 | bounce << 3 | full_size << 4; }
		bool operator==(const Choice&) const = default;
	} s_choice;

	bool in_use(const Choice& c) { return c.on && (c.shadows || c.colours()); }
	std::atomic<bool> s_using{ false };

	using Vec = std::array<double, 3>;
	Vec operator-(const Vec& a, const Vec& b) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
	double dot(const Vec& a, const Vec& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
	Vec cross(const Vec& a, const Vec& b) { return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] }; }

	struct Mat
	{
		std::array<float, 16> v{};
		float& at(int row, int column) { return v[column * 4 + row]; }
	};

	struct CameraBlock
	{
		static constexpr uint32 kFloats = 44, kLens = 28;
		std::array<float, kFloats> raw;

		Vec axis(int i) const { return { raw[i * 4], raw[i * 4 + 1], raw[i * 4 + 2] }; }
		double shift(int i) const { return raw[i * 4 + 3]; }
		double lens(int row, int column) const { return raw[kLens + row * 4 + column]; }
		bool sane() const
		{
			if (!std::all_of(raw.begin(), raw.end(), [](float f) { return std::isfinite(f); }))
				return false;
			const Vec x = axis(0), y = axis(1), z = axis(2);
			auto unit = [](double v) { return std::abs(std::abs(v) - 1) < 0.0015; };
			return unit(dot(x, x)) && unit(dot(y, y)) && unit(dot(cross(x, y), z));
		}
	};

	struct Eye
	{
		std::array<Vec, 3> axes{};
		Vec at{};
		std::array<double, 16> lens{};
		uint32 frame = kNever - 9;

		void look(const CameraBlock& c)
		{
			at = {};
			for (int i = 0; i < 3; i++)
			{
				axes[i] = c.axis(i);
				for (int k = 0; k < 3; k++)
					at[k] -= axes[i][k] * c.shift(i);
			}
			for (int i = 0; i < 16; i++)
				lens[i] = c.lens(i / 4, i % 4);
		}
	};

	Mat clip_to_place(const Eye& eye, const std::array<std::array<double, 4>, 3>& clip_to_view, const Vec& origin)
	{
		Mat m;
		const Vec shift = eye.at - origin;
		for (int k = 0; k < 3; k++)
		{
			for (int column = 0; column < 4; column++)
				m.at(k, column) = float(eye.axes[0][k] * clip_to_view[0][column] + eye.axes[1][k] * clip_to_view[1][column] + eye.axes[2][k] * clip_to_view[2][column]);
			m.at(3, k) = float(shift[k]);
		}
		return m;
	}

	Mat place_to_clip(const Eye& eye, const Vec& origin)
	{
		double view[4][4]{};
		const Vec shift = origin - eye.at;
		for (int i = 0; i < 3; i++)
		{
			std::copy(eye.axes[i].begin(), eye.axes[i].end(), view[i]);
			view[i][3] = dot(eye.axes[i], shift);
		}
		view[3][3] = 1;
		Mat m;
		for (int row = 0; row < 4; row++)
			for (int column = 0; column < 4; column++)
			{
				double sum = 0;
				for (int k = 0; k < 4; k++)
					sum += eye.lens[row * 4 + k] * view[k][column];
				m.at(row, column) = float(sum);
			}
		return m;
	}

	class Cameras
	{
	  public:
		void begin(uint32 frame)
		{
			if (m_eye.frame == m_frame && m_frame != kNever)
				m_past = m_eye;
			m_frame = frame;
			m_has_origin = m_has_sun = false;
			m_last[0].reset();
			m_last[1].reset();
			m_main.reset();
		}

		std::optional<Mat> matrix(LatteDecompilerShader* vs, bool caster, bool may_borrow)
		{
			const std::optional<CameraBlock> block = find(vs, caster);
			if (!block)
				return may_borrow ? m_main : std::nullopt;
			auto& last = m_last[caster];
			if (last && last->first.raw == block->raw)
				return last->second;
			const std::optional<Mat> made = caster ? from_sun(*block) : from_eye(*block);
			if (made)
				last.emplace(*block, *made);
			return made;
		}

		bool ready() const { return m_main.has_value(); }
		bool has_sun() const { return m_has_sun; }
		bool has_past() const { return m_frame - m_past.frame <= 2; }
		const Mat& main() const { return *m_main; }
		const Eye& eye() const { return m_eye; }
		const Eye& past() const { return m_past; }
		const Vec& origin() const { return m_origin; }
		const Vec& sun() const { return m_sun; }

	  private:
		struct Spot
		{
			uint32 block = 0, frame = kNever;
			std::optional<uint32> camera;
		};

		static uint32 word(uint32 address) { return *reinterpret_cast<const uint32*>(memory_base + address); }
		static std::optional<CameraBlock> read(uint32 address)
		{
			CameraBlock c;
			memcpy(c.raw.data(), memory_base + address, sizeof c.raw);
			return c.sane() ? std::optional(c) : std::nullopt;
		}

		std::optional<CameraBlock> find(LatteDecompilerShader* vs, bool caster)
		{
			constexpr uint32 kSize = CameraBlock::kFloats * 4;
			const std::array<uint32, 4> ending = { 0, 0, std::bit_cast<uint32>(caster ? 0.0f : -1.0f), std::bit_cast<uint32>(caster ? 1.0f : 0.0f) };
			for (const auto& use : vs->list_quickBufferList)
			{
				const uint32* const reg = LatteGPUState.contextRegister + mmSQ_VTX_UNIFORM_BLOCK_START + use.index * 7;
				const uint32 block = reg[0], length = std::min(reg[1] + 1, 4096u);
				if (block < 0x10000000u || block >= g_mem2_end)
					continue;
				Spot& spot = m_spots[caster][(block >> 8) * 0x9e3779b1u >> 20];
				if (spot.block == block && spot.frame == m_frame)
				{
					if (spot.camera)
						if (const auto c = read(*spot.camera))
							return c;
					continue;
				}
				spot = { block, m_frame, std::nullopt };
				for (uint32 at = block; at + kSize <= block + length; at += 16)
				{
					const uint32 last = at + kSize - 16;
					if (word(last + 12) != ending[3] || word(last + 8) != ending[2] || word(last) != 0 || word(last + 4) != 0)
						continue;
					if (const auto c = read(at))
					{
						spot.camera = at;
						return c;
					}
				}
			}
			return std::nullopt;
		}

		std::optional<Mat> from_eye(const CameraBlock& c)
		{
			const double fx = c.lens(0, 0), fy = c.lens(1, 1);
			if (!fx || !fy || c.lens(0, 1) || c.lens(0, 3) || c.lens(1, 0) || c.lens(1, 3))
				return std::nullopt;
			const bool first = !m_main;
			if (first)
			{
				m_eye.look(c);
				m_eye.frame = m_frame;
				if (!std::exchange(m_has_origin, true))
					m_origin = m_eye.at;
			}
			const Mat m = clip_to_place(m_eye, { { { 1 / fx, 0, 0, c.lens(0, 2) / fx }, { 0, 1 / fy, 0, c.lens(1, 2) / fy }, { 0, 0, 0, -1 } } }, m_origin);
			if (first)
				m_main = m;
			return m;
		}

		std::optional<Mat> from_sun(const CameraBlock& c)
		{
			const Vec a{ c.lens(0, 0), c.lens(0, 1), c.lens(0, 2) }, b{ c.lens(1, 0), c.lens(1, 1), c.lens(1, 2) }, d{ c.lens(2, 0), c.lens(2, 1), c.lens(2, 2) };
			const Vec bd = cross(b, d), da = cross(d, a), ab = cross(a, b);
			const double size = dot(a, bd);
			if (std::abs(size) < 1e-18)
				return std::nullopt;
			if (!m_has_origin)
			{
				if (!has_past())
					return std::nullopt;
				m_origin = m_past.at;
				m_has_origin = true;
			}
			std::array<std::array<double, 4>, 3> back;
			for (int k = 0; k < 3; k++)
			{
				back[k] = { bd[k] / size, da[k] / size, ab[k] / size, 0 };
				for (int i = 0; i < 3; i++)
					back[k][3] -= back[k][i] * c.lens(i, 3);
			}
			Eye from;
			from.look(c);
			if (!std::exchange(m_has_sun, true))
				m_sun = from.axes[2];
			return clip_to_place(from, back, m_origin);
		}

		uint32 m_frame = kNever;
		Eye m_eye, m_past;
		Vec m_origin{}, m_sun{};
		bool m_has_origin = false, m_has_sun = false;
		std::optional<Mat> m_main;
		std::optional<std::pair<CameraBlock, Mat>> m_last[2];
		Spot m_spots[2][4096];
	};

	struct World
	{
		Mat to_place, past_view;
		float axes[3][4], eye[4], origin[4], sun[4], lens[4];
		sint32 full[4], how[4];
	};
	static_assert(sizeof(World) == 272);

	struct Draw
	{
		Mat to_place;
		uint64 places;
		uint32 room;
		sint32 base, step;
	};
	static_assert(offsetof(Draw, step) + 4 == kSheikahRtPush);

	struct Read
	{
		VkImageView view = VK_NULL_HANDLE;
		VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL;
		VkSampler sampler = VK_NULL_HANDLE;
	};

	enum Job
	{
		SunTrace,
		SunSettle,
		SunNear,
		SunWide,
		MirrorTrace,
		MirrorSettle,
		BounceTrace,
		BounceSettle,
		BounceSpread,
		KeepScene,
		Jobs
	};

	class Painter
	{
	  public:
		bool setup()
		{
			constexpr VkDescriptorType kRead = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kWrite = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
			const std::vector<VkDescriptorType> types = { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kRead, kRead, kRead, kRead, kRead, kRead,
				kWrite, kWrite, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER };
			constexpr uint32 kSets = Jobs * rt::kSlots;
			const VkDescriptorPoolSize sizes[] = { { types[0], kSets }, { types[1], kSets }, { kRead, kSets * 6 + 4 * kReadSets }, { kWrite, kSets * 2 }, { types[10], kSets } };
			VkDescriptorPoolCreateInfo pool{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
			pool.maxSets = kSets + kReadSets;
			pool.poolSizeCount = (uint32)std::size(sizes);
			pool.pPoolSizes = sizes;
			if (vkCreateDescriptorPool(sheikah_vk::device(), &pool, nullptr, &m_pool) != VK_SUCCESS)
				return false;
			m_set_layout = set_layout(types, VK_SHADER_STAGE_COMPUTE_BIT);
			const VkPushConstantRange push{ VK_SHADER_STAGE_COMPUTE_BIT, 0, 16 };
			VkPipelineLayoutCreateInfo layout{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
			layout.setLayoutCount = layout.pushConstantRangeCount = 1;
			layout.pSetLayouts = &m_set_layout;
			layout.pPushConstantRanges = &push;
			vkCreatePipelineLayout(sheikah_vk::device(), &layout, nullptr, &m_layout);
			nearest = sheikah_vk::make_sampler(VK_FILTER_NEAREST);
			linear = sheikah_vk::make_sampler(VK_FILTER_LINEAR);
			for (auto& slot : m_sets)
				for (VkDescriptorSet& set : slot)
					if (!(set = take(m_set_layout)))
						return false;
			for (VkDescriptorSet& set : m_read_sets)
				if (!(set = take(read_layout(false))))
					return false;
			return prepare();
		}

		bool prepare()
		{
			const Choice& c = s_choice;
			struct Recipe
			{
				Job job;
				bool wanted;
				const char *defines, *body;
			};
			const Recipe recipes[] = {
				{ SunTrace, c.shadows, "", kRtSun },
				{ SunSettle, c.shadows, "#define SUN 1\n", kRtSettle },
				{ SunNear, c.shadows, "#define SUN 1\n", kRtSpread },
				{ MirrorTrace, c.reflects(), "", kRtMirror },
				{ MirrorSettle, c.reflects(), "#define MOST 6.0\n#define LOOSE 1.5\n", kRtSettle },
				{ BounceTrace, c.bounce, "", kRtBounce },
				{ BounceSettle, c.bounce, "#define COUNTED 1\n#define MOST 24.0\n#define LOOSE 2.5\n", kRtSettle },
				{ BounceSpread, c.bounce, "", kRtSpread },
				{ KeepScene, c.colours(), "", kRtKeep },
			};
			for (const Recipe& r : recipes)
				if (r.wanted && !m_pipelines[r.job] && !(m_pipelines[r.job] = compile(std::string(kRtShared) + r.defines + r.body)))
				{
					logf("rt: step %d could not be compiled", (int)r.job);
					return false;
				}
			m_pipelines[SunWide] = m_pipelines[SunNear];
			return true;
		}

		struct Input
		{
			std::array<Read, 6> reads;
			const Image *result = nullptr, *second = nullptr;
			sint32 pass[2]{};
		};

		void paint(rt::Tape& tape, Job job, uint32 slot, VkAccelerationStructureKHR scene, const rt::Buffer& world, const rt::Buffer& memory, const Input& in)
		{
			const VkDescriptorSet set = m_sets[slot][job];
			std::vector<VkWriteDescriptorSet> writes;
			std::array<VkDescriptorImageInfo, 8> images;
			auto write = [&](uint32 binding, VkDescriptorType type) -> VkWriteDescriptorSet& {
				VkWriteDescriptorSet& w = writes.emplace_back(VkWriteDescriptorSet{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET });
				w.dstSet = set;
				w.dstBinding = binding;
				w.descriptorCount = 1;
				w.descriptorType = type;
				return w;
			};
			writes.reserve(11);
			VkWriteDescriptorSetAccelerationStructureKHR top{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR, nullptr, 1, &scene };
			const VkDescriptorBufferInfo uniform{ world.buffer, 0, sizeof(World) }, cells{ memory.buffer, 0, VK_WHOLE_SIZE };
			write(0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR).pNext = &top;
			write(1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER).pBufferInfo = &uniform;
			for (uint32 i = 0; i < 6; i++)
				if (const Read& r = in.reads[i]; r.view)
				{
					images[i] = { r.sampler ? r.sampler : nearest, r.view, r.layout };
					write(2 + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER).pImageInfo = &images[i];
				}
			uint32 next = 6;
			for (const Image* target : { in.result, in.second })
			{
				const uint32 at = next++;
				images[at] = { VK_NULL_HANDLE, (target ? target : in.result)->view, VK_IMAGE_LAYOUT_GENERAL };
				write(2 + at, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE).pImageInfo = &images[at];
			}
			if (memory.buffer)
				write(10, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &cells;
			vkUpdateDescriptorSets(sheikah_vk::device(), (uint32)writes.size(), writes.data(), 0, nullptr);
			tape.add([=, layout = m_layout, pipeline = m_pipelines[job], w = in.result->w, h = in.result->h, a = in.pass[0], b = in.pass[1]](VkCommandBuffer cmd) {
				const sint32 pass[4] = { a, b, 0, 0 };
				rt::vk.pipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
				rt::vk.sets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
				rt::vk.push(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pass, pass);
				rt::vk.dispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
			});
		}

		void show(VkCommandBuffer cmd, VkPipelineLayout layout, const std::array<VkImageView, 4>& views)
		{
			if (views != m_shown)
			{
				m_shown = views;
				m_read_set = (m_read_set + 1) % kReadSets;
				VkDescriptorImageInfo images[4];
				VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
				for (uint32 i = 0; i < 4; i++)
					images[i] = { linear, views[i], VK_IMAGE_LAYOUT_GENERAL };
				write.dstSet = m_read_sets[m_read_set];
				write.descriptorCount = 1;
				write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				for (uint32 i = 0; i < 4; i++)
				{
					write.dstBinding = i;
					write.pImageInfo = &images[i];
					vkUpdateDescriptorSets(sheikah_vk::device(), 1, &write, 0, nullptr);
				}
			}
			vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 3, 1, &m_read_sets[m_read_set], 0, nullptr);
		}

		static VkDescriptorSetLayout read_layout(bool empty)
		{
			static const std::array<VkDescriptorSetLayout, 2> layouts = {
				set_layout(std::vector<VkDescriptorType>(4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER), VK_SHADER_STAGE_FRAGMENT_BIT),
				set_layout({}, VK_SHADER_STAGE_FRAGMENT_BIT),
			};
			return layouts[empty];
		}

		VkSampler nearest = VK_NULL_HANDLE, linear = VK_NULL_HANDLE;

	  private:
		static constexpr uint32 kReadSets = 48;

		static VkDescriptorSetLayout set_layout(const std::vector<VkDescriptorType>& types, VkShaderStageFlags stage)
		{
			std::vector<VkDescriptorSetLayoutBinding> bindings;
			for (const VkDescriptorType type : types)
				bindings.push_back({ (uint32)bindings.size(), type, 1, stage, nullptr });
			const VkDescriptorSetLayoutCreateInfo info{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, (uint32)bindings.size(), bindings.data() };
			VkDescriptorSetLayout made = VK_NULL_HANDLE;
			vkCreateDescriptorSetLayout(sheikah_vk::device(), &info, nullptr, &made);
			return made;
		}

		VkDescriptorSet take(VkDescriptorSetLayout layout) const
		{
			const VkDescriptorSetAllocateInfo ask{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, m_pool, 1, &layout };
			VkDescriptorSet set = VK_NULL_HANDLE;
			return vkAllocateDescriptorSets(sheikah_vk::device(), &ask, &set) == VK_SUCCESS ? set : VK_NULL_HANDLE;
		}

		VkPipeline compile(const std::string& text) const
		{
			const char* const lines = text.c_str();
			glslang::TShader shader(EShLangCompute);
			shader.setStrings(&lines, 1);
			shader.setEnvInput(glslang::EShSourceGlsl, EShLangCompute, glslang::EShClientVulkan, 100);
			shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_2);
			shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_4);
			constexpr auto kRules = EShMessages(EShMsgSpvRules | EShMsgVulkanRules);
			glslang::TProgram program;
			program.addShader(&shader);
			if (!shader.parse(sheikah_shader_limits(), 460, false, kRules) || !program.link(kRules))
			{
				logf("rt: %s", shader.getInfoLog());
				return VK_NULL_HANDLE;
			}
			std::vector<uint32> code;
			glslang::SpvOptions options;
			options.disableOptimizer = false;
			glslang::GlslangToSpv(*program.getIntermediate(EShLangCompute), code, &options);
			const VkShaderModuleCreateInfo info{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, code.size() * sizeof(uint32), code.data() };
			VkComputePipelineCreateInfo pipeline{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
			pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
			pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
			pipeline.stage.pName = "main";
			pipeline.layout = m_layout;
			VkPipeline made = VK_NULL_HANDLE;
			if (vkCreateShaderModule(sheikah_vk::device(), &info, nullptr, &pipeline.stage.module) != VK_SUCCESS)
				return made;
			rt::vk.create_pipeline(sheikah_vk::device(), VK_NULL_HANDLE, 1, &pipeline, nullptr, &made);
			vkDestroyShaderModule(sheikah_vk::device(), pipeline.stage.module, nullptr);
			return made;
		}

		VkDescriptorPool m_pool = VK_NULL_HANDLE;
		VkDescriptorSetLayout m_set_layout = VK_NULL_HANDLE;
		VkPipelineLayout m_layout = VK_NULL_HANDLE;
		std::array<std::array<VkDescriptorSet, Jobs>, rt::kSlots> m_sets{};
		std::array<VkDescriptorSet, kReadSets> m_read_sets{};
		std::array<VkPipeline, Jobs> m_pipelines{};
		std::array<VkImageView, 4> m_shown{};
		uint32 m_read_set = 0;
	};

	class Pictures
	{
	  public:
		struct Sun
		{
			Image raw, turns[2], part, done;
		} sun;
		struct Mirror
		{
			Image raw, turns[2], shine;
		} mirror;
		struct Bounce
		{
			Image raw, turns[2], done;
		} bounce;
		Image past, nothing;

		bool fit(rt::Tape& tape, uint32 w, uint32 h)
		{
			if (w == m_w && h == m_h)
				return true;
			if (std::exchange(m_next, { w, h }) != std::pair(w, h))
				return false;
			const uint32 half_w = (w + 1) / 2, half_h = (h + 1) / 2, mw = s_choice.full_size ? w : half_w, mh = s_choice.full_size ? h : half_h;
			auto remake = [&](bool wanted, uint32 iw, uint32 ih, std::initializer_list<Image*> images) {
				for (Image* i : images)
				{
					retire(*i);
					if (wanted)
						make(tape, *i, iw, ih);
				}
			};
			remake(s_choice.shadows, half_w, half_h, { &sun.raw, &sun.turns[0], &sun.turns[1], &sun.part, &sun.done });
			remake(s_choice.reflects(), mw, mh, { &mirror.raw, &mirror.turns[0], &mirror.turns[1], &mirror.shine });
			remake(s_choice.bounce, half_w, half_h, { &bounce.raw, &bounce.turns[0], &bounce.turns[1], &bounce.done });
			remake(s_choice.colours(), w, h, { &past });
			m_w = w;
			m_h = h;
			made++;
			return true;
		}

		bool make(rt::Tape& tape, Image& i, uint32 w, uint32 h)
		{
			if (!sheikah_vk::make_image(i, w, h, kColour, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT))
			{
				logf("rt: no video memory for a %ux%u picture", w, h);
				sheikah_vk::destroy(i);
				s_working = false;
				return false;
			}
			tape.add([image = i.image](VkCommandBuffer cmd) {
				VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
				b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
				b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
				b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				b.image = image;
				b.subresourceRange = kWhole;
				rt::vk.barrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
			});
			empty(tape, i);
			return true;
		}

		static void empty(rt::Tape& tape, const Image& i)
		{
			if (i.image)
				tape.add([image = i.image](VkCommandBuffer cmd) {
					const VkClearColorValue zero{};
					rt::vk.clear(cmd, image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &kWhole);
				});
		}

		void begin()
		{
			std::erase_if(m_old, [](auto& entry) {
				if (!rt::finished(entry.second))
					return false;
				sheikah_vk::destroy(entry.first);
				return true;
			});
		}

		void drop()
		{
			for (Image* i : { &sun.raw, &sun.turns[0], &sun.turns[1], &sun.part, &sun.done, &mirror.raw, &mirror.turns[0], &mirror.turns[1], &mirror.shine,
					&bounce.raw, &bounce.turns[0], &bounce.turns[1], &bounce.done, &past })
				retire(*i);
			m_w = m_h = 0;
			made++;
		}

		uint32 made = 0;

	  private:
		static constexpr VkImageSubresourceRange kWhole{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
		void retire(Image& i)
		{
			if (i.image)
				m_old.emplace_back(std::exchange(i, {}), rt::now_recording());
		}
		uint32 m_w = 0, m_h = 0;
		std::pair<uint32, uint32> m_next{};
		std::vector<std::pair<Image, uint64>> m_old;
	};

	class Light
	{
	  public:
		bool setup()
		{
			if (!m_shapes.setup(s_scratch_alignment) || !m_painter.setup() || !m_pictures.make(m_first, m_pictures.nothing, 1, 1))
				return false;
			for (rt::Buffer& b : m_world)
				if (!b.create(sizeof(World), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true))
					return false;
			m_open = true;
			if (!make_memory(m_first))
				return false;
			tell();
			return true;
		}

		bool change()
		{
			m_pictures.drop();
			m_screen = {};
			m_kept = m_seen = false;
			m_stage = Stage::Kept;
			if (!s_using)
			{
				logf("rt: off");
				m_last_use = rt::now_recording();
				return true;
			}
			if (!m_open && !m_shapes.setup(s_scratch_alignment))
			{
				m_shapes.close();
				return false;
			}
			m_open = true;
			if (!m_painter.prepare() || !make_memory(m_first))
				return false;
			tell();
			return true;
		}

		void rest()
		{
			m_pictures.begin();
			if (!m_open || !rt::finished(m_last_use))
				return;
			m_shapes.close();
			m_memory.destroy();
			m_cells = 0;
			m_open = false;
			logf("rt: video memory given back");
		}

		void begin(uint32 frame)
		{
			m_frame = frame;
			m_slot = (m_slot + 1) % rt::kSlots;
			rt::wait_until_finished(m_used[m_slot]);
			m_shapes.begin(frame, m_slot);
			m_pictures.begin();
			m_cameras.begin(frame);
			m_stage = Stage::Collecting;
		}

		void forget() { m_screen = {}; }
		void forget(const LatteTextureView* view)
		{
			if (view == m_screen.depth || view == m_screen.surface || view == m_screen.normal)
				m_screen = {};
		}

		bool wants(uint32 part, uint64 shader, CachedFBOVk* target)
		{
			if (surfaces_drawn_to(target))
			{
				m_screen = { target->depthBuffer.texture, target->colorBuffer[1].texture, target->colorBuffer[3].texture };
				return false;
			}
			if (!m_screen.depth)
				return false;
			if (part & rt::Sun)
				return m_stage == Stage::Collecting;
			if (part & rt::Light)
				return m_stage < Stage::Lit;
			return shader == kSceneCopy && m_stage == Stage::Lit && s_choice.colours();
		}

		void run(VkCommandBuffer cmd, uint32 part, LatteTextureViewVk* const* textures)
		{
			std::exchange(m_first, {}).play(cmd);
			rt::Tape tape;
			if (part & (rt::Sun | rt::Light))
			{
				if (m_stage == Stage::Collecting)
					trace_sun(tape);
				m_stage = Stage::Shaded;
				if (part & rt::Light)
				{
					trace_colours(tape);
					m_stage = Stage::Lit;
				}
			}
			else
			{
				keep_scene(tape, textures[0]);
				m_stage = Stage::Kept;
			}
			m_used[m_slot] = rt::now_recording();
			tape.play(cmd);
		}

		std::optional<Draw> collect(LatteDecompilerShader* vs, LatteDecompilerShader* ps, CachedFBOVk* target, rt::Geometry g, uint32 base_vertex, uint32 base_instance)
		{
			const bool surface = surfaces_drawn_to(target), caster = !surface && s_choice.shadows && sun_drawn_to(target);
			if (!(surface && m_stage < Stage::Lit) && !(caster && m_stage == Stage::Collecting))
				return std::nullopt;
			using Primitive = Latte::LATTE_VGT_PRIMITIVE_TYPE::E_PRIMITIVE_TYPE;
			const LatteContextRegister& state = LatteGPUState.contextNew;
			if (LatteGPUState.contextRegister[mmVGT_PRIMITIVE_TYPE] != (uint32)Primitive::TRIANGLES || !state.DB_DEPTH_CONTROL.get_Z_ENABLE() ||
				(surface && (state.CB_COLOR_CONTROL.get_BLEND_MASK() & 1)))
				return std::nullopt;
			g.copies = std::max(g.copies, 1u);
			if (!g.count || g.count % 3 || (g.copies > 1 && uint64(g.count) * g.copies > 600000))
				return std::nullopt;
			const std::optional<Mat> matrix = m_cameras.matrix(vs, caster, surface && g.count > 6);
			if (!matrix)
				return std::nullopt;
			g.solid = !ps || !ps->sheikahCutout || (caster && has_body(vs));
			g.identity = identity_of(vs, g, base_vertex, caster);
			const rt::Placed* const placed = m_shapes.place(g, caster);
			if (!placed)
				return std::nullopt;
			const rt::Shape& shape = *placed->shape;
			Draw draw{ *matrix, m_shapes.places(), m_shapes.room() };
			draw.step = (sint32)shape.step;
			draw.base = sint32(placed->at - shape.lowest - base_vertex - base_instance * shape.step);
			return draw;
		}

		void show(VkCommandBuffer cmd, VkPipelineLayout layout)
		{
			auto view = [this](const Image& i) { return i.view ? i.view : m_pictures.nothing.view; };
			if (m_pictures.nothing.view)
				m_painter.show(cmd, layout, { view(m_pictures.sun.done), view(m_pictures.mirror.turns[m_turn]), view(m_pictures.mirror.shine), view(m_pictures.bounce.done) });
		}

	  private:
		bool make_memory(rt::Tape& tape)
		{
			const uint64 cells = !s_choice.colours() ? 0 : s_choice.memory ? kCells : 1;
			if (cells <= m_cells)
				return true;
			if (m_cells)
			{
				vkDeviceWaitIdle(sheikah_vk::device());
				m_memory.destroy();
			}
			if (!m_memory.create(cells * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false))
				return false;
			m_cells = cells;
			tape.add([this, buffer = m_memory.buffer](VkCommandBuffer c) {
				if (buffer == m_memory.buffer)
					rt::vk.fill(c, buffer, 0, VK_WHOLE_SIZE, 0);
			});
			return true;
		}

		static void tell()
		{
			const Choice& c = s_choice;
			logf("rt: ready%s%s%s%s", c.shadows ? ", shadows" : "", c.mirror ? ", reflections" : "", c.shine ? ", shine" : "", c.bounce ? ", bounced light" : "");
		}

		enum class Stage
		{
			Collecting,
			Shaded,
			Lit,
			Kept
		};
		struct Screen
		{
			LatteTextureView *depth = nullptr, *surface = nullptr, *normal = nullptr;
		};

		static bool sized(LatteTextureView* view, sint32 w, sint32 h) { return view && view->baseTexture->width == w && view->baseTexture->height == h; }
		static bool surfaces_drawn_to(CachedFBOVk* f) { return sized(f->depthBuffer.texture, 1280, 720) && sized(f->colorBuffer[1].texture, 1280, 720) && sized(f->colorBuffer[3].texture, 1280, 720); }
		static bool sun_drawn_to(CachedFBOVk* f) { return sized(f->depthBuffer.texture, 768, 720) && !f->calculateNumColorBuffers(); }

		static bool has_body(LatteDecompilerShader* vs)
		{
			constexpr uint32 kBones = 2, kWind = 6;
			bool bones = false;
			for (const auto& use : vs->list_quickBufferList)
			{
				if (use.index == kWind)
					return false;
				bones |= use.index == kBones && LatteGPUState.contextRegister[mmSQ_VTX_UNIFORM_BLOCK_START + kBones * 7 + 1] >= 1023;
			}
			return bones;
		}

		static uint64 identity_of(LatteDecompilerShader* vs, const rt::Geometry& g, uint32 base_vertex, bool caster)
		{
			uint64 id = vs->baseHash;
			auto add = [&](uint64 v) { id = (std::rotl(id, 23) ^ v) * 0x9fb21c651e98df25ull; };
			add((uint64)g.indices);
			add(uint64(base_vertex) << 32 | g.count);
			add(uint64(g.copies) << 1 | uint64(caster));
			if (const LatteFetchShader* fetch = LatteSHRC_GetActiveFetchShader())
				for (const auto& group : fetch->bufferGroups)
					add(LatteGPUState.contextRegister[mmSQ_VTX_ATTRIBUTE_BLOCK_START + group.attributeBufferIndex * 7]);
			return id ^ id >> 32;
		}

		static Read readable(LatteTextureView* view)
		{
			if (!view)
				return {};
			auto* const texture = static_cast<LatteTextureVk*>(view->baseTexture);
			auto* const colour = static_cast<LatteTextureViewVk*>(view)->GetViewRGBA();
			colour->flagForCurrentCommandBuffer();
			texture->GetImageObj()->flagForCurrentCommandBuffer();
			return { colour->m_textureImageView, texture->GetDefaultLayout() };
		}

		static Read readable(const Image& image, VkSampler sampler = VK_NULL_HANDLE) { return { image.view, VK_IMAGE_LAYOUT_GENERAL, sampler }; }

		void paint(rt::Tape& tape, Job job, const Image& result, Read fresh = {}, Read older = {}, const Image* second = nullptr, sint32 step = 0)
		{
			Painter::Input in;
			in.reads = { readable(m_screen.depth), readable(m_screen.normal), readable(m_screen.surface), readable(m_pictures.past, m_painter.nearest), fresh, older };
			in.result = &result;
			in.second = second;
			in.pass[0] = &result == &m_pictures.mirror.raw || job == MirrorSettle ? s_choice.full_size : 0;
			in.pass[1] = step;
			m_painter.paint(tape, job, m_slot, m_shapes.scene(), m_world[m_slot], m_memory, in);
		}

		void write_world(uint32 w, uint32 h)
		{
			const Settings& s = settings();
			const Eye& eye = m_cameras.eye();
			const Vec origin = m_cameras.origin(), from = eye.at - origin, sun = m_cameras.sun();
			constexpr float kReach[] = { 100, 300, 0 };
			const bool past = m_cameras.has_past();
			World world{};
			world.to_place = m_cameras.main();
			if (past)
				world.past_view = place_to_clip(m_cameras.past(), origin);
			for (int k = 0; k < 3; k++)
			{
				for (int i = 0; i < 3; i++)
					world.axes[i][k] = (float)eye.axes[i][k];
				world.eye[k] = (float)from[k];
				world.origin[k] = (float)origin[k];
				world.sun[k] = (float)sun[k];
			}
			world.eye[3] = kReach[std::clamp(s.rt_distance, 0, 2)];
			world.sun[3] = 0.00016f;
			world.lens[0] = float((eye.lens[10] - 1) / 2);
			world.lens[1] = float(eye.lens[11] / 2);
			world.full[0] = (sint32)w;
			world.full[1] = (sint32)h;
			world.how[0] = 1 << std::clamp(s.rt_samples, 0, 3);
			world.how[1] = (s_choice.shine && s.rt_opaque ? 1 : 0) | (s_choice.memory && s.rt_offscreen ? 2 : 0) | (past ? 4 : 0) | (m_kept ? 8 : 0);
			world.how[2] = (sint32)(m_frame & 0xffff);
			memcpy(m_world[m_slot].data, &world, sizeof world);
		}

		bool look(rt::Tape& tape)
		{
			sint32 w = 0, h = 0;
			m_screen.depth->baseTexture->GetEffectiveSize(w, h, m_screen.depth->firstMip);
			const uint32 before = m_pictures.made;
			m_fits = m_pictures.fit(tape, w, h) && s_working;
			if (m_pictures.made != before)
				m_kept = false;
			if (!m_fits || !m_cameras.ready())
				return false;
			write_world(w, h);
			return true;
		}

		void trace_sun(rt::Tape& tape)
		{
			m_seen = look(tape) && m_shapes.build(tape);
			auto& sun = m_pictures.sun;
			if (!sun.done.image)
				return;
			if (!m_seen || !m_cameras.has_sun() || m_shapes.casters_missing())
			{
				Pictures::empty(tape, sun.done);
				Pictures::empty(tape, sun.turns[m_turn ^ 1]);
				return;
			}
			const Image &older = sun.turns[m_turn], &newer = sun.turns[m_turn ^ 1];
			paint(tape, SunTrace, sun.raw);
			paint(tape, SunSettle, newer, readable(sun.raw), readable(older, m_painter.linear));
			paint(tape, SunNear, sun.part, readable(newer), {}, nullptr, 1);
			paint(tape, SunWide, sun.done, readable(sun.part), {}, nullptr, 2);
		}

		void trace_colours(rt::Tape& tape)
		{
			auto& mirror = m_pictures.mirror;
			auto& bounce = m_pictures.bounce;
			const uint32 older = std::exchange(m_turn, m_turn ^ 1);
			if (!s_choice.colours() || !m_pictures.past.image)
				return;
			if (!m_kept || !m_seen || !m_cameras.has_past() || !m_shapes.build(tape))
			{
				for (const Image* i : { &mirror.turns[m_turn], &mirror.shine, &bounce.turns[m_turn], &bounce.done })
					Pictures::empty(tape, *i);
				return;
			}
			if (mirror.raw.image)
			{
				paint(tape, MirrorTrace, mirror.raw);
				paint(tape, MirrorSettle, mirror.turns[m_turn], readable(mirror.raw), readable(mirror.turns[older], m_painter.linear), &mirror.shine);
			}
			if (bounce.raw.image && settings().rt_indirect)
			{
				paint(tape, BounceTrace, bounce.raw);
				paint(tape, BounceSettle, bounce.turns[m_turn], readable(bounce.raw), readable(bounce.turns[older], m_painter.linear));
				paint(tape, BounceSpread, bounce.done, readable(bounce.turns[m_turn]), {}, nullptr, 2);
			}
			else
				Pictures::empty(tape, bounce.done);
		}

		void keep_scene(rt::Tape& tape, LatteTextureView* scene)
		{
			m_kept = scene && m_seen && m_fits;
			if (!m_kept)
				return;
			Read lit = readable(scene);
			lit.sampler = m_painter.linear;
			Painter::Input in;
			in.reads = { readable(m_screen.depth), readable(m_screen.normal), readable(m_screen.surface), {}, lit, {} };
			in.result = &m_pictures.past;
			m_painter.paint(tape, KeepScene, m_slot, m_shapes.scene(), m_world[m_slot], m_memory, in);
		}

		rt::Tape m_first;
		rt::Shapes m_shapes;
		Painter m_painter;
		Pictures m_pictures;
		Cameras m_cameras;
		rt::Buffer m_world[rt::kSlots], m_memory;
		uint64 m_used[rt::kSlots]{}, m_cells = 0, m_last_use = 0;
		bool m_open = false;
		Screen m_screen;
		Stage m_stage = Stage::Kept;
		uint32 m_frame = kNever, m_slot = 0, m_turn = 0;
		bool m_kept = false, m_seen = false, m_fits = false;
	};

	Light& light()
	{
		static Light* const l = new Light;
		return *l;
	}

	constexpr std::array kExtensions = { VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME };

	bool can_trace(VkPhysicalDevice gpu)
	{
		uint32 count = 0;
		vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, nullptr);
		std::vector<VkExtensionProperties> offered(count);
		vkEnumerateDeviceExtensionProperties(gpu, nullptr, &count, offered.data());
		if (!std::all_of(kExtensions.begin(), kExtensions.end(), [&](std::string_view name) {
				return std::any_of(offered.begin(), offered.end(), [&](const VkExtensionProperties& e) { return name == e.extensionName; });
			}))
			return false;
		VkPhysicalDeviceAccelerationStructurePropertiesKHR shapes{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR };
		VkPhysicalDeviceProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &shapes };
		vkGetPhysicalDeviceProperties2(gpu, &properties);
		s_scratch_alignment = shapes.minAccelerationStructureScratchOffsetAlignment;
		VkPhysicalDeviceBufferDeviceAddressFeatures addresses{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES };
		VkPhysicalDeviceAccelerationStructureFeaturesKHR structures{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &addresses };
		VkPhysicalDeviceRayQueryFeaturesKHR queries{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR, &structures };
		VkPhysicalDeviceFeatures2 features{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &queries };
		vkGetPhysicalDeviceFeatures2(gpu, &features);
		const VkPhysicalDeviceLimits& limits = properties.properties.limits;
		return properties.properties.apiVersion >= VK_API_VERSION_1_2 && limits.maxPushConstantsSize >= kSheikahRtPush && limits.maxBoundDescriptorSets >= 4 &&
			features.features.vertexPipelineStoresAndAtomics && addresses.bufferDeviceAddress && structures.accelerationStructure && queries.rayQuery;
	}
}

void sheikah_rt_extensions(VkPhysicalDevice gpu, std::vector<const char*>& used)
{
	s_possible = can_trace(gpu);
	if (!s_possible)
		return;
	s_choice = Choice::now();
	s_using = in_use(s_choice);
	g_sheikahRt = true;
	for (const std::string_view name : kExtensions)
		if (std::find(used.begin(), used.end(), name) == used.end())
			used.push_back(name.data());
}

const void* sheikah_rt_features(const void* next)
{
	if (!g_sheikahRt)
		return next;
	static VkPhysicalDeviceBufferDeviceAddressFeatures addresses{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES };
	static VkPhysicalDeviceAccelerationStructureFeaturesKHR structures{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
	static VkPhysicalDeviceRayQueryFeaturesKHR queries{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
	VkPhysicalDeviceBufferDeviceAddressFeatures* present = nullptr;
	for (auto* link = static_cast<VkBaseOutStructure*>(const_cast<void*>(next)); link && !present; link = link->pNext)
		if (link->sType == addresses.sType)
			present = reinterpret_cast<VkPhysicalDeviceBufferDeviceAddressFeatures*>(link);
	(present ? present : &addresses)->bufferDeviceAddress = VK_TRUE;
	addresses.pNext = const_cast<void*>(next);
	structures.accelerationStructure = queries.rayQuery = VK_TRUE;
	structures.pNext = present ? const_cast<void*>(next) : &addresses;
	queries.pNext = &structures;
	return &queries;
}

void sheikah_rt_device(VkDevice device)
{
	if (!g_sheikahRt)
		return;
	auto load = [&](auto& call, const char* name) {
		call = reinterpret_cast<std::remove_reference_t<decltype(call)>>(vkGetDeviceProcAddr(device, name));
		if (!call)
			logf("rt: the driver has no %s, off", name);
		return call != nullptr;
	};
	rt::Calls& c = rt::vk;
	g_sheikahRt = load(c.create_shape, "vkCreateAccelerationStructureKHR") && load(c.destroy_shape, "vkDestroyAccelerationStructureKHR") &&
		load(c.shape_size, "vkGetAccelerationStructureBuildSizesKHR") && load(c.shape_address, "vkGetAccelerationStructureDeviceAddressKHR") &&
		load(c.buffer_address, "vkGetBufferDeviceAddress") && load(c.create_pipeline, "vkCreateComputePipelines") && load(c.build, "vkCmdBuildAccelerationStructuresKHR") &&
		load(c.dispatch, "vkCmdDispatch") && load(c.fill, "vkCmdFillBuffer") && load(c.barrier, "vkCmdPipelineBarrier") && load(c.pipeline, "vkCmdBindPipeline") &&
		load(c.sets, "vkCmdBindDescriptorSets") && load(c.push, "vkCmdPushConstants") && load(c.clear, "vkCmdClearColorImage");
}

bool sheikah_rt_supported() { return s_possible; }
bool sheikah_rt_started() { return s_possible && s_using; }
void sheikah_rt_forget_scene() { light().forget(); }

static bool lights(uint64 shader)
{
	const uint32 part = s_using ? rt::part_of(shader) : 0;
	return part && (s_choice.shadows || !(part & rt::Sun));
}

bool sheikah_rt_remade(uint64 shader) { return s_remade && rt::part_of(shader); }

bool sheikah_rt_reads(uint64 shader) { return g_sheikahRt && rt::part_of(shader); }

constexpr std::string_view kMark = "\n//rt:";

static void mark(std::string& source, uint32 bits) { source += fmt::format("{}{:016x}\n", kMark, kTextVersion | bits); }

uint64 sheikah_rt_salt(const std::string& source)
{
	const size_t length = kMark.size() + 17;
	if (source.size() < length || std::string_view(source).substr(source.size() - length, kMark.size()) != kMark)
		return 0;
	return strtoull(source.c_str() + source.size() - 17, nullptr, 16);
}

void sheikah_rt_edit(LatteDecompilerShader* shader, std::string& source)
{
	if (!g_sheikahRt)
		return;
	if (shader->shaderType == LatteConst::ShaderType::Vertex)
	{
		rt::write_places(source);
		mark(source, 0x8000);
		return;
	}
	if (shader->shaderType != LatteConst::ShaderType::Pixel)
		return;
	shader->sheikahCutout = source.find("discard") != source.npos;
	if (lights(shader->baseHash))
	{
		rt::read_light(source, rt::part_of(shader->baseHash), { s_choice.shadows, s_choice.mirror, s_choice.shine, s_choice.bounce });
		mark(source, s_choice.bits());
	}
}

VkDescriptorSetLayout sheikah_rt_set_layout(bool empty) { return Painter::read_layout(empty); }

namespace
{
	uint32 s_frame = kNever;

	void remake_light_shaders()
	{
		std::vector<std::pair<uint64, uint64>> found;
		for (auto& [base, first] : sPixelShaders)
			if (rt::part_of(base))
				for (LatteDecompilerShader* s = first; s; s = s->next)
					found.push_back({ s->baseHash, s->auxHash });
		for (auto& [base, aux] : found)
			LatteAsyncCommands_queueDeleteShader(base, aux, LatteConst::ShaderType::Pixel);
	}

	void follow_settings()
	{
		static bool made = false;
		const Choice now = Choice::now();
		if (now != s_choice)
		{
			const Choice had = std::exchange(s_choice, now);
			const bool was = s_using, is = in_use(now);
			s_using = is;
			if (was != is || (is && now.bits() != had.bits()))
			{
				remake_light_shaders();
				s_remade = true;
			}
			if (made && (was || is))
				s_working = light().change() && is;
			else if (!is)
				s_working = false;
		}
		if (s_using && !std::exchange(made, made || s_using))
		{
			s_working = light().setup();
			if (!s_working)
				logf("rt: could not be set up, the game keeps its own light");
		}
	}
}

void sheikah_rt_frame(VkCommandBuffer)
{
	if (s_frame == g_sheikahPresents)
		return;
	s_frame = g_sheikahPresents;
	follow_settings();
	if (s_working)
		light().begin(g_sheikahPresents);
	else
		light().rest();
}

void sheikah_rt_view_gone(const LatteTextureView* view) { light().forget(view); }

bool sheikah_rt_wants(uint64 shader, CachedFBOVk* target) { return s_working && target && light().wants(rt::part_of(shader), shader, target); }

void sheikah_rt_passes(VkCommandBuffer cmd, uint64 shader, CachedFBOVk*, LatteTextureViewVk* const* textures) { light().run(cmd, rt::part_of(shader), textures); }

void sheikah_rt_draw(VkCommandBuffer cmd, VkPipelineLayout layout, LatteDecompilerShader* vs, LatteDecompilerShader* ps, LatteDecompilerShader* gs, CachedFBOVk* target,
	uint32 base_vertex, uint32 base_instance, uint32 instances, uint32 count, const void* indices, uint32 index_type)
{
	const bool reads = ps && !gs && sheikah_rt_reads(ps->baseHash);
	Draw draw{};
	if (s_working && vs && !gs && target)
	{
		rt::Geometry g;
		g.indices = indices;
		g.type = (decltype(g.type))index_type;
		g.count = count;
		g.first = base_vertex;
		g.copies = instances;
		draw = light().collect(vs, ps, target, g, base_vertex, base_instance).value_or(Draw{});
	}
	if (draw.room)
		vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, kSheikahRtPush, &draw);
	else
		vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, offsetof(Draw, room), sizeof draw.room, &draw.room);
	if (reads)
		light().show(cmd, layout);
}
