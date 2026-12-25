#include "rt_text.h"

#include <functional>
#include <initializer_list>
#include <string_view>
#include <unordered_map>

namespace
{
	constexpr std::string_view kMain = "void main(";

	size_t end_of_call(std::string_view text, size_t open)
	{
		int inside = 0;
		for (size_t at = open; at < text.size(); at++)
			if (text[at] == '(')
				inside++;
			else if (text[at] == ')' && !--inside)
				return at + 1;
		return text.npos;
	}

	std::string_view argument(std::string_view call, bool last)
	{
		const size_t open = call.find('(') + 1, close = call.size() - 1;
		int inside = 0;
		size_t first_comma = close, last_comma = open;
		for (size_t at = open; at < close; at++)
		{
			inside += (call[at] == '(') - (call[at] == ')');
			if (call[at] != ',' || inside)
				continue;
			first_comma = std::min(first_comma, at);
			last_comma = at;
		}
		return last ? call.substr(last_comma + 1, close - last_comma - 1) : call.substr(first_comma + 1, close - first_comma - 1);
	}

	using Rewrite = std::function<std::string(std::string_view)>;

	void rewrite(std::string& text, std::string_view start, const Rewrite& with)
	{
		const size_t body = text.find(kMain);
		std::string out(text, 0, body);
		for (size_t at = body; at < text.size();)
		{
			const size_t next = text.find(start, at), end = next == text.npos ? text.npos : end_of_call(text, next);
			if (end == text.npos)
			{
				out.append(text, at);
				break;
			}
			out.append(text, at, next - at).append(with(std::string_view(text).substr(next, end - next)));
			at = end;
		}
		text = std::move(out);
	}

	void before_main(std::string& text, std::string_view added) { text.insert(text.find(kMain), added); }

	constexpr std::string_view kMaps = R"(
layout(set = 3, binding = 0) uniform sampler2D rt_sun;
layout(set = 3, binding = 1) uniform sampler2D rt_mirror;
layout(set = 3, binding = 2) uniform sampler2D rt_shine;
layout(set = 3, binding = 3) uniform sampler2D rt_bounce;
)";

	constexpr std::string_view kSunlight = R"(
float rt_sunlight(float game)
{
	vec4 ray = texelFetch(rt_sun, min(ivec2(gl_FragCoord.xy), textureSize(rt_sun, 0) - 1), 0);
	return ray.b > 0.0 ? ray.r + ray.g * game : game;
}
)";

	constexpr std::string_view kSmoothed = R"(
vec4 rt_smoothed(sampler2D half_map, vec2 uv, vec4 game)
{
	ivec2 size = textureSize(half_map, 0);
	vec2 here = gl_FragCoord.xy * 0.5 - 0.5, asked = uv * vec2(size) - 0.5;
	if (size != textureSize(rt_sun, 0) || distance(here, asked) > 2.0)
		return game;
	vec4 own = texelFetch(rt_sun, clamp(ivec2(asked + 0.5), ivec2(0), size - 1), 0);
	if (own.b <= 0.0)
		return game;
	ivec2 corner = ivec2(floor(here));
	vec2 part = here - vec2(corner);
	vec4 sum = game * 0.001;
	float total = 0.001;
	for (int i = 0; i < 4; i++)
	{
		ivec2 step_ = ivec2(i & 1, i >> 1), at = clamp(corner + step_, ivec2(0), size - 1);
		vec2 near_ = mix(1.0 - part, part, vec2(step_));
		float same = 1.0 - abs(texelFetch(rt_sun, at, 0).a - own.a) / (0.05 + 0.025 * own.a);
		float weight = near_.x * near_.y * max(same, 0.0);
		sum += texelFetch(half_map, at, 0) * weight;
		total += weight;
	}
	return sum / total;
}
)";

	constexpr std::string_view kMirrored = R"(
vec4 rt_mirrored(vec4 game, float blur, vec2 uv)
{
	vec4 ray = texture(rt_mirror, uv) * clamp(1.25 - 0.3 * blur, 0.0, 1.0);
	return vec4(game.rgb * (1.0 - ray.a) + ray.rgb, game.a);
}
)";
}

