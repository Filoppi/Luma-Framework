// System Shock 2: 25th Anniversary Remaster - Dark material, world (lightmapped, "Shade" 1) and unlit surfaces: base texture or cube map reflection,
// times lightmap + animated light layers + dynamic lights (unclamped), times the incidence maps, then fog.
// Luma (HDR only): rebuilds the clipped centers of the 8 bit lightmap ("HDR Lighting") and expands the cube map reflections ("HDR Reflections"),
// and writes how much of the pixel these boosts make up to the boost mask.
// Variants: _80336E8B = bilinear lightmap sampling, _A6CC80BC = bicubic lightmap (cubic B-spline from 4 bilinear taps, the game's smooth lightmap option).
#include "Includes/Common.hlsl"
#include "Includes/DarkMaterial.hlsl"

struct DarkLight
{
	float4 position; // w: radius squared
	float4 color; // w: intensity
};

SamplerState uSampletBaseTexture : register(s0);
SamplerState uSampletLightMapTexture : register(s1);
SamplerState uSampletCubeMap : register(s4);
SamplerState uSampletAlphaIncidenceMap : register(s5);
SamplerState uSampletColorIncidenceMap : register(s6);
Texture2D<float4> uTex_tBaseTexture : register(t0);
Texture2D<float4> uTex_tLightMapTexture : register(t1);
StructuredBuffer<DarkLight> lightsArray : register(t2);
StructuredBuffer<float> animLightBrightness : register(t3);
TextureCube<float4> uTex_tCubeMap : register(t4);
Texture2D<float4> uTex_tAlphaIncidenceMap : register(t5);
Texture2D<float4> uTex_tColorIncidenceMap : register(t6);
Texture2D<float> lumaLightmapClippedDistance : register(t7); // Bound by the mod (null when "HDR Lighting" is off), same layout as the lightmap atlas

// The lightmap atlas is 1024x1024 texels
static const float LightmapAtlasSize = 1024.0;
static const float LightmapAtlasTexelSize = 0.000977; // The original's truncated 1 / 1024, as in the dump
static const float OneSixth = 0.166667; // The original's truncated 1 / 6, as in the dump

#if _80336E8B
float3 SampleLightmap(float2 uv)
{
	return uTex_tLightMapTexture.SampleLevel(uSampletLightMapTexture, uv, 0).rgb;
}
#elif _A6CC80BC
// Cubic B-spline filter: 4 bilinear taps on the 1024 texel lightmap atlas
float3 SampleLightmap(float2 uv)
{
	const float2 texelPosition = uv * LightmapAtlasSize + 0.5;
	const float2 texelBase = floor(texelPosition);
	const float2 f = frac(texelPosition);
	const float2 f2 = f * f;
	const float4 slope = f.xxyy * float4(3.0, -3.0, 3.0, -3.0) + float4(-6.0, 3.0, -6.0, 3.0); // x: 3f - 6, y: 3 - 3f (per axis)

	const float2 w0 = f * ((3.0 - f) * f - 3.0) + 1.0; // (1 - f)^3, before the 1/6 scale
	const float2 w1 = (f2 * slope.xz + 4.0) * OneSixth;
	const float2 w01 = w0 * OneSixth + w1;
	const float2 w2 = f * (f * slope.yw + 3.0) + 1.0;
	const float2 w3 = (f * f2) * OneSixth;
	const float2 w23 = w2 * OneSixth + w3;
	const float2 pos0 = texelBase + w1 / w01;
	const float2 pos1 = texelBase + w3 / w23;

	const float4 coordsTop = (float4(pos0.x, pos0.y, pos1.x, pos0.y) + float4(-1.5, -1.5, 0.5, -1.5)) * LightmapAtlasTexelSize;
	const float4 coordsBottom = (float4(pos0.x, pos1.y, pos1.x, pos1.y) + float4(-1.5, 0.5, 0.5, 0.5)) * LightmapAtlasTexelSize;
	const float3 tap00 = uTex_tLightMapTexture.SampleLevel(uSampletLightMapTexture, coordsTop.xy, 0).rgb;
	const float3 tap10 = uTex_tLightMapTexture.SampleLevel(uSampletLightMapTexture, coordsTop.zw, 0).rgb;
	const float3 tap01 = uTex_tLightMapTexture.SampleLevel(uSampletLightMapTexture, coordsBottom.xy, 0).rgb;
	const float3 tap11 = uTex_tLightMapTexture.SampleLevel(uSampletLightMapTexture, coordsBottom.zw, 0).rgb;
	const float3 row0 = w23.x * tap10 + w01.x * tap00;
	const float3 row1 = w23.x * tap11 + w01.x * tap01;
	return w01.y * row0 + w23.y * row1;
}
#endif

