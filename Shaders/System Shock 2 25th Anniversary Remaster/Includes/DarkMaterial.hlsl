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
// The boost mask: how much of each scene pixel the boosts above SDR white make up (HDR lighting, HDR reflections, emissives), read by the Luma Bloom
// source (it takes the boosts out of the bloom's input) and by the development "Show Boosted Surfaces" view in the final composites.
// Only written while something reads it: with the game's own bloom selected (and no debug view) the draws skip the store.
// The mod binds it to one of the two slots per draw, by the draw's blend state (the other one is null, its writes are dropped).
// Slots: u3/u4 for every shader ("boost_mask_uav_slot" in main.cpp): UAVs share the output slot space, and the object shaders also write the motion vectors to SV_Target1 and the character mask to SV_Target2
#ifndef BOOST_MASK_OPAQUE_REGISTER
#define BOOST_MASK_OPAQUE_REGISTER u3
#define BOOST_MASK_BLENDED_REGISTER u4
#endif
RWTexture2D<float> uLumaBoostMaskOpaque : register(BOOST_MASK_OPAQUE_REGISTER); // Opaque draws: replace what's behind
RWTexture2D<float> uLumaBoostMaskBlended : register(BOOST_MASK_BLENDED_REGISTER); // Blended draws: only where they're boosted, by their alpha

// Mirrors "SceneBoostsActive()" in main.cpp, which binds the mask (keep both in step: the host skips the per draw UAV binding when this is false,
// this skips the store; if only this one is ahead, the host binds a mask nothing writes, which is harmless)
bool SceneBoostsActive()
{
	const bool boosts = LumaSettings.GameSettings.AppliedLightPoolBoost > 0.0 || LumaSettings.GameSettings.AppliedReflectionBoost > 0.0
		|| LumaSettings.GameSettings.AppliedEmissiveBrightness > 1.0 || LumaSettings.GameSettings.AppliedEmissiveHighlights > 1.0;
	const bool mask_read = LumaSettings.GameSettings.LumaBloom > 0.0 || IsBypassed(SS2_DEBUG_SHOW_BOOSTS); // The only readers of the mask
	return LumaSettings.DisplayMode == 1 && boosts && mask_read;
}

// "vanillaColor" is the draw's output without the boosts. The share is by max channel, as all the boosts scale colors (hue preserving).
// Known limit: a blended draw's store replaces what an opaque draw wrote at that pixel with a different pixel share (no max/combine: that would need a typed
// UAV load of R16_FLOAT, D3D11.1 only), so a boosted transparent decal over a boosted lamp makes the bloom treat the lamp as less boosted. Rare, and low impact.
// "onlyIfBoosted" is for shaders that discard, which can't use early depth: their hidden pixels run too, and mustn't clear what's in front.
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