uint32_t rt::part_of(uint64_t shader)
{
	static const std::unordered_map<uint64_t, uint32_t> parts = {
		{ 0x45e72a252caba763, Sun },
		{ 0x88133ee405eaae28, Sun },
		{ 0x9c0b7031078fba88, Sun },
		{ 0x2e2543216c04766d, Light | Cube },
		{ 0x3179b85d41bfb80d, Light | Cube },
		{ 0x8d24f32f18e6de47, Light | Cube },
		{ 0x1bd1c50969e7e4ac, Light | Plain },
		{ 0x1f8a651427ddb2a8, Light | Plain },
		{ 0x7c6e02daf538f23e, Light | Plain },
		{ 0xc580a12764680547, Light | Plain },
		{ 0xac099496a4733213, Light | Skin },
		{ 0xb2e61dfb5275f27d, Light },
	};
	const auto it = parts.find(shader);
	return it == parts.end() ? 0 : it->second;
}

void rt::write_places(std::string& source)
{
	constexpr std::string_view plain = "#define SET_POSITION(_v) gl_Position = _v", kept = "#define SET_POSITION(_v) gl_Position = rt_clip = _v";
	if (source.find(kMain) == source.npos || source.find(plain) == source.npos)
		return;
	for (size_t at = 0; (at = source.find(plain, at)) != source.npos; at += kept.size())
		source.replace(at, plain.size(), kept);
	source.insert(source.rfind('}'), "rt_put();\n");
	before_main(source, R"(
layout(buffer_reference, std430, buffer_reference_align = 16) writeonly restrict buffer RtPlaces { vec4 place[]; };
layout(push_constant) uniform RtDraw { mat4 rt_to_place; uvec2 rt_places; uint rt_room; int rt_base; int rt_step; };
vec4 rt_clip = vec4(0.0);
void rt_put()
{
	uint at = uint(rt_base + gl_VertexIndex + gl_InstanceIndex * rt_step);
	if (at >= rt_room)
		return;
	vec3 place = mat4x3(rt_to_place) * rt_clip + vec3(rt_to_place[0].w, rt_to_place[1].w, rt_to_place[2].w);
	RtPlaces(rt_places).place[at] = vec4(mix(place, vec3(0.0), isnan(place)), 1.0);
}
)");
	const size_t start = source.find("#version"), end = source.find('\n', start);
	source.replace(start, end - start, "#version 460\n#extension GL_EXT_buffer_reference : require\n#extension GL_EXT_buffer_reference_uvec2 : require");
}

void rt::read_light(std::string& source, uint32_t part, const Wanted& wanted)
{
	if (source.find(kMain) == source.npos)
		return;
	std::string added(kMaps);
	if (part & Sun)
	{
		const Rewrite sunlight = [](std::string_view call) { return "rt_sunlight(" + std::string(call) + ")"; };
		for (const char* unit : { "7", "8" })
			if (source.find(std::string("sampler2DArrayShadow textureUnitPS") + unit + ";") != source.npos)
				rewrite(source, std::string("texture(textureUnitPS") + unit + ",", sunlight);
		for (const char* i : { "1", "2", "3", "4", "5" })
			rewrite(source, std::string("textureShadow_") + i + "(", sunlight);
		before_main(source, added.append(kSunlight));
		return;
	}
	if (wanted.shadows)
	{
		for (const char* unit : (part & Cube) ? std::initializer_list<const char*>{ "11", "13" } : std::initializer_list<const char*>{ "9", "11" })
		{
			const std::string map = std::string("textureUnitPS") + unit;
			rewrite(source, "texture(" + map + ",", [&](std::string_view call) {
				return "rt_smoothed(" + map + "," + std::string(argument(call, false)) + "," + std::string(call) + ")";
			});
		}
		added += kSmoothed;
	}
	const std::string uv = "(gl_FragCoord.xy / vec2(textureSize(textureUnitPS1, 0)))";
	if (wanted.mirror && (part & Cube))
	{
		rewrite(source, "textureLod(textureUnitPS8,", [&](std::string_view call) {
			return "rt_mirrored(" + std::string(call) + "," + std::string(argument(call, true)) + "," + uv + ")";
		});
		added += kMirrored;
	}
	std::string extra;
	if (wanted.bounce)
		extra += "\npassPixelColor0.rgb += texture(rt_bounce, " + uv + ").rgb;";
	if (wanted.shine && (part & Plain))
		extra += "\npassPixelColor0.rgb += texture(rt_shine, " + uv + ").rgb;";
	if (wanted.shine && (part & Skin))
		extra += "\npassPixelColor0.rgb += texture(rt_mirror, " + uv + ").rgb * texture(rt_shine, " + uv + ").a;";
	if (const size_t colour = source.rfind("passPixelColor0 = "); colour != source.npos && !extra.empty())
		source.insert(source.find(';', colour) + 1, extra);
	before_main(source, added);
}
