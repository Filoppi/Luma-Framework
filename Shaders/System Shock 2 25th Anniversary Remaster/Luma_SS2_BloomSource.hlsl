// System Shock 2: 25th Anniversary Remaster - Luma Bloom source: the final composite's scene (gamma space) decoded to linear with the same decode
// as the HDR conversion, then Karis averaged (cross pattern, like "Luma_KarisAverage") so single bright pixels don't flicker in the bloom.
// The boosts above SDR white (HDR lighting, reflections, emissives) are taken out first: the glow stays the game's, only the light sources get brighter.
#include "Includes/Common.hlsl"
#include "Includes/HDR.hlsl"

Texture2D<float4> sourceTexture : register(t0);
Texture2D<float> boostMask : register(t1); // How much of each pixel the boosts make up (null when off, or with the dev bypass: then 0), scene sized
RWTexture2D<float4> outputTexture : register(u0);

float3 LoadLinear(int2 pixel, int2 size)
{
	pixel = clamp(pixel, 0, size - 1); // Clamp at the edges instead of reading black
	const float unboostedScale = 1.0 - saturate(boostMask.Load(int3(pixel, 0)));
	const float3 color = DecodeForHDR(max(sourceTexture.Load(int3(pixel, 0)).rgb * unboostedScale, 0.0));
	return all(isfinite(color)) ? color : 0.0;
}

float GetKarisWeight(float3 color)
{
	return rcp(1.0 + GetLuminance(color));
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
	uint width, height;
	sourceTexture.GetDimensions(width, height);
	if (dtid.x >= width || dtid.y >= height)
		return;
	const int2 size = int2(width, height);
	const int2 pixel = int2(dtid.xy);

	const float3 samples[5] = {
		LoadLinear(pixel + int2(0, -1), size),
		LoadLinear(pixel + int2(-1, 0), size),
		LoadLinear(pixel, size),
		LoadLinear(pixel + int2(1, 0), size),
		LoadLinear(pixel + int2(0, 1), size),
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