// SDR: the game's scene was 8 bit, so every draw's output was clipped to 0-1 (before blending). The mod's float buffers keep what's above 1,
// which the later passes (the ambient occlusion multiply, blended draws, anti-aliasing) would then see differently from the original, so in SDR
// (any display mode but HDR) the output is clipped as the original's was, unless the SDR Tonemap option is on. The vanilla tonemap type leaves
// the shaders as the original programs.
float4 ClipLikeVanillaInSDR(float4 color)
{
#if TONEMAP_TYPE >= 1
	if (!SceneKeepsAboveSDRWhite()) // The SDR Tonemap option rolls the final image off instead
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

// HDR emissives: self-illuminated objects (lamps, screens, indicator lights) give off texture * Illumination * Color, which the 8 bit texture
// caps at SDR white: in vanilla a lamp was no brighter than a white wall. Their light is scaled in linear, by its max channel (hue preserving):
// "brightness" scales all of it, "highlights" is what its whitest texels reach, ramped in by the 4th power of the linear brightness (texel 0.5
// ~1x, 0.7 ~1.1x, 0.84 ~1.65x, 0.9 ~2.2x, 0.95 ~2.9x at 4), so frames, housings and screen backgrounds keep their look and the art's own
// gradients decide where it rises.
// Lamp cores: the art drew the hottest part of most lamps as a flat white area, the SDR picture of an overexposed light (BULB.PCX is all 255,
// 59% of LIGHT.PCX's bright texels are 255, over 3 palette levels), which a boost by brightness alone turns into a flat white blob.
// The texture's ~8x8 mip (its "neighborhood", gamma space like the texture) tells how deep a texel is inside the bright area: by max channel,
// ~0.9-0.96 at the centers of the cores, ~0.6-0.88 at their edges (measured on the vanilla and Four Hundred lamp textures), so the highlights
// rise towards the centers and the cores get a gradient. A texture without mips is boosted by brightness alone.
static const float LampCoreEdge = 0.75; // Neighborhood max channel where the core shaping starts (smoothstep), and where it's complete
static const float LampCoreCenter = 0.93;
static const float LampCoreEdgeShare = 0.35; // Share of the highlights boost the outer edges of the cores keep
// Lamp core tint: as the highlights rise, how much of their excess takes on the color of the neighborhood (times Illumination * Color).
// White lamps in white or grey fixtures stay white, lamps drawn with colored surroundings get it (development bypass "SS2_BYPASS_LAMP_CORE_TINT").
static const float LampCoreTintAmount = 0.5;

struct EmissiveNeighborhood
{
	float3 color; // Gamma space, like the texture
	bool valid;
};

// Call where derivatives are valid (before any discard)
EmissiveNeighborhood SampleEmissiveNeighborhood(Texture2D<float4> tex, SamplerState samplerState, float2 uv)
{
	EmissiveNeighborhood neighborhood;
	neighborhood.color = 0.0;
	neighborhood.valid = false;
	uint width, height, mips;
	tex.GetDimensions(0, width, height, mips);
	if (mips <= 1)
		return neighborhood;
	// The ~8x8 mip, or the one the draw samples if that's already smaller (far away)
	const float level = min(max(tex.CalculateLevelOfDetail(samplerState, uv), log2(float(max(width, height))) - 3.0), float(mips - 1));
	neighborhood.color = tex.SampleLevel(samplerState, uv, level).rgb;
	neighborhood.valid = true;
	return neighborhood;
}

// The light the boosts add on top of the vanilla emissive, in linear (never negative: never below vanilla). Add it to the pixel in linear (see
// "AddEmissiveBoost()"): added in gamma space, on top of the lit part of the lamp, it grew far past what the sliders ask for.
float3 GetEmissiveBoost(float3 emissive, float3 illuminationColor, EmissiveNeighborhood neighborhood, float brightness, float highlights)
{
	const float3 emissiveLinear = DecodeForHDR(emissive);
	const float maxChannel = saturate(max3(emissiveLinear));
	float highlightWeight = maxChannel * maxChannel;
	highlightWeight *= highlightWeight;
	if (neighborhood.valid && !IsBypassed(SS2_BYPASS_LAMP_CORE_SHAPING))
		highlightWeight *= lerp(LampCoreEdgeShare, 1.0, smoothstep(LampCoreEdge, LampCoreCenter, max3(neighborhood.color)));
	// Never below vanilla (the sliders start at 1; an addon without these settings leaves them at 0)
	const float scale = max(brightness, 1.0) * (1.0 + max(highlights - 1.0, 0.0) * highlightWeight);
	if (scale <= 1.0)
		return 0.0;
	float3 boostedLinear = emissiveLinear * scale;
	const float boostedMax = max3(boostedLinear);
	if (boostedMax > 1.0) // Hue preserving (by max channel)
	{
		const float topExcess = max(brightness, 1.0) * max(highlights, 1.0) - 1.0;
		if (neighborhood.valid && !IsBypassed(SS2_BYPASS_LAMP_CORE_TINT))
		{
			const float3 surroundings = DecodeForHDR(neighborhood.color * illuminationColor);
			const float surroundingsMax = max3(surroundings);
			if (surroundingsMax > 1e-4)
			{
				// More as it rises, none at paper white (no seam), at the same max channel. Channels can't drop below vanilla (see the return),
				// so a white core keeps a white base and only its excess takes on the color.
				const float rise = saturate((boostedMax - 1.0) / max(topExcess, 1e-4));
				boostedLinear = lerp(boostedLinear, surroundings * (boostedMax / surroundingsMax), LampCoreTintAmount * rise);
			}
		}
	}
	return max(boostedLinear - emissiveLinear, 0.0);
}

// "pixel" is the material's gamma space output (the lit part plus the vanilla "emissive"), as the game summed them
float3 AddEmissiveBoost(float3 pixel, float3 emissive, float3 boost)
{
	if (all(boost <= 0.0))
		return pixel;
	if (IsBypassed(SS2_BYPASS_LAMP_LINEAR_ADD)) // The old gamma space sum, for A/B
		return max(pixel - emissive, 0.0) + EncodeLikeDisplayComposition(DecodeForHDR(emissive) + boost);
	return EncodeLikeDisplayComposition(DecodeForHDR(pixel) + boost);
}

// HDR lighting: the lightmap atlas is 8 bit and the game baked it clipped (7% of the lit texels sit exactly at 255, in flat discs at the
// centers of the light pools). "Luma_SS2_LightmapReconstruct" measures, per atlas texel, how deep into a clipped disc it is (texels to the nearest
// real falloff edge, atlas gaps and hard shadows excluded); bilinear filtering it gives a smooth, continuous distance.
// The lightmap is then scaled by a dome that leaves 1 with the typical falloff of the edges (median 0.075 per texel, 0.06 is used) and tends to
// 1 + boost: hue preserving (all channels scaled together), and no kink at the edge of the disc. The distance stops at 12 texels, so the deepest
// discs reach 1.51x at boost 1 and 1.60x at boost 2, and no boost gets past 1 + 0.06 * 12 = 1.72x (gamma space: ~2.5x, ~2.8x and ~3.3x brighter).
// "boost" is the applied one ("AppliedLightPoolBoost"): on displays dimmer than the one the slider was tuned on, main.cpp lowers it so the light pools
// keep their perceptual place between paper white and the peak (a lower boost keeps the 0.06 edge slope, so there's still no kink at the disc edge).
// The 0.06 slope and the 12 texel radius ("RADIUS" in Luma_SS2_LightmapReconstruct.hlsl) go together: 1 + 0.06 * 12 = 1.72x is the cap quoted above.
float GetLightmapHDRScale(float clippedDistance, float boost)
{
	static const float edgeSlope = 0.06;
	if (boost <= 0.0) // An addon without the applied value leaves it at 0
		return 1.0;
	return 1.0 + boost * (1.0 - exp(-edgeSlope * clippedDistance / boost));
}

#endif // SS2_DARK_MATERIAL_HLSL
