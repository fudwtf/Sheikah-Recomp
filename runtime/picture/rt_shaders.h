#pragma once

inline const char* const kRtShared = R"(#version 460
#extension GL_EXT_ray_query : require
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform accelerationStructureEXT shapes;
layout(set = 0, binding = 1, std140) uniform World
{
	mat4 to_place;
	mat4 past_view;
	vec4 right, up, back;
	vec4 eye;
	vec4 origin;
	vec4 sun;
	vec4 lens;
	ivec4 full;
	ivec4 how;
};
layout(set = 0, binding = 2) uniform sampler2D depth_map;
layout(set = 0, binding = 3) uniform sampler2D normal_map;
layout(set = 0, binding = 4) uniform sampler2D surface_map;
layout(set = 0, binding = 5) uniform sampler2D past_map;
layout(set = 0, binding = 6) uniform sampler2D fresh_map;
layout(set = 0, binding = 7) uniform sampler2D older_map;
layout(set = 0, binding = 8, rgba16f) uniform writeonly image2D result;
layout(set = 0, binding = 9, rgba16f) uniform writeonly image2D second;
layout(set = 0, binding = 10, std430) buffer Memory { uvec2 cell[]; };
layout(push_constant) uniform Pass { ivec4 pass; };

const int kShine = 1, kRemember = 2, kHistory = 4, kPast = 8;
const float kSkyDepth = 0.99999988, kSkyRange = 65000.0;
const float kPlastic = 1.32471795724;

bool has(int flag) { return (how.y & flag) != 0; }
float range_of(float depth) { return lens.y / (depth + lens.x); }
float depth_at(ivec2 q) { return texelFetch(depth_map, q, 0).r; }
vec3 place_of(vec2 uv, float range)
{
	vec2 s = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) * range;
	return mat4x3(to_place) * vec4(s, 0.0, range) + vec3(to_place[0].w, to_place[1].w, to_place[2].w);
}
vec3 place_of(ivec2 q, float range) { return place_of((vec2(q) + 0.5) / vec2(full.xy), range); }
float trust_at(float range) { return eye.w > 0.0 ? 1.0 - smoothstep(eye.w * 0.8, eye.w, range) : 1.0; }

vec3 past_of(vec3 at)
{
	vec4 c = past_view * vec4(at, 1.0);
	return c.w > 0.05 ? vec3(0.5 + 0.5 * c.x / c.w, 0.5 - 0.5 * c.y / c.w, c.w) : vec3(-1.0);
}
bool on_screen(vec2 uv) { return uv == clamp(uv, 0.0, 1.0); }

ivec2 chosen(ivec2 p)
{
	if (pass.x == 1)
		return p;
	bool nearest = ((p.x ^ p.y) & 1) == 0;
	ivec2 best = min(p * 2, full.xy - 1);
	float held = depth_at(best);
	for (int i = 1; i < 4; i++)
	{
		ivec2 q = min(p * 2 + ivec2(i & 1, i >> 1), full.xy - 1);
		float d = depth_at(q);
		if (nearest ? d < held : d > held)
			held = d, best = q;
	}
	return best;
}

vec2 grain(ivec2 p, int i)
{
	const vec2 k = vec2(1.0 / kPlastic, 1.0 / (kPlastic * kPlastic));
	vec2 base = vec2(dot(vec2(p), k), dot(vec2(p), vec2(k.y, 1.0 - k.x)));
	return fract(base + float((how.z & 63) * how.x + i) * k);
}
mat3 around(vec3 z)
{
	vec3 x = normalize(abs(z.y) > 0.7 ? vec3(z.y, -z.x, 0.0) : vec3(-z.z, 0.0, z.x));
	return mat3(x, cross(z, x), z);
}
vec3 leaning(float height, float turn)
{
	float a = turn * radians(360.0), side = sqrt(max(1.0 - height * height, 0.0));
	return vec3(cos(a) * side, sin(a) * side, height);
}

bool normal_at(ivec2 q, out vec3 n)
{
	vec3 v = texelFetch(normal_map, q, 0).xyz * 2.0 - 1.0;
	n = right.xyz * v.x + up.xyz * v.y + back.xyz * v.z;
	float size = length(n);
	n /= max(size, 1e-3);
	return size > 0.4;
}
float gloss_at(ivec2 q) { return float(uint(texelFetch(surface_map, q, 0).a * 255.0 + 0.5) >> 5 & 7u); }

