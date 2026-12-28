#ifndef SS2_DARK_MATERIAL_HLSL
#define SS2_DARK_MATERIAL_HLSL

// Shared declarations and HDR helpers of the Dark material shaders (WorldLightmapped_0x80336E8B_0xA6CC80BC and Objects_0xF9570072_0xB93962EF).
#include "HDR.hlsl"

cbuffer RenderView : register(b0)
{
	float3 uViewOrigin : packoffset(c52);
}

// b1 in the world and objects shaders, b2 in the ones that also have "DarkNewParams" (define it before including this)
#ifndef DARK_MATERIAL_PARAMS_REGISTER
#define DARK_MATERIAL_PARAMS_REGISTER b1
#endif
cbuffer DarkMaterial_Params : register(DARK_MATERIAL_PARAMS_REGISTER)
{
	float4 uUVMatrix[3] : packoffset(c0); // float3x3, unused here
	float4 uColor : packoffset(c3);
	float4 uIllumination : packoffset(c4);
	int uShade : packoffset(c5.x);
	float uLODBias : packoffset(c5.y);
	int uCubeMap : packoffset(c5.z);
	int uAlphaIncidenceMap : packoffset(c5.w);
	float uAlphaIncidenceMaxDist : packoffset(c6.x);
	int uColorIncidenceMap : packoffset(c6.y);
	float uColorIncidenceMaxDist : packoffset(c6.z);
}

#if TONEMAP_TYPE >= 1
// Boost mask UAVs (u3 opaque, u4 blended; shares output slot space with SV_Target0..2).
#ifndef BOOST_MASK_OPAQUE_REGISTER
#define BOOST_MASK_OPAQUE_REGISTER u3
#define BOOST_MASK_BLENDED_REGISTER u4
#endif
RWTexture2D<float> uLumaBoostMaskOpaque : register(BOOST_MASK_OPAQUE_REGISTER);
RWTexture2D<float> uLumaBoostMaskBlended : register(BOOST_MASK_BLENDED_REGISTER);

// Mirrors SceneBoostsActive() in main.cpp.
bool SceneBoostsActive()
{
	const bool boosts = LumaSettings.GameSettings.AppliedLightPoolBoost > 0.0 || LumaSettings.GameSettings.AppliedReflectionBoost > 0.0
		|| LumaSettings.GameSettings.AppliedEmissiveBrightness > 1.0 || LumaSettings.GameSettings.AppliedEmissiveHighlights > 1.0;
	const bool mask_read = LumaSettings.GameSettings.LumaBloom > 0.0 || IsBypassed(SS2_DEBUG_SHOW_BOOSTS);
	return LumaSettings.DisplayMode == 1 && boosts && mask_read;
}

// onlyIfBoosted avoids clearing front pixels in alpha-test shaders (which cannot use early depth).
void WriteBoostMask(float4 position, float3 color, float3 vanillaColor, float alpha, bool onlyIfBoosted = false)
{
	if (!SceneBoostsActive())
		return;
	const float maxChannel = max3(color);
	const float share = maxChannel > 1e-6 ? saturate(1.0 - max3(vanillaColor) / maxChannel) : 0.0;
	const uint2 pixel = uint2(position.xy);
	if (share > 0.0)
	{
		uLumaBoostMaskOpaque[pixel] = share;
		uLumaBoostMaskBlended[pixel] = share * saturate(alpha);
	}
	else if (!onlyIfBoosted)
	{
		uLumaBoostMaskOpaque[pixel] = 0.0;
	}
}
#endif

// Match vanilla 8-bit clipping in SDR unless SDR Tonemap is active.
float4 ClipLikeVanillaInSDR(float4 color)
{
#if TONEMAP_TYPE >= 1
	if (!SceneKeepsAboveSDRWhite())
		return saturate(color);
#endif
	return color;
}

// The game's reflection vector, in the cube map's axes
float3 DarkCubeMapDirection(float3 normal, float3 worldPos)
{
	const float3 toView = uViewOrigin - worldPos; // Not normalized, as in vanilla
	const float3 reflected = toView - 2.0 * dot(toView, normal) * normal;
	return float3(reflected.y, -reflected.z, -reflected.x);
}

static const float DarkIncidenceAngleScale = 0.636620; // 2 / pi, truncated like the original program

// Incidence map coordinate: x = 1 - angle / (pi / 2) between the normal and the view direction, y = distance / max distance
float2 DarkIncidenceCoords(float3 normal, float3 worldPos, float maxDistance)
{
	float3 toView = uViewOrigin - worldPos;
	const float distance = length(toView);
	toView /= distance;
	return float2(1.0 - acos(dot(toView, normal)) * DarkIncidenceAngleScale, distance / maxDistance);
}