// One dynamic light's contribution (unclamped, as the original)
float3 DarkLightContribution(DarkLight light, float3 normal, float3 worldPos)
{
	const float3 toLight = light.position.xyz - worldPos;
	const float nDotL = max(dot(normal, toLight), 0.0);
	const float distanceSquared = dot(toLight, toLight);
	const float remaining = light.position.w - distanceSquared;
	const float inRange = remaining >= 0.0 ? 1.0 : 0.0;
	const float denominator = max(distanceSquared * light.position.w, 0.0001);
	const float attenuation = remaining * (inRange * light.color.w * nDotL) / denominator;
	return attenuation * light.color.rgb;
}

#if TONEMAP_TYPE >= 1
[earlydepthstencil] // For the boost mask writes, so only the visible surfaces write it (the shader neither discards nor writes depth: nothing else changes)
#endif
void main(
	float4 v0 : SV_POSITION0,
	float3 v1 : NORMAL0,
	float3 v2 : FRAGCOORD0,
	float2 v3 : TEXCOORD0,
	float2 w3 : TEXCOORD1,
	float2 v4 : UVSTEP0,
	nointerpolation uint v5 : ALCOUNT0,
	nointerpolation uint w5 : ALINDEX0,
	nointerpolation uint x5 : LIGHTBITS0,
	float4 v6 : COLOR0,
	float4 v7 : FOG0,
	out float4 o0 : SV_TARGET0)
{
#if TONEMAP_TYPE >= 1
	const bool hdr = LumaSettings.DisplayMode == 1;
#endif

	float4 base;
	if (uCubeMap == 1)
	{
		base = uTex_tCubeMap.SampleBias(uSampletCubeMap, DarkCubeMapDirection(v1, v2), uLODBias);
	}
	else
	{
		base = uTex_tBaseTexture.Sample(uSampletBaseTexture, v3.xy);
	}
#if TONEMAP_TYPE >= 1
	const float3 vanillaBase = base.rgb;
	if (hdr && uCubeMap == 1)
		base.rgb = ExpandCubeMapReflection(base.rgb, LumaSettings.GameSettings.AppliedReflectionBoost);
#endif

	float3 lighting;
#if TONEMAP_TYPE >= 1
	float3 vanillaLighting = 1.0;
#endif
	if (uShade == 1)
	{
		float3 lightmap = SampleLightmap(w3.xy);
#if TONEMAP_TYPE >= 1
		const float3 vanillaLightmap = lightmap;
		if (hdr && LumaSettings.GameSettings.AppliedLightPoolBoost > 0.0)
			lightmap *= GetLightmapHDRScale(lumaLightmapClippedDistance.SampleLevel(uSampletLightMapTexture, w3.xy, 0), LumaSettings.GameSettings.AppliedLightPoolBoost);
#endif
		// Animated light layers, stored after the base one in the atlas
		float3 animated = 0.0;
		for (uint i = 0; i < v5;)
		{
			const float brightness = animLightBrightness[i + w5];
			i++;
			animated += brightness * SampleLightmap(float(i) * v4.xy + w3.xy);
		}
		lightmap += animated;

		// Dynamic lights
		float3 dynamic = 0.0;
		uint lightBits = x5;
#if TONEMAP_TYPE >= 1 // Walks the set bits only (lowest first, the same order and sum as the bit by bit walk), most pixels have 0-3 lights
		while (lightBits != 0)
		{
			const uint lightIndex = firstbitlow(lightBits);
			lightBits &= lightBits - 1;
			dynamic += DarkLightContribution(lightsArray[lightIndex], v1.xyz, v2.xyz);
		}
#else
		uint lightIndex = 0;
		while (lightBits != 0)
		{
			[branch]
			if (lightBits & 1)
				dynamic += DarkLightContribution(lightsArray[lightIndex], v1.xyz, v2.xyz);
			lightIndex++;
			lightBits >>= 1;
		}
#endif
		lighting = dynamic + lightmap;
#if TONEMAP_TYPE >= 1
		vanillaLighting = dynamic + vanillaLightmap + animated;
#endif
	}
	else
	{
		lighting = 1.0;
	}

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

	float4 color = float4(colorIncidence, alphaIncidence) * base;
	color *= float4(lighting, 1.0);
	color.w *= v6.w;
	color.xyz = color.xyz * v6.xyz - v7.xyz;
	o0.xyz = v7.w * color.xyz + v7.xyz;
	o0.w = color.w;

	o0 = ClipLikeVanillaInSDR(o0); // SDR: clipped like the original's 8 bit scene (the boost mask is only written in HDR)
#if TONEMAP_TYPE >= 1
	const float3 vanillaColor = v7.w * (colorIncidence * vanillaBase * vanillaLighting * v6.xyz - v7.xyz) + v7.xyz;
	WriteBoostMask(v0, o0.xyz, vanillaColor, o0.w);
#endif
}
