#ifndef SS2_VIDEO_HLSL
#define SS2_VIDEO_HLSL

// Video decoding helpers (Luma path only). "VideoYCbCrToRGB()" is in HDR.hlsl.
#include "HDR.hlsl"

static const float VideoDebandFullTurn = 6.2831853; // 2 pi: the deband offset's random angle, in radians
static const float VideoHDMinHeight = 576.0; // Videos taller than this (the luma plane's height) are decoded as BT.709, the others as BT.601 (see "VideoYCbCrToRGB()")
static const float VideoDebandReferenceHeight = 1080.0; // The video height the deband range of 16 texels is for

// Each video shader defines this (it knows its planes): returns 8 bit limited range Y'CbCr as UNORM, chroma bicubic or bilinear.
float3 SampleVideoYCbCr(float2 uv, bool bicubicChroma);

// Catmull-Rom bicubic in 9 bilinear fetches (the two middle taps of each axis are merged into one bilinear fetch, a standard optimization).
// Needs a linear filtering sampler. Then clamped ("anti ringing") to the 4 texels around "uv", so sharp color edges don't get over/undershoot halos.
// Returns the first two channels (the 3 plane videos only read ".x", the clamp of ".y" is optimized away there).
float2 SampleChromaBicubic(Texture2D<float4> tex, SamplerState samp, float2 uv)
{
	float2 size;
	tex.GetDimensions(size.x, size.y);
	const float2 invSize = 1.0 / size;

	const float2 samplePos = uv * size;
	const float2 texPos1 = floor(samplePos - 0.5) + 0.5;
	const float2 f = samplePos - texPos1;

	const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
	const float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
	const float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
	const float2 w3 = f * f * (-0.5 + 0.5 * f);
	const float2 w12 = w1 + w2;

	const float2 pos0 = (texPos1 - 1.0) * invSize;
	const float2 pos12 = (texPos1 + w2 / w12) * invSize;
	const float2 pos3 = (texPos1 + 2.0) * invSize;

	float2 result = 0.0;
	result += tex.SampleLevel(samp, float2(pos0.x, pos0.y), 0).xy * w0.x * w0.y;
	result += tex.SampleLevel(samp, float2(pos12.x, pos0.y), 0).xy * w12.x * w0.y;
	result += tex.SampleLevel(samp, float2(pos3.x, pos0.y), 0).xy * w3.x * w0.y;
	result += tex.SampleLevel(samp, float2(pos0.x, pos12.y), 0).xy * w0.x * w12.y;
	result += tex.SampleLevel(samp, float2(pos12.x, pos12.y), 0).xy * w12.x * w12.y;
	result += tex.SampleLevel(samp, float2(pos3.x, pos12.y), 0).xy * w3.x * w12.y;
	result += tex.SampleLevel(samp, float2(pos0.x, pos3.y), 0).xy * w0.x * w3.y;
	result += tex.SampleLevel(samp, float2(pos12.x, pos3.y), 0).xy * w12.x * w3.y;
	result += tex.SampleLevel(samp, float2(pos3.x, pos3.y), 0).xy * w3.x * w3.y;

	const float4 nearX = tex.GatherRed(samp, uv);
	const float4 nearY = tex.GatherGreen(samp, uv);
	result.x = clamp(result.x, min(min(nearX.x, nearX.y), min(nearX.z, nearX.w)), max(max(nearX.x, nearX.y), max(nearX.z, nearX.w)));
	result.y = clamp(result.y, min(min(nearY.x, nearY.y), min(nearY.z, nearY.w)), max(max(nearY.x, nearY.y), max(nearY.z, nearY.w)));
	return result;
}

// Deband in Y'CbCr, where the 8 bit quantization and the compression flattening happened.
// Each pass averages 4 samples at a random angle and distance (up to 16 texels on a 1080p video, the same share of the image at any resolution)
// and takes the average, per channel, only where it's within the threshold of the current value: smooth steps are averaged away, real detail
// (larger differences) is kept. The second pass reaches further with half the threshold. Random per pixel and per frame, so the leftover pattern is noise.
// "strength" 0-1 maps to a threshold of 0-2 8 bit codes. The output is float, so the smoothed values aren't quantized again.
float3 DebandVideoYCbCr(float3 ycbcr, float2 uv, float2 lumaSize, float strength)
{
	if (strength <= 0.0)
		return ycbcr;

	const float threshold = strength * (2.0 / 255.0);
	const float range = 16.0 * (lumaSize.y / VideoDebandReferenceHeight);
	const float frameSeed = frac(LumaSettings.FrameIndex * 0.6180339887) + 0.5;

	[unroll]
	for (int i = 1; i <= 2; i++)
	{
		const float3 random = NRand3(uv + i * 0.3719, frameSeed);
		const float distance = max(range * (i / 2.0) * random.x, 1.0);
		const float angle = random.y * VideoDebandFullTurn;
		float2 offset;
		sincos(angle, offset.y, offset.x);
		offset *= distance / lumaSize;

		const float3 average = 0.25 * (SampleVideoYCbCr(uv + offset, false) + SampleVideoYCbCr(uv - offset, false)
			+ SampleVideoYCbCr(uv + float2(-offset.y, offset.x), false) + SampleVideoYCbCr(uv + float2(offset.y, -offset.x), false));
		const float3 difference = abs(ycbcr - average);
		ycbcr = (difference < (threshold / i)) ? average : ycbcr;
	}
	return ycbcr;
}

// The Luma path's tail of the video shaders, after the planes are sampled: debanding, decode to RGB (clamped), and optionally expand to HDR with PumboAutoHDR.
// "lumaSize" is the luma plane's size.
float3 VideoYCbCrToOutputRGB(float3 ycbcr, float2 uv, float2 lumaSize)
{
	ycbcr = DebandVideoYCbCr(ycbcr, uv, lumaSize, LumaSettings.GameSettings.VideoDeband);
	float3 rgb = saturate(VideoYCbCrToRGB(ycbcr, lumaSize.y > VideoHDMinHeight));
	if (LumaSettings.DisplayMode == 1 && LumaSettings.GameSettings.VideoAutoHDR > 0.0)
	{
		float3 linearColor = DecodeForHDR(rgb);
		linearColor = PumboAutoHDR(linearColor, lerp(sRGB_WhiteLevelNits, LumaSettings.PeakWhiteNits, LumaSettings.GameSettings.VideoAutoHDR), LumaSettings.GamePaperWhiteNits);
		rgb = EncodeLikeDisplayComposition(linearColor);
	}
	return rgb;
}

#endif // SS2_VIDEO_HLSL
