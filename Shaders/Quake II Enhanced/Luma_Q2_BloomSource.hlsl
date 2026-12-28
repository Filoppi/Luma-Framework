#include "Includes/Common.hlsl"
#include "Includes/HDR.hlsl"

Texture2D<float4> sourceTexture : register(t0);
RWTexture2D<float4> outputTexture : register(u0);

#define TILE 8
#define APRON 1
#define CACHE (TILE + 2 * APRON)

groupshared float3 cachedLinear[CACHE * CACHE];

uint CacheIndex(int2 p)
{
	return p.y * CACHE + p.x;
}

float3 LoadLinear(int2 pixel, int2 activeSize)
{
	pixel = clamp(pixel, 0, activeSize - 1);
	const float3 color = DecodeForHDR(max(sourceTexture.Load(int3(pixel, 0)).rgb, 0.0));
	if (!all(isfinite(color)))
		return 0.0;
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
	// Clamp to active render subrect when r_resolutionscale < 1.0 without SR.
	const int2 activeSize = (LumaData.CustomData1 > 0u && LumaData.CustomData2 > 0u) ? min(int2(LumaData.CustomData1, LumaData.CustomData2), size) : size;

	const int2 origin = int2(groupId.xy * TILE) - APRON;
	for (uint i = groupIndex; i < CACHE * CACHE; i += TILE * TILE)
		cachedLinear[i] = LoadLinear(origin + int2(i % CACHE, i / CACHE), activeSize);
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
