// System Shock 2: 25th Anniversary Remaster - Dark material, objects: base texture or cube map reflection, times the vertex lighting (unclamped,
// see VS 0x6FEB3DA7), times the incidence maps, then fog.
// Luma (HDR only): expands the cube map reflections ("HDR Reflections") and the self-illumination of lamps, screens and indicator lights
// ("Emissive Brightness" and "Emissive Highlights"), and writes how much of the pixel these boosts make up to the boost mask.
// Luma: with ENABLE_SS2_MOTION_VECTORS (see Includes/SS2MotionVectors.hlsl) it also writes the motion vector to SV_Target1.
// Variants: _F9570072 = plain objects (0xF9570072), _B93962EF = alpha test objects (0xB93962EF): they also discard below the draw's alpha reference,
// and their boost mask write only happens where boosted (they discard, so they can't use early depth, and their hidden pixels run too).
#include "Includes/Common.hlsl"
#if _B93962EF
#define DARK_MATERIAL_PARAMS_REGISTER b2
#endif
#include "Includes/SS2MotionVectors.hlsl"
// The boost mask UAVs are at u2/u3 (DarkMaterial.hlsl's defaults): the motion vector is the second render target, UAVs share the output slot space
#include "Includes/DarkMaterial.hlsl"

#if _B93962EF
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
#endif

SamplerState uSampletBaseTexture : register(s0);
SamplerState uSampletCubeMap : register(s4);
SamplerState uSampletAlphaIncidenceMap : register(s5);
SamplerState uSampletColorIncidenceMap : register(s6);
Texture2D<float4> uTex_tBaseTexture : register(t0);
#if _B93962EF
StructuredBuffer<darkMDDrawCmd_s> drawCommandsArray : register(t1);
#endif
TextureCube<float4> uTex_tCubeMap : register(t4);
Texture2D<float4> uTex_tAlphaIncidenceMap : register(t5);
Texture2D<float4> uTex_tColorIncidenceMap : register(t6);
#if TONEMAP_TYPE >= 1
#if !_B93962EF
[earlydepthstencil] // For the boost mask writes, so only the visible surfaces write it (the shader neither discards nor writes depth: nothing else changes)
#endif
#endif
void main(
	float4 v0 : SV_POSITION0,
	float3 v1 : NORMAL0,
	float3 v2 : FRAGCOORD0,
	float2 v3 : TEXCOORD0,
	float4 v4 : COLOR0,
	float4 v5 : FOG0,
#if ENABLE_SS2_MOTION_VECTORS
	float3 vPrevWorldPos : PREVWORLDPOS0,
#endif
	out float4 o0 : SV_TARGET0
#if ENABLE_SS2_MOTION_VECTORS
	, out float2 oMotion : SV_TARGET1
	, out float oCharacter : SV_TARGET2 // The character mask (see "SS2MV_Character"): the motion blur gives creatures their own strength
#endif
	)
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
		if (LumaSettings.DisplayMode == 1 && uShade == 1 && any(uIllumination.rgb > 0.0))
			emissiveNeighborhood = SampleEmissiveNeighborhood(uTex_tBaseTexture, uSampletBaseTexture, v3.xy);
#endif
	}
#if _B93962EF
	if (base.w - drawCommandsArray[nDrawIndex].uAlphaRef < 0.0)
		discard;
#endif
#if TONEMAP_TYPE >= 1
	const float3 vanillaBase = base.rgb * v4.rgb;
	if (LumaSettings.DisplayMode == 1 && uCubeMap == 1)
		base.rgb = ExpandCubeMapReflection(base.rgb, LumaSettings.GameSettings.AppliedReflectionBoost);
#endif
	const float4 texel = base;
	base *= v4;
#if TONEMAP_TYPE >= 1
	// Self-illuminated objects: the VS adds the material's Illumination to the vertex lighting (v4 = (lighting + Illumination) * Color when shaded),
	// so their own light is texel * Illumination * Color. Boost only that part, the lit part stays as is.
	if (LumaSettings.DisplayMode == 1 && uShade == 1 && any(uIllumination.rgb > 0.0))
	{
		const float3 illuminationColor = uIllumination.rgb * uColor.rgb;
		const float3 emissive = texel.rgb * illuminationColor;
		const float3 emissiveBoost = GetEmissiveBoost(emissive, illuminationColor, emissiveNeighborhood, LumaSettings.GameSettings.AppliedEmissiveBrightness, LumaSettings.GameSettings.AppliedEmissiveHighlights);
		base.rgb = AddEmissiveBoost(base.rgb, emissive, emissiveBoost);
	}
#endif

#if TONEMAP_TYPE >= 1
	// Both incidence maps share the angle and the distance, only their max distance differs
	float2 incidenceBase = 0.0;
	if (uAlphaIncidenceMap == 1 || uColorIncidenceMap == 1)
		incidenceBase = DarkIncidenceBase(v1, v2);
#define ALPHA_INCIDENCE_COORDS DarkIncidenceCoordsFromBase(incidenceBase, uAlphaIncidenceMaxDist)
#define COLOR_INCIDENCE_COORDS DarkIncidenceCoordsFromBase(incidenceBase, uColorIncidenceMaxDist)
#else
#define ALPHA_INCIDENCE_COORDS DarkIncidenceCoords(v1, v2, uAlphaIncidenceMaxDist)
#define COLOR_INCIDENCE_COORDS DarkIncidenceCoords(v1, v2, uColorIncidenceMaxDist)
#endif
	float alphaIncidence = 1.0;
	if (uAlphaIncidenceMap == 1)
		alphaIncidence = uTex_tAlphaIncidenceMap.SampleLevel(uSampletAlphaIncidenceMap, ALPHA_INCIDENCE_COORDS, 0).x;
	float3 colorIncidence = 1.0;
	if (uColorIncidenceMap == 1)
		colorIncidence = uTex_tColorIncidenceMap.SampleLevel(uSampletColorIncidenceMap, COLOR_INCIDENCE_COORDS, 0).xyz;

	o0.w = alphaIncidence * base.w;
	const float3 color = base.xyz * colorIncidence - v5.xyz;
	o0.xyz = v5.w * color + v5.xyz;
	o0 = ClipLikeVanillaInSDR(o0); // SDR: clipped like the original's 8 bit scene (the boost mask is only written in HDR)
#if TONEMAP_TYPE >= 1
	const float3 vanillaColor = v5.w * (vanillaBase * colorIncidence - v5.xyz) + v5.xyz;
#if _B93962EF
	WriteBoostMask(v0, o0.xyz, vanillaColor, o0.w, true);
#else
	WriteBoostMask(v0, o0.xyz, vanillaColor, o0.w);
#endif
#endif

#if ENABLE_SS2_MOTION_VECTORS
	// Motion vector (UV space, previous minus current) of this pixel's surface point: the interpolated world position and last frame's one
	// (the same one for objects without history), projected per pixel with this frame's and last frame's camera. Skipped (and not written) when b10 isn't
	// the mod's: the draw has no motion vector target.
	oMotion = 0.0;
	oCharacter = SS2MV_Character != 0 ? 1.0 : 0.0;
	if (SS2MV_Enabled != 0)
		oMotion = SS2MV_Motion(v2, vPrevWorldPos);
#endif
}