const float kCellSize[3] = float[3](0.5, 4.0, 32.0);
uint stir(uint v)
{
	v = (v ^ v >> 16) * 0x7feb352du;
	v = (v ^ v >> 15) * 0x846ca68bu;
	return v ^ v >> 16;
}
void address(vec3 at, int level, out uint first, out uint tag)
{
	ivec3 c = ivec3(floor((at + origin.xyz) / kCellSize[level]));
	uint h = stir(uint(c.x) + stir(uint(c.y) + stir(uint(c.z) * 4u + uint(level))));
	first = h;
	tag = stir(h + 77u) >> 16 | 1u;
}
vec3 cell_colour(uvec2 v) { return vec3(unpackHalf2x16(v.x), unpackHalf2x16(v.y & 0xffffu).x); }
void remember(vec3 at, int level, vec3 colour)
{
	uint first, tag, mask = uint(cell.length()) - 1u;
	address(at, level, first, tag);
	uint slot = first + (uint(how.z) & 3u);
	for (uint i = 0u; i < 4u; i++)
	{
		uvec2 v = cell[(first + i) & mask];
		if (v.y >> 16 == tag)
			colour = mix(cell_colour(v), colour, 0.2);
		else if (v.y != 0u)
			continue;
		slot = first + i;
		break;
	}
	cell[slot & mask] = uvec2(packHalf2x16(colour.rg), packHalf2x16(vec2(colour.b, 0.0)) & 0xffffu | tag << 16);
}
bool recall(vec3 at, vec3 wobble, out vec3 colour)
{
	uint mask = uint(cell.length()) - 1u;
	for (int level = 0; level < 3; level++)
	{
		uint first, tag;
		address(at + wobble * kCellSize[level], level, first, tag);
		for (uint i = 0u; i < 4u; i++)
		{
			uvec2 v = cell[(first + i) & mask];
			if (v.y >> 16 == tag)
			{
				colour = cell_colour(v);
				return true;
			}
		}
	}
	colour = vec3(0.0);
	return false;
}

vec4 light_from(vec3 at, vec3 dir, vec2 noise)
{
	vec3 was = past_of(at);
	vec4 light = vec4(0.0);
	if (was.z > 0.0 && on_screen(was.xy))
	{
		vec4 seen = textureLod(past_map, was.xy, 0.0);
		vec2 edge = abs(was.xy * 2.0 - 1.0);
		float inside = 1.0 - smoothstep(0.86, 1.0, max(edge.x, edge.y));
		float gap = max(abs(was.z - seen.a) - 0.25, 0.0) / was.z;
		light = vec4(seen.rgb, inside * (1.0 - smoothstep(0.03, 0.09, gap)));
	}
	vec3 known;
	if (light.a < 1.0 && has(kRemember) && recall(at - dir * 0.1, (vec3(noise, fract(noise.x + noise.y)) - 0.5) * 0.8, known))
		light = vec4(mix(known, light.rgb, light.a), 1.0);
	return vec4(light.rgb * light.a, light.a);
}
)";

inline const char* const kRtSun = R"(
const float kSunRange = 3500.0;
const int kMostLeaves = 6;

void look(vec3 from, vec3 dir, float skip, inout vec2 light)
{
	rayQueryEXT ray;
	rayQueryInitializeEXT(ray, shapes, gl_RayFlagsTerminateOnFirstHitEXT, 2u, from, skip, dir, kSunRange);
	int leaves = 0;
	while (rayQueryProceedEXT(ray))
		if (++leaves == kMostLeaves)
			rayQueryTerminateEXT(ray);
	if (rayQueryGetIntersectionTypeEXT(ray, true) != gl_RayQueryCommittedIntersectionNoneEXT)
		return;
	bool unsure = leaves > 0;
	if (!unsure)
	{
		rayQueryInitializeEXT(ray, shapes, gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsOpaqueEXT, 2u, from, 0.0, dir, skip);
		while (rayQueryProceedEXT(ray))
			;
		unsure = rayQueryGetIntersectionTypeEXT(ray, true) != gl_RayQueryCommittedIntersectionNoneEXT;
	}
	light += unsure ? vec2(0.0, 1.0) : vec2(1.0, 0.0);
}

