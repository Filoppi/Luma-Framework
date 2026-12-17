#ifndef SS2_SMAA_HDR_HLSL
#define SS2_SMAA_HDR_HLSL

// The game's SMAA (luma edge detection, then neighborhood blending) was made for the 8 bit scene of vanilla, with values clipped to 0-1.
// The scene is now unclamped, so values above 1 (overbright lighting, up to ~30x on objects) would get edges detected against an absolute
// 0.05 luminance step and be blended at full weight, which leaves bright edges jagged or fringed. Both passes work on a compressed copy instead:
// identity up to 1 (so the whole SDR range is exactly vanilla) and smoothly bounded above it ("2 - 1/x": value and slope match at 1, max 2),
// inverted after blending. Development builds can bypass it ("SS2_BYPASS_SMAA_HDR").
#include "DevFlags.hlsl" // "IsBypassed()"

bool SMAAHDREnabled()
{
	return !IsBypassed(SS2_BYPASS_SMAA_HDR);
}

float SMAACompress(float x)
{
	return x <= 1.0 ? x : (2.0 - 1.0 / x);
}

float SMAADecompress(float y)
{
	return y <= 1.0 ? y : (1.0 / max(2.0 - y, 1e-6));
}

// Scales the color by its max channel, keeping the hue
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

// Bilinear sample (like the game's linear clamp sampler) of the compressed color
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

#endif // SS2_SMAA_HDR_HLSL