#if TONEMAP_TYPE >= 1
// The same coordinates for both incidence maps (alpha and color, which only differ by their max distance), computed once:
// "DarkIncidenceBase()" is (x, distance), "DarkIncidenceCoordsFromBase()" divides the distance by a map's max distance. Same results as the above.
float2 DarkIncidenceBase(float3 normal, float3 worldPos)
{
	float3 toView = uViewOrigin - worldPos;
	const float distance = length(toView);
	toView /= distance;
	return float2(1.0 - acos(dot(toView, normal)) * DarkIncidenceAngleScale, distance);
}
float2 DarkIncidenceCoordsFromBase(float2 incidenceBase, float maxDistance)
{
	return float2(incidenceBase.x, incidenceBase.y / maxDistance);
}
#endif

// HDR reflections: the cube maps are 8 bit (or BC7), so reflections of lights stop at 1 (times the lighting).
// Expand the top of the range by max channel (hue preserving): identity up to 0.75, then a C1 continuous quadratic that reaches "1 + boost" at 1.
float3 ExpandCubeMapReflection(float3 color, float boost)
{
	const float maxChannel = max(color.r, max(color.g, color.b));
	if (boost <= 0.0 || maxChannel <= 0.75)
		return color;
	const float t = (maxChannel - 0.75) / 0.25;
	return color * ((maxChannel + boost * t * t) / maxChannel);
}

// HDR emissive boost: scales linear emissives hue-preservingly and shapes flat white lamp cores using the ~8x8 mip neighborhood.
static const float LampCoreEdge = 0.75;
static const float LampCoreCenter = 0.93;
static const float LampCoreEdgeShare = 0.35;
static const float LampCoreTintAmount = 0.5;

struct EmissiveNeighborhood
{
	float3 color;
	bool valid;
};

// Call before any discard so screen-space derivatives remain valid.
EmissiveNeighborhood SampleEmissiveNeighborhood(Texture2D<float4> tex, SamplerState samplerState, float2 uv)
{
	EmissiveNeighborhood neighborhood;
	neighborhood.color = 0.0;
	neighborhood.valid = false;
	uint width, height, mips;
	tex.GetDimensions(0, width, height, mips);
	if (mips <= 1)
		return neighborhood;
	const float level = min(max(tex.CalculateLevelOfDetail(samplerState, uv), log2(float(max(width, height))) - 3.0), float(mips - 1));
	neighborhood.color = tex.SampleLevel(samplerState, uv, level).rgb;
	neighborhood.valid = true;
	return neighborhood;
}

float3 GetEmissiveBoost(float3 emissive, float3 illuminationColor, EmissiveNeighborhood neighborhood, float brightness, float highlights)
{
	const float3 emissiveLinear = DecodeForHDR(emissive);
	const float maxChannel = saturate(max3(emissiveLinear));
	float highlightWeight = maxChannel * maxChannel;
	highlightWeight *= highlightWeight;
	if (neighborhood.valid && !IsBypassed(SS2_BYPASS_LAMP_CORE_SHAPING))
		highlightWeight *= lerp(LampCoreEdgeShare, 1.0, smoothstep(LampCoreEdge, LampCoreCenter, max3(neighborhood.color)));
	const float scale = max(brightness, 1.0) * (1.0 + max(highlights - 1.0, 0.0) * highlightWeight);
	if (scale <= 1.0)
		return 0.0;
	float3 boostedLinear = emissiveLinear * scale;
	const float boostedMax = max3(boostedLinear);
	if (boostedMax > 1.0)
	{
		const float topExcess = max(brightness, 1.0) * max(highlights, 1.0) - 1.0;
		if (neighborhood.valid && !IsBypassed(SS2_BYPASS_LAMP_CORE_TINT))
		{
			const float3 surroundings = DecodeForHDR(neighborhood.color * illuminationColor);
			const float surroundingsMax = max3(surroundings);
			if (surroundingsMax > 1e-4)
			{
				const float rise = saturate((boostedMax - 1.0) / max(topExcess, 1e-4));
				boostedLinear = lerp(boostedLinear, surroundings * (boostedMax / surroundingsMax), LampCoreTintAmount * rise);
			}
		}
	}
	return max(boostedLinear - emissiveLinear, 0.0);
}

float3 AddEmissiveBoost(float3 pixel, float3 emissive, float3 boost)
{
	if (all(boost <= 0.0))
		return pixel;
	if (IsBypassed(SS2_BYPASS_LAMP_LINEAR_ADD))
		return max(pixel - emissive, 0.0) + EncodeLikeDisplayComposition(DecodeForHDR(emissive) + boost);
	return EncodeLikeDisplayComposition(DecodeForHDR(pixel) + boost);
}

// Rebuilds clipped 8-bit lightmap pools using the distance field from Luma_SS2_LightmapReconstruct (12-texel radius, 0.06 edge slope).
float GetLightmapHDRScale(float clippedDistance, float boost)
{
	static const float edgeSlope = 0.06;
	if (boost <= 0.0)
		return 1.0;
	return 1.0 + boost * (1.0 - exp(-edgeSlope * clippedDistance / boost));
}

#endif // SS2_DARK_MATERIAL_HLSL
