// System Shock 2: 25th Anniversary Remaster - final composite with no bloom and the default gamma: a plain copy of "tSceneTex" (the binding name says it's the scene). main.cpp only flags it as the final composite when it targets the swapchain.
// Final scene composite variant, written to the swapchain in gamma space before the UI. The HDR conversion shared by the variants is in "Includes/HDR.hlsl" (FinalSceneToHDR()).
#include "Includes/Common.hlsl"
#include "Includes/HDR.hlsl"


SamplerState uSampletSceneTex : register(s0);
Texture2D<float4> uTex_tSceneTex : register(t0);
Texture2D<float> uLumaBoostMask : register(t3); // How much of each pixel the boosts above SDR white make up (bound by the mod, null when off)

void main(
	float4 v0 : SV_POSITION0,
	float2 v1 : TEXCOORD0,
	out float4 o0 : SV_TARGET0)
{
	o0 = uTex_tSceneTex.Sample(uSampletSceneTex, v1.xy);
#if TONEMAP_TYPE >= 1
	o0.rgb = FinalSceneToHDR(o0.rgb, LoadBoostMask(uLumaBoostMask, v1.xy));
#endif
}
