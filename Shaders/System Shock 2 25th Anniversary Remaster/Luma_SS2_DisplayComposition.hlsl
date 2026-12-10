// System Shock 2: 25th Anniversary Remaster - display composition (replaces Luma's "Display Composition" native shader, see main.cpp).
// Luma's own composition ("Global/Luma_DisplayComposition.hlsl": UI composition, paper white, gamut mapping) runs unchanged and outputs linear
// scRGB (BT.709, 1 = 80 nits); this then encodes it for the swapchain the mod created:
// - HDR (always HDR10: "SS2_HDR10_OUTPUT" 1, swapped in by main.cpp when the swapchain is HDR10): the 10 bit UNORM swapchain would clip the scene at SDR white,
//   so the game's draws on it went to a float texture instead (see "OnDrawOrDispatch()" in main.cpp), which this reads in place of the swapchain
//   copy. Output in BT.2020 PQ (ST.2084), dithered at the 10 bit code it's stored with (dev bypass "SS2_BYPASS_HDR10_DITHERING").
// - SDR (Windows HDR off, the swapchain stays 16 bit float): with the Dithering option, dithered at the 8 bit sRGB code the OS will store it with.
#ifndef SS2_HDR10_OUTPUT
#define SS2_HDR10_OUTPUT 0
#endif
#include "Includes/Common.hlsl" // First: the game's cbuffers ("LumaSettings.GameSettings"), which the global composition doesn't declare
#include "Includes/DevFlags.hlsl" // "IsBypassed()"
#if SS2_HDR10_OUTPUT // The global composition's "sourceTexture" (t0, the swapchain copy) reads the float scene instead ("hdr10_scene_slot" in main.cpp)
#define t0 t64
#endif
#define main LumaDisplayCompositionScRGB
#include "../Global/Luma_DisplayComposition.hlsl"
#undef main
#if SS2_HDR10_OUTPUT
#undef t0
#endif

float4 main(float4 pos : SV_Position) : SV_Target0
{
	float4 color = LumaDisplayCompositionScRGB(pos);

	uint width, height;
	sourceTexture.GetDimensions(width, height);
	const float2 uv = pos.xy / float2(max(width, 1u), max(height, 1u));

#if SS2_HDR10_OUTPUT
	// Nits / 10000 in BT.2020 (the composition already mapped the gamut to BT.2020 in HDR, the clamp only guards against float error)
	const float3 normalized = max(BT709_To_BT2020(color.rgb * (sRGB_WhiteLevelNits / HDR10_MaxWhiteNits)), 0.0);
	float3 pq = Linear_to_PQ(normalized, GCT_SATURATE);
	if (!IsBypassed(SS2_BYPASS_HDR10_DITHERING))
		ApplyDithering(pq, uv, true, 1.0, 10u, LumaSettings.FrameIndex, true);
	color.rgb = saturate(pq);
#else // !SS2_HDR10_OUTPUT
	if (LumaSettings.DisplayMode != 1 && LumaSettings.GameSettings.Dithering > 0.0)
	{
		float3 encoded = linear_to_sRGB_gamma(saturate(color.rgb), GCT_NONE);
		ApplyDithering(encoded, uv, true, 1.0, 8u, LumaSettings.FrameIndex, true);
		color.rgb = gamma_sRGB_to_linear(saturate(encoded), GCT_NONE);
	}
#endif // SS2_HDR10_OUTPUT
	return color;
}