void main()
{
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, imageSize(result))))
		return;
	ivec2 q = min(p * 2 + 1, full.xy - 1);
	float depth = depth_at(q), range = range_of(depth);
	if (depth >= kSkyDepth)
	{
		imageStore(result, p, vec4(1.0, 0.0, 1.0, kSkyRange));
		return;
	}
	vec2 light = vec2(0.0, 1.0);
	vec3 at = place_of(q, range), out_ = eye.xyz - at;
	float away = length(out_), trust = trust_at(away);
	vec3 n;
	if (trust > 0.0 && !(normal_at(q, n) && dot(n, sun.xyz) < -0.15))
	{
		vec3 from = at + (out_ / away + sun.xyz) * (0.012 + 0.0025 * away);
		mat3 frame = around(sun.xyz);
		vec2 sum = vec2(0.0);
		int done = 0;
		while (done < how.x)
		{
			vec2 u = grain(p, done++);
			look(from, frame * leaning(1.0 - u.x * sun.w, u.y), 0.13 + 0.0045 * away, sum);
			if (done == 2 && (max(sum.x, sum.y) == 2.0 || sum == vec2(0.0)))
				break;
		}
		light = mix(light, sum / float(done), trust);
	}
	imageStore(result, p, vec4(light, 1.0, min(range, kSkyRange)));
}
)";

inline const char* const kRtSettle = R"(
void main()
{
	ivec2 p = ivec2(gl_GlobalInvocationID.xy), size = imageSize(result);
	if (any(greaterThanEqual(p, size)))
		return;
#if SUN
	vec4 now = texelFetch(fresh_map, p, 0);
	float range = now.a;
	ivec2 q = min(p * 2 + 1, full.xy - 1);
	const float most = 10.0, loose = 1.2;
#else
	vec4 now = texelFetch(fresh_map, p, 0);
	ivec2 q = chosen(p);
	float depth = depth_at(q), range = depth >= kSkyDepth ? kSkyRange : range_of(depth);
	const float most = MOST, loose = LOOSE;
#endif
	vec4 mean = vec4(0.0), square = vec4(0.0);
	for (int i = 0; i < 9; i++)
	{
		vec4 v = texelFetch(fresh_map, clamp(p + ivec2(i % 3, i / 3) - 1, ivec2(0), size - 1), 0);
		mean += v / 9.0;
		square += v * v / 9.0;
	}
	vec4 spread = sqrt(max(square - mean * mean, 0.0)) * loose + 0.01;
	float turns = 1.0;
	if (has(kHistory) && range < kSkyRange)
	{
		vec3 at = place_of(q, range), was = past_of(at);
		if (was.z > 0.0 && on_screen(was.xy))
		{
			vec4 old = textureLod(older_map, was.xy, 0.0);
#if SUN
			float before = old.a, count = old.b;
#else
			vec4 seen = textureLod(past_map, was.xy, 0.0);
			float before = seen.a, count = most;
#endif
#if COUNTED
			count = old.a;
#endif
			if (count > 0.0 && abs(before - was.z) < 0.08 + 0.045 * was.z)
			{
				turns = min(count + 1.0, most);
				vec4 held = clamp(old, mean - spread, mean + spread);
#if SUN
				now.rg = mix(held.rg, now.rg, 1.0 / turns);
#elif COUNTED
				now.rgb = mix(held.rgb, now.rgb, 1.0 / turns);
#else
				now = mix(held, now, 1.0 / turns);
#endif
			}
		}
	}
#if SUN
	now.b = turns;
#elif COUNTED
	now.a = turns;
#else
	vec3 n = vec3(0.0);
	float strength = 0.0, soft = 0.0;
	if (has(kShine) && range < kSkyRange && normal_at(q, n))
	{
		float facing = abs(dot(normalize(place_of(q, range) - eye.xyz), n)), rim = 1.0 - facing;
		float grazing = 0.2 + 0.4 * rim * rim * rim;
		strength = clamp((gloss_at(q) - 3.0) / 3.0, 0.0, 1.0) * grazing;
		soft = smoothstep(0.5, 0.95, texelFetch(normal_map, q, 0).a) * grazing;
	}
	imageStore(second, p, vec4(now.rgb * strength, soft));
#endif
	imageStore(result, p, now);
}
)";

