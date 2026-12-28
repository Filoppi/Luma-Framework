// System Shock 2: 25th Anniversary Remaster - Dark bloom prefilter ("PostProcess_DarkBloom"): threshold and desaturate the scene.
// The vanilla scene buffer was 8 bit (inferred), so the prefilter never saw values above 1. Luma's upgraded buffers keep them, which gave ~1.5x the
// vanilla bloom energy: clamp the input back to the vanilla range.
#include "Includes/Common.hlsl"
#include "Includes/DevFlags.hlsl" // "IsBypassed()"

cbuffer PostProcess_DarkBloom : register(b0)
{
	float uBloomThreshold : packoffset(c0.x);
	float uBloomSaturation : packoffset(c0.y);
}

SamplerState uSampletBloomTex : register(s0);
Texture2D<float4> uTex_tBloomTex : register(t0);

void main(
	float4 v0 : SV_POSITION0,
	float2 v1 : TEXCOORD0,
	out float4 o0 : SV_TARGET0)
{
	float4 color = uTex_tBloomTex.Sample(uSampletBloomTex, v1.xy);
#if TONEMAP_TYPE >= 1
	if (!IsBypassed(SS2_BYPASS_BLOOM_CLAMP))
		color.rgb = saturate(color.rgb);
#endif
	float3 thresholded = max(color.rgb - uBloomThreshold, 0.0);
	const float luminance = dot(thresholded, float3(0.2125, 0.7154, 0.0721));
	o0.rgb = uBloomSaturation * (luminance - thresholded) + thresholded;
	o0.w = color.w;
}
