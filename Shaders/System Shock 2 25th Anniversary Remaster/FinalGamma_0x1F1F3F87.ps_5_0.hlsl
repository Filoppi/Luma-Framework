// System Shock 2: 25th Anniversary Remaster - final composite with the in game gamma ("PostProcess_DarkBloomComposer" + "PostProcess_DarkColorCorrection"): pow(scene + bloom * uBloomScale, uGammaCorrection).
// Final scene composite variant, written to the swapchain in gamma space before the UI. The bloom and HDR conversion are shared by the variants in "Includes/HDR.hlsl" (ComposeFinalBloom(), FinalSceneToHDR()).
#include "Includes/Common.hlsl"
#include "Includes/HDR.hlsl"

cbuffer PostProcess_DarkBloomComposer : register(b0)
{
	float uBloomScale : packoffset(c0);
}
cbuffer PostProcess_DarkColorCorrection : register(b1)
{
	float uGammaCorrection : packoffset(c0);
}

SamplerState uSampletSceneTex : register(s0);
SamplerState uSampletBloomTex : register(s1);
Texture2D<float4> uTex_tSceneTex : register(t0);
Texture2D<float4> uTex_tBloomTex : register(t1);
Texture2D<float4> uLumaBloomTex : register(t2); // Luma Bloom (bound by the mod, null when off)
Texture2D<float> uLumaBoostMask : register(t3); // How much of each pixel the boosts above SDR white make up (bound by the mod, null when off)

void main(
	float4 v0 : SV_POSITION0,
	float2 v1 : TEXCOORD0,
	out float4 o0 : SV_TARGET0)
{
	const float3 scene = uTex_tSceneTex.Sample(uSampletSceneTex, v1.xy).rgb;
	float3 composed = ComposeFinalBloom(scene, uTex_tBloomTex, uSampletBloomTex, uLumaBloomTex, v1.xy, uBloomScale);
#if TONEMAP_TYPE >= 1
	composed = max(composed, 0.0); // The upgraded buffers can hold negative values, which log2 would turn into NaN
#endif
	o0.rgb = exp2(log2(composed) * uGammaCorrection);
	o0.w = 1.0;
#if TONEMAP_TYPE >= 1
	o0.rgb = FinalSceneToHDR(o0.rgb, LoadBoostMask(uLumaBoostMask, v1.xy));
#endif
}