inline const char* const kRtSpread = R"(
float range_at(ivec2 p)
{
#if SUN
	return texelFetch(fresh_map, p, 0).a;
#else
	float d = depth_at(chosen(p));
	return d >= kSkyDepth ? kSkyRange : range_of(d);
#endif
}
float slope_of(float before, float here, float after)
{
	float a = here - before, b = after - here;
	return abs(a) < abs(b) ? a : b;
}
void main()
{
	ivec2 p = ivec2(gl_GlobalInvocationID.xy), size = imageSize(result), last = size - 1;
	if (any(greaterThanEqual(p, size)))
		return;
	vec4 here = texelFetch(fresh_map, p, 0);
	float range = range_at(p);
	vec2 slope = vec2(slope_of(range_at(max(p - ivec2(1, 0), 0)), range, range_at(min(p + ivec2(1, 0), last))),
		slope_of(range_at(max(p - ivec2(0, 1), 0)), range, range_at(min(p + ivec2(0, 1), last))));
#if SUN
	float turns = here.b;
#else
	float turns = here.a;
#endif
	float room = 0.02 + 0.006 * range, strict = 0.8 * sqrt(turns);
	vec4 sum = here;
	float total = 1.0;
	for (int i = 0; i < 25; i++)
	{
		ivec2 o = ivec2(i % 5, i / 5) - 2, at = p + o * pass.y;
		if (o == ivec2(0) || at != clamp(at, ivec2(0), last))
			continue;
		vec4 v = texelFetch(fresh_map, at, 0);
		float off = abs(range_at(at) - range - dot(slope, vec2(o * pass.y))) / room;
#if SUN
		float differs = abs(v.r - here.r) + abs(v.g - here.g);
#else
		vec3 gap = abs(v.rgb - here.rgb);
		float differs = 0.3 * (gap.r + gap.g + gap.b) / (0.05 + 0.33 * (here.r + here.g + here.b));
#endif
		float w = exp2(-0.5 * float(o.x * o.x + o.y * o.y) - off * off - differs * strict);
		sum += v * w;
		total += w;
	}
	sum /= total;
#if SUN
	imageStore(result, p, vec4(sum.rg, here.b, here.a));
#else
	ivec2 q = chosen(p);
	vec3 paint = texelFetch(surface_map, q, 0).rgb, extra = vec3(0.0);
	if (range < kSkyRange)
	{
		const vec3 bright = vec3(0.3, 0.6, 0.1);
		vec3 was = past_of(place_of(q, range));
		float given = 0.0, got = dot(sum.rgb, bright);
		if (was.z > 0.0 && on_screen(was.xy))
			given = dot(textureLod(past_map, was.xy, 0.0).rgb, bright) / max(dot(paint, bright), 0.05);
		extra = paint * sum.rgb * 0.45 * got / max(got + given, 1e-4);
	}
	imageStore(result, p, vec4(extra, 1.0));
#endif
}
)";

