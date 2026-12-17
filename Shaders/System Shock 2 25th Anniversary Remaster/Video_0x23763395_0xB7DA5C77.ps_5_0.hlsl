// System Shock 2: 25th Anniversary Remaster - video. One file for two variants (compiled once per hash):
// _23763395: 3 planes (Y, Cb, Cr). _B7DA5C77: 2 planes (NV12 style, Y + interleaved CbCr).
// Both: limited range BT.601 YUV to RGB (rounded coefficients), with no clamp.
// Luma (TONEMAP_TYPE 1): HD videos decode with BT.709 (see "VideoYCbCrToRGB()"), optional bicubic chroma upscaling and debanding (see "Includes/Video.hlsl"),
// then clamp (vanilla clipped in an 8 bit buffer, the upgraded float buffers would keep out of range values) and optionally expand to HDR with PumboAutoHDR.
#include "Includes/Common.hlsl"
#include "Includes/Video.hlsl"

SamplerState uSampletYUVSamp0 : register(s0);
SamplerState uSampletYUVSamp1 : register(s1);
#if _23763395
SamplerState uSampletYUVSamp2 : register(s2);
#endif
Texture2D<float4> uTex_tYUVSamp0 : register(t0);
Texture2D<float4> uTex_tYUVSamp1 : register(t1);
#if _23763395
Texture2D<float4> uTex_tYUVSamp2 : register(t2);
#endif

float3 SampleVideoYCbCr(float2 uv, bool bicubicChroma)
{
	float3 ycbcr;
	ycbcr.x = uTex_tYUVSamp0.SampleLevel(uSampletYUVSamp0, uv, 0).x;
#if _23763395
	if (bicubicChroma)
	{
		ycbcr.y = SampleChromaBicubic(uTex_tYUVSamp1, uSampletYUVSamp1, uv).x;
		ycbcr.z = SampleChromaBicubic(uTex_tYUVSamp2, uSampletYUVSamp2, uv).x;
	}
	else
	{
		ycbcr.y = uTex_tYUVSamp1.SampleLevel(uSampletYUVSamp1, uv, 0).x;
		ycbcr.z = uTex_tYUVSamp2.SampleLevel(uSampletYUVSamp2, uv, 0).x;
	}
#else
	if (bicubicChroma) // A real branch: "?:" evaluates both sides, which paid the 9 taps and 2 gathers of the bicubic with the option off
		ycbcr.yz = SampleChromaBicubic(uTex_tYUVSamp1, uSampletYUVSamp1, uv);
	else
		ycbcr.yz = uTex_tYUVSamp1.SampleLevel(uSampletYUVSamp1, uv, 0).xy;
#endif
	return ycbcr;
}

void main(
	float4 v0 : SV_POSITION0,
	float2 v1 : TEXCOORD0,
	float4 v2 : COLOR0,
	out float4 o0 : SV_TARGET0)
{
#if TONEMAP_TYPE >= 1
	float2 lumaSize;
	uTex_tYUVSamp0.GetDimensions(lumaSize.x, lumaSize.y);
	float3 ycbcr = SampleVideoYCbCr(v1.xy, LumaSettings.GameSettings.VideoBicubicChroma > 0.0);
	o0.rgb = VideoYCbCrToOutputRGB(ycbcr, v1.xy, lumaSize);
	o0.w = 1.0;
#elif _23763395
	float3 yuv;
	yuv.x = uTex_tYUVSamp0.SampleLevel(uSampletYUVSamp0, v1.xy, 0).x;
	yuv.y = uTex_tYUVSamp1.SampleLevel(uSampletYUVSamp1, v1.xy, 0).x;
	yuv.z = uTex_tYUVSamp2.SampleLevel(uSampletYUVSamp2, v1.xy, 0).x;
	yuv -= float3(0.0625, 0.5, 0.5);
	o0.x = dot(yuv.xz, float2(1.164, 1.596));
	o0.y = dot(yuv.xyz, float3(1.164, -0.391, -0.813));
	o0.z = dot(yuv.xy, float2(1.164, 2.018));
	o0.w = 1.0;
#else
	float3 yuv;
	yuv.x = uTex_tYUVSamp0.SampleLevel(uSampletYUVSamp0, v1.xy, 0).x;
	yuv.yz = uTex_tYUVSamp1.SampleLevel(uSampletYUVSamp1, v1.xy, 0).xy;
	yuv -= float3(0.0625, 0.5, 0.5);
	o0.x = dot(yuv.xz, float2(1.164, 1.596));
	o0.y = dot(yuv.xyz, float3(1.164, -0.391, -0.813));
	o0.z = dot(yuv.xy, float2(1.164, 2.018));
	o0.w = 1.0;
#endif
}
