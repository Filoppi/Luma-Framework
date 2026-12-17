// System Shock 2: 25th Anniversary Remaster - bloom prefilter ("PostProcess_Bloom", inferred to be the "r_bloom" bloom): keep the pixels brighter than the threshold.
// Same as the Dark bloom prefilter: clamp the input back to the vanilla (8 bit) range so the bloom energy matches vanilla.
#include "Includes/Common.hlsl"
#include "Includes/DevFlags.hlsl" // "IsBypassed()"

cbuffer PostProcess_Bloom : register(b0)
{
	float uBloomThreshold : packoffset(c0.x);
}

SamplerState uSampletBloomTex : register(s0);
Texture2D<float4> uTex_tBloomTex : register(t0);

void main(
	float4 v0 : SV_POSITION0,
	float2 v1 : TEXCOORD0,
	out float4 o0 : SV_TARGET0)
{
	float3 color = uTex_tBloomTex.Sample(uSampletBloomTex, v1.xy).rgb;
#if TONEMAP_TYPE >= 1
	if (!IsBypassed(SS2_BYPASS_BLOOM_CLAMP))
		color = saturate(color);
#endif
	const float luminance = dot(float3(0.2125, 0.7154, 0.0721), color);
	const float keep = (max(luminance - uBloomThreshold, 0.0) > 0.0) ? 1.0 : 0.0; // Vanilla: "lt" + "itof" of the negated mask, fxc emits "and" here: same 0/1 result
	o0.rgb = keep * color;
	o0.w = 1.0;
}
