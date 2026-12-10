// System Shock 2: 25th Anniversary Remaster - Dark material, objects with an alpha test: base texture or cube map reflection, discarded below the draw's alpha reference,
// times the vertex lighting (unclamped, see VS 0x6FEB3DA7), times the incidence maps, then fog.
// Luma (HDR only): as the plain objects shader (0xF9570072), expands the cube map reflections ("HDR Reflections") and the self-illumination of lamps,
// screens and indicator lights ("Emissive Brightness" and "Emissive Highlights"), and writes how much of the pixel these boosts make up to the boost mask
// (only where boosted: it discards, so it can't use early depth, and its hidden pixels run too).
#include "Includes/Common.hlsl"
#define DARK_MATERIAL_PARAMS_REGISTER b2
#include "Includes/DarkMaterial.hlsl"

cbuffer DarkNewParams : register(b1)
{
	float2 uTerrainScale;
	float2 uLightMapDimensions;
	float uFogStart;
	float uFogEnd;
	int uFogEnabled;
	int nDrawIndex;
	int iFogZonePlusOne;
	int pad0;
	int pad1;
	int pad2;
};

struct darkMDDrawCmd_s
{
	float4 sk[3]; // DarkModelShapeKeyParams (uSKParam, uSKWeight, uTexU + padding), unused
	float4 ambientColor;
	int nLightStart;
	int nLightBits;
	int nTransformStart;
	float uAlphaRef;
};

SamplerState uSampletBaseTexture : register(s0);
SamplerState uSampletCubeMap : register(s4);
SamplerState uSampletAlphaIncidenceMap : register(s5);
SamplerState uSampletColorIncidenceMap : register(s6);
Texture2D<float4> uTex_tBaseTexture : register(t0);
StructuredBuffer<darkMDDrawCmd_s> drawCommandsArray : register(t1);
TextureCube<float4> uTex_tCubeMap : register(t4);
Texture2D<float4> uTex_tAlphaIncidenceMap : register(t5);
Texture2D<float4> uTex_tColorIncidenceMap : register(t6);

void main(
	float4 v0 : SV_POSITION0,
	float3 v1 : NORMAL0,
	float3 v2 : FRAGCOORD0,
	float2 v3 : TEXCOORD0,
	float4 v4 : COLOR0,
	float4 v5 : FOG0,
	out float4 o0 : SV_TARGET0)
{
	float4 base;
#if TONEMAP_TYPE >= 1
	EmissiveNeighborhood emissiveNeighborhood = (EmissiveNeighborhood)0;
#endif
	if (uCubeMap == 1)
	{
		base = uTex_tCubeMap.SampleBias(uSampletCubeMap, DarkCubeMapDirection(v1, v2), uLODBias);
	}
	else
	{
		base = uTex_tBaseTexture.Sample(uSampletBaseTexture, v3.xy);
#if TONEMAP_TYPE >= 1
		if (LumaSettings.DisplayMode == 1 && uShade == 1 && any(uIllumination.rgb > 0.0)) // Before the discard (it needs derivatives)
			emissiveNeighborhood = SampleEmissiveNeighborhood(uTex_tBaseTexture, uSampletBaseTexture, v3.xy);
#endif
	}

	if (base.w - drawCommandsArray[nDrawIndex].uAlphaRef < 0.0)
		discard;
#if TONEMAP_TYPE >= 1
	const float3 vanillaBase = base.rgb * v4.rgb;
	if (LumaSettings.DisplayMode == 1 && uCubeMap == 1)
		base.rgb = ExpandCubeMapReflection(base.rgb, LumaSettings.GameSettings.AppliedReflectionBoost);
	const float4 texel = base;
#endif
	base *= v4;
#if TONEMAP_TYPE >= 1
	// Self-illuminated objects: their own light is texel * Illumination * Color (see the plain objects shader), only that part is boosted
	if (LumaSettings.DisplayMode == 1 && uShade == 1 && any(uIllumination.rgb > 0.0))
	{
		const float3 illuminationColor = uIllumination.rgb * uColor.rgb;
		const float3 emissive = texel.rgb * illuminationColor;
		const float3 emissiveBoost = GetEmissiveBoost(emissive, illuminationColor, emissiveNeighborhood, LumaSettings.GameSettings.AppliedEmissiveBrightness, LumaSettings.GameSettings.AppliedEmissiveHighlights);
		base.rgb = AddEmissiveBoost(base.rgb, emissive, emissiveBoost);
	}
#endif

	float alphaIncidence = 1.0;
	if (uAlphaIncidenceMap == 1)
		alphaIncidence = uTex_tAlphaIncidenceMap.SampleLevel(uSampletAlphaIncidenceMap, DarkIncidenceCoords(v1, v2, uAlphaIncidenceMaxDist), 0).x;
	float3 colorIncidence = 1.0;
	if (uColorIncidenceMap == 1)
		colorIncidence = uTex_tColorIncidenceMap.SampleLevel(uSampletColorIncidenceMap, DarkIncidenceCoords(v1, v2, uColorIncidenceMaxDist), 0).xyz;

	o0.w = alphaIncidence * base.w;
	const float3 color = base.xyz * colorIncidence - v5.xyz;
	o0.xyz = v5.w * color + v5.xyz;
	o0 = ClipLikeVanillaInSDR(o0); // SDR: clipped like the original's 8 bit scene (the boost mask is only written in HDR)
#if TONEMAP_TYPE >= 1
	const float3 vanillaColor = v5.w * (vanillaBase * colorIncidence - v5.xyz) + v5.xyz;
	WriteBoostMask(v0, o0.xyz, vanillaColor, o0.w, true);
#endif
}