inline const char* const kRtMirror = R"(
vec4 follow(vec3 from, vec3 dir, vec2 noise)
{
	rayQueryEXT ray;
	rayQueryInitializeEXT(ray, shapes, gl_RayFlagsOpaqueEXT, 1u, from, 0.0, dir, 5000.0);
	while (rayQueryProceedEXT(ray))
		;
	if (rayQueryGetIntersectionTypeEXT(ray, true) == gl_RayQueryCommittedIntersectionNoneEXT)
		return vec4(0.0);
	float far_ = rayQueryGetIntersectionTEXT(ray, true);
	return light_from(from + dir * far_, dir, noise) * (1.0 - smoothstep(2000.0, 4500.0, far_));
}
void main()
{
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, imageSize(result))))
		return;
	ivec2 q = chosen(p);
	float depth = depth_at(q);
	vec4 light = vec4(0.0);
	vec3 n;
	if (depth < kSkyDepth && normal_at(q, n))
	{
		vec3 at = place_of(q, range_of(depth)), sight = at - eye.xyz;
		float away = length(sight), trust = trust_at(away);
		vec3 from = at + n * (0.02 + 0.0035 * away);
		bool pool = n.y > 0.93;
		if (pool)
		{
			n = normalize(n + vec3(0.0, 6.0, 0.0));
			from.y += 0.1;
		}
		vec3 bounce = reflect(sight / away, n);
		if (trust > 0.0 && dot(bounce, n) > 0.0)
		{
			float sharpness = 6.0 * exp2(gloss_at(q) - 2.0);
			int rays = pool ? 1 : how.x, done = 0;
			mat3 frame = around(bounce);
			vec4 first = vec4(0.0);
			while (done < rays)
			{
				vec2 u = grain(p, done++);
				vec3 dir = pool ? bounce : frame * leaning(pow(1.0 - 0.9 * u.x, 1.0 / (sharpness + 1.0)), u.y);
				float under = dot(dir, n);
				vec4 found = follow(from, under > 0.0 ? dir : dir - 2.0 * under * n, u), gap = abs(found - first);
				light += found;
				if (done == 2 && max(max(gap.r, gap.g), max(gap.b, gap.a)) <= 0.04 + 0.1 * max(found.r, max(found.g, found.b)))
					break;
				first = found;
			}
			light *= trust / float(done);
		}
	}
	imageStore(result, p, light);
}
)";

inline const char* const kRtBounce = R"(
const float kRoom = 22.0;

void main()
{
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, imageSize(result))))
		return;
	ivec2 q = chosen(p);
	float depth = depth_at(q);
	vec3 light = vec3(0.0), n;
	if (depth < kSkyDepth && normal_at(q, n))
	{
		vec3 at = place_of(q, range_of(depth));
		float away = distance(at, eye.xyz), trust = trust_at(away);
		int rays = trust > 0.0 ? max(how.x / 2, 1) : 0;
		mat3 frame = around(n);
		for (int i = 0; i < rays; i++)
		{
			vec2 u = grain(p, i);
			vec3 dir = frame * leaning(sqrt(1.0 - u.x), u.y), from = at + n * (0.04 + 0.0045 * away);
			rayQueryEXT ray;
			rayQueryInitializeEXT(ray, shapes, gl_RayFlagsOpaqueEXT, 1u, from, 0.0, dir, kRoom);
			while (rayQueryProceedEXT(ray))
				;
			if (rayQueryGetIntersectionTypeEXT(ray, true) == gl_RayQueryCommittedIntersectionNoneEXT)
				continue;
			float far_ = rayQueryGetIntersectionTEXT(ray, true), part = far_ / kRoom;
			light += light_from(from + dir * far_, dir, u.yx).rgb * (1.0 - part * part) * trust / float(rays);
		}
	}
	imageStore(result, p, vec4(light, 1.0));
}
)";

inline const char* const kRtKeep = R"(
void main()
{
	ivec2 p = ivec2(gl_GlobalInvocationID.xy);
	if (any(greaterThanEqual(p, full.xy)))
		return;
	vec3 colour = textureLod(fresh_map, (vec2(p) + 0.5) / vec2(full.xy), 0.0).rgb;
	colour = clamp(mix(colour, vec3(0.0), isnan(colour)), 0.0, 30000.0);
	float depth = depth_at(p), range = depth >= kSkyDepth ? kSkyRange : range_of(depth);
	imageStore(result, p, vec4(colour, min(range, kSkyRange)));
	if (!has(kRemember) || depth >= kSkyDepth || ((p.x + how.z) & 1) != 0 || ((p.y + (how.z >> 1)) & 1) != 0)
		return;
	vec3 at = place_of(p, range), n;
	if (!normal_at(p, n))
		return;
	float pick = grain(p, 0).x;
	int level = range > 1200.0 ? 2 : range > 150.0 ? (pick < 0.6 ? 1 : 2) : pick < 0.7 ? 0 : pick < 0.9 ? 1 : 2;
	vec3 paint = texelFetch(surface_map, p, 0).rgb;
	remember(at + n * 0.1, level, min(colour, paint * 6.0 + 0.02));
}
)";
