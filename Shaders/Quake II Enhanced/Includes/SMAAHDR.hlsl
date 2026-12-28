#ifndef Q2_SMAA_HDR_HLSL
#define Q2_SMAA_HDR_HLSL

#include "DevFlags.hlsl"

bool SMAAHDREnabled()
{
	return !IsBypassed(Q2_BYPASS_SMAA_HDR);
}

// Identity <= 1, smoothly bounded to < 2 above 1 (value and slope match at 1).
float SMAACompress(float x)
{
	return x <= 1.0 ? x : (2.0 - 1.0 / x);
}

float SMAADecompress(float y)
{
	return y <= 1.0 ? y : (1.0 / max(2.0 - y, 1e-6));
}

float3 SMAACompressColor(float3 color)
{
	const float m = max(max(color.r, color.g), color.b);
	return m > 1.0 ? color * (SMAACompress(m) / m) : color;
}

float3 SMAADecompressColor(float3 color)
{
	const float m = max(max(color.r, color.g), color.b);
	return m > 1.0 ? color * (SMAADecompress(m) / m) : color;
}

float4 SMAASampleCompressed(Texture2D<float4> tex, float2 uv)
{
	uint width, height;
	tex.GetDimensions(width, height);
	const float2 pos = uv * float2(width, height) - 0.5;
	const float2 f = frac(pos);
	const int2 base = int2(floor(pos));
	const int2 last = int2(width, height) - 1;
	float4 c00 = tex.Load(int3(clamp(base, 0, last), 0));
	float4 c10 = tex.Load(int3(clamp(base + int2(1, 0), 0, last), 0));
	float4 c01 = tex.Load(int3(clamp(base + int2(0, 1), 0, last), 0));
	float4 c11 = tex.Load(int3(clamp(base + int2(1, 1), 0, last), 0));
	c00.rgb = SMAACompressColor(c00.rgb);
	c10.rgb = SMAACompressColor(c10.rgb);
	c01.rgb = SMAACompressColor(c01.rgb);
	c11.rgb = SMAACompressColor(c11.rgb);
	return lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y);
}

#endif
