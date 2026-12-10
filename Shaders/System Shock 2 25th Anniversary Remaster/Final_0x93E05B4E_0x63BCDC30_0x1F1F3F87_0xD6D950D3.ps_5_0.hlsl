// System Shock 2: 25th Anniversary Remaster - final composite, written to the swapchain in gamma space before the UI. One file for four hashes (Luma compiles it once per hash with _HASH defined):
// _93E05B4E: scene + bloom * uBloomScale ("PostProcess_DarkBloomComposer").
// _63BCDC30: scene copy, no bloom, default gamma (the binding name says it's the scene; main.cpp only flags it as the final composite when it targets the swapchain).
// _1F1F3F87: scene + bloom * uBloomScale, then pow(.., uGammaCorrection) ("PostProcess_DarkColorCorrection").
// _D6D950D3: scene, then pow(.., uGammaCorrection), no bloom.
// The bloom and HDR conversion are shared by the variants in "Includes/HDR.hlsl" (ComposeFinalBloom(), FinalSceneToHDR()).
#include "Includes/Common.hlsl"
#include "Includes/HDR.hlsl"

#define HAS_BLOOM (_93E05B4E || _1F1F3F87)
#define HAS_GAMMA (_1F1F3F87 || _D6D950D3)

#if HAS_BLOOM
cbuffer PostProcess_DarkBloomComposer : register(b0)
{
	float uBloomScale : packoffset(c0);
}
#endif
#if HAS_GAMMA
#if HAS_BLOOM
cbuffer PostProcess_DarkColorCorrection : register(b1)
#else
cbuffer PostProcess_DarkColorCorrection : register(b0)
#endif
{
	float uGammaCorrection : packoffset(c0);
}
#endif

SamplerState uSampletSceneTex : register(s0);
#if HAS_BLOOM
SamplerState uSampletBloomTex : register(s1);
#endif
Texture2D<float4> uTex_tSceneTex : register(t0);
#if HAS_BLOOM
Texture2D<float4> uTex_tBloomTex : register(t1);
Texture2D<float4> uLumaBloomTex : register(t2); // Luma Bloom (bound by the mod, null when off)
#endif
Texture2D<float> uLumaBoostMask : register(t3); // How much of each pixel the boosts above SDR white make up (bound by the mod, null when off)

void main(
	float4 v0 : SV_POSITION0,
	float2 v1 : TEXCOORD0,
	out float4 o0 : SV_TARGET0)
{
	const float4 sceneSample = uTex_tSceneTex.Sample(uSampletSceneTex, v1.xy);
	float3 color = sceneSample.rgb;
#if HAS_BLOOM
	color = ComposeFinalBloom(sceneSample.rgb, uTex_tBloomTex, uSampletBloomTex, uLumaBloomTex, v1.xy, uBloomScale);
#endif
#if HAS_GAMMA
#if TONEMAP_TYPE >= 1
	color = max(color, 0.0); // The upgraded buffers can hold negative values, which log2 would turn into NaN
#endif
	color = exp2(log2(color) * uGammaCorrection);
#endif
	o0.rgb = color;
#if HAS_BLOOM
	o0.w = 1.0;
#else
	o0.w = sceneSample.w;
#endif
#if TONEMAP_TYPE >= 1
	o0.rgb = FinalSceneToHDR(o0.rgb, LoadBoostMask(uLumaBoostMask, v1.xy));
#endif
}
