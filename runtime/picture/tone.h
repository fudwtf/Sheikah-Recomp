#pragma once

struct ToneBlock
{
	float paper, top, knee, mode;
	float exposure, contrast, highlights, shadows;
	float saturation, bright_saturation, hue, fade;
	float glow, tint, haze, gamma;
	float base, amount, step_x, step_y;
	float clip, open, spare[2];
};

inline const char* const kTone = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D glowMap;
layout(set = 0, binding = 1) uniform sampler2D sceneMap;
layout(push_constant) uniform Values
{
	float paper, top, knee, mode;
	float exposure, contrast, highlights, shadows;
	float saturation, brightSaturation, hue, fade;
	float glow, tint, haze, gamma;
	float base, amount;
	vec2 texel;
	float clip, open;
} v;
layout(location = 0) out vec4 result;

const vec3 kEye = vec3(0.2126, 0.7152, 0.0722);
const vec3 kGameEye = vec3(0.2989, 0.5866, 0.1144);
const float kGrey = 0.18;

vec3 toLab(vec3 c)
{
	vec3 cone = vec3(dot(c, vec3(0.4122214708, 0.5363325363, 0.0514459929)),
		dot(c, vec3(0.2119034982, 0.6806995451, 0.1073969566)),
		dot(c, vec3(0.0883024619, 0.2817188376, 0.6299787005)));
	cone = sign(cone) * pow(abs(cone), vec3(1.0 / 3.0));
	return vec3(dot(cone, vec3(0.2104542553, 0.7936177850, -0.0040720468)),
		dot(cone, vec3(1.9779984951, -2.4285922050, 0.4505937099)),
		dot(cone, vec3(0.0259040371, 0.7827717662, -0.8086757660)));
}

vec3 fromLab(vec3 lab)
{
	vec3 cone = vec3(lab.x + dot(lab.yz, vec2(0.3963377774, 0.2158037573)),
		lab.x - dot(lab.yz, vec2(0.1055613458, 0.0638541728)),
		lab.x - dot(lab.yz, vec2(0.0894841775, 1.2914855480)));
	cone *= cone * cone;
	return vec3(dot(cone, vec3(4.0767416621, -3.3077115913, 0.2309699292)),
		dot(cone, vec3(-1.2684380046, 2.6097574011, -0.3413193965)),
		dot(cone, vec3(-0.0041960863, -0.7034186147, 1.7076147010)));
}

float highest(vec3 c) { return max(max(c.r, c.g), c.b); }

vec3 rolled(vec3 light)
{
	return 1.0 - exp(-light);
}

vec3 opened(vec3 light)
{
	vec3 low = min(light, vec3(v.knee));
	return 1.0 - exp(-low) * (1.0 - (light - low));
}

vec3 styled(vec3 light, bool hdr)
{
	float grey = dot(light, kGameEye);
	float shown = 1.0 - exp(-grey);
	float target = hdr ? opened(vec3(grey)).x : shown;
	vec3 even = light * (target / max(grey, 1e-6));
	return mix(even, hdr ? opened(light) : rolled(light), shown * shown);
}

float tintOf(vec3 plain)
{
	float away = dot(plain, vec3(2.0 / 3.0)) - 1.0;
	return v.base + v.amount * v.tint * (1.0 - away * away);
}

vec3 tinted(vec3 c, float strength)
{
	float m = highest(c);
	return m - (m - c) * strength;
}

vec3 matched(vec3 wide, vec3 plain)
{
	vec3 a = toLab(wide), b = toLab(plain);
	float have = length(a.yz) / max(a.x, 1e-4), want = length(b.yz) / max(b.x, 1e-4);
	if (have < 1e-4 || want < 1e-4)
		return wide;
	vec2 course = mix(normalize(a.yz), normalize(b.yz), v.hue * smoothstep(0.01, 0.05, want));
	return fromLab(vec3(a.x, normalize(course + 1e-6) * a.x * mix(have, min(have, want), v.fade)));
}

vec3 graded(vec3 c)
{
	c *= v.exposure;
	float light = max(dot(c, kEye), 0.0);
	if (light < 1e-6)
		return c;
	float stops = log2(light / kGrey) * v.contrast;
	stops += stops * 0.5 * (stops > 0.0 ? (v.highlights - 1.0) * smoothstep(0.0, 3.0, stops) : (1.0 - v.shadows) * smoothstep(0.0, 4.0, -stops));
	float wanted = kGrey * exp2(stops);
	c *= wanted * wanted / (wanted + v.haze) / light;
	float colour = v.saturation * mix(1.0, v.brightSaturation, smoothstep(0.0, 3.0, stops));
	if (abs(colour - 1.0) < 1e-3)
		return c;
	vec3 lab = toLab(c);
	return fromLab(vec3(lab.x, lab.yz * colour));
}

vec3 fitted(vec3 c)
{
	float low = min(min(c.r, c.g), c.b);
	if (low >= 0.0 || v.clip > 0.5)
		return max(c, 0.0);
	float grey = max(dot(c, kEye), 0.0);
	return max(mix(vec3(grey), c, grey / max(grey - low, 1e-6)), 0.0);
}

vec3 shouldered(vec3 c, float top)
{
	float start = 0.55 * top;
	vec3 over = max(c - start, 0.0) / (top - start);
	return min(c, start) + (top - start) * (1.0 - exp(-over));
}

float forGamma(float level)
{
	if (v.gamma < 0.5)
		return level;
	float code = pow(level, v.gamma > 1.5 ? 1.0 / 2.4 : 1.0 / 2.2);
	return code > 0.04045 ? pow((code + 0.055) / 1.055, 2.4) : code / 12.92;
}

void main()
{
	vec2 at = gl_FragCoord.xy * v.texel;
	vec3 light = max(min(texture(sceneMap, at).rgb, 1e4) + v.glow * min(texture(glowMap, at).rgb, 1e4), 0.0);
	vec3 plain = clamp(styled(light, false), 0.0, 1.0);
	vec3 c;
	if (v.mode < 0.0)
		c = v.open > 0.5 ? light : min(light, 1.0);
	else if (v.mode < 0.5)
		c = clamp(tinted(plain, tintOf(plain)), 0.0, 1.0);
	else
	{
		c = tinted(matched(max(styled(light, true), 0.0), plain), tintOf(plain));
		c = shouldered(fitted(graded(c)), forGamma(v.top));
	}
	result = vec4(max(c, 0.0) * v.paper, 1.0);
}
)";
