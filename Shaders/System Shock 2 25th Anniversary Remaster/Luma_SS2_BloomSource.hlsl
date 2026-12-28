// System Shock 2: 25th Anniversary Remaster - Luma Bloom source: the final composite's scene (gamma space) decoded to linear with the same decode
// as the HDR conversion, then Karis averaged (cross pattern, like "Luma_KarisAverage") so single bright pixels don't flicker in the bloom.
// The boosts above SDR white (HDR lighting, reflections, emissives) are taken out first: the glow stays the game's, only the light sources get brighter.
// Each 8x8 group decodes its 10x10 apron once into groupshared memory (mask and decode included, 100 texels instead of 5 per pixel = 320), the
// Karis average then reads from there: the same values and the same sum order as decoding per tap.
#include "Includes/Common.hlsl"
#include "Includes/HDR.hlsl"

Texture2D<float4> sourceTexture : register(t0);
Texture2D<float> boostMask : register(t1); // How much of each pixel the boosts make up (null when off, or with the dev bypass: then 0), read by UV like the final composite
RWTexture2D<float4> outputTexture : register(u0);

#define TILE 8
#define APRON 1 // The cross pattern reaches one texel out (no corners)
#define CACHE (TILE + 2 * APRON)

groupshared float3 cachedLinear[CACHE * CACHE];

uint CacheIndex(int2 p)
{
	return p.y * CACHE + p.x;
}

float3 LoadLinear(int2 pixel, int2 size)
{
	pixel = clamp(pixel, 0, size - 1); // Clamp at the edges instead of reading black
	const float unboostedScale = 1.0 - saturate(LoadBoostMask(boostMask, (pixel + 0.5) / size)); // By the pixel centre's UV, as the final composite does (the same texel at equal sizes)
	const float3 color = DecodeForHDR(max(sourceTexture.Load(int3(pixel, 0)).rgb * unboostedScale, 0.0));
	if (!all(isfinite(color)))
		return 0.0;
	// Safety net: values beyond the tone mapper's white clip display as white anyway, and a transient spike from an upstream pass (e.g. a wrong
	// exposure for a few frames) must not turn into a screen-wide bloom. Hue preserving: the max channel is scaled down to the ceiling.
	const float ceiling = max(LumaSettings.GameSettings.PrismWhiteClip, 1.0);
	const float maxChannel = max(color.r, max(color.g, color.b));
	return maxChannel > ceiling ? color * (ceiling / maxChannel) : color;
}

float GetKarisWeight(float3 color)
{
	return rcp(1.0 + GetLuminance(color));
}

[numthreads(TILE, TILE, 1)]
void main(uint3 dtid : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
	uint width, height;
	sourceTexture.GetDimensions(width, height);
	const int2 size = int2(width, height);

	// The whole group fills the cache (also threads outside the texture: the apron of the edge groups needs them), then waits
	const int2 origin = int2(groupId.xy * TILE) - APRON;
	for (uint i = groupIndex; i < CACHE * CACHE; i += TILE * TILE)
		cachedLinear[i] = LoadLinear(origin + int2(i % CACHE, i / CACHE), size);
	GroupMemoryBarrierWithGroupSync();

	if (dtid.x >= width || dtid.y >= height)
		return;
	const int2 local = int2(groupThreadId.xy) + APRON;

	const float3 samples[5] = {
		cachedLinear[CacheIndex(local + int2(0, -1))],
		cachedLinear[CacheIndex(local + int2(-1, 0))],
		cachedLinear[CacheIndex(local)],
		cachedLinear[CacheIndex(local + int2(1, 0))],
		cachedLinear[CacheIndex(local + int2(0, 1))],
	};
	float4 sum = 0.0;
	[unroll]
	for (int i = 0; i < 5; i++)
	{
		const float weight = GetKarisWeight(samples[i]);
		sum += float4(samples[i] * weight, weight);
	}
	outputTexture[dtid.xy] = float4(sum.rgb / sum.a, 1.0);
}
