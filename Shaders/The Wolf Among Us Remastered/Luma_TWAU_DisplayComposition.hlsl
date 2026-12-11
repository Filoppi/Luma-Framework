// The Wolf Among Us Remastered - display composition (replaces Luma's "Display Composition" native shader).
// Luma's own composition ("Global/Luma_DisplayComposition.hlsl": gamma decode, paper white, UI paper white, gamut mapping) runs unchanged
// and outputs linear scRGB (BT.709, 1 = 80 nits); this then adds the highlights rolloff and encodes for the swapchain:
// - HDR10 ("TWAU_HDR10_OUTPUT" 1, swapped in by main.cpp when the swapchain is HDR10): the rolloff (moved here from the final pass) compresses
//   highlights to the display peak in BT.2020, then PQ (ST.2084), dithered at the 10 bit code it's stored with.
//   The HDR10 variant reads the redirected float scene at t64 (the global composition's "sourceTexture" slot) instead of the swapchain copy.
// - SDR (TWAU_HDR10_OUTPUT 0): returns the composition color, with 8 bit output dithering when "Dithering" is on (SDR only, as in Luma's SS2 mod).
#ifndef TWAU_HDR10_OUTPUT
#define TWAU_HDR10_OUTPUT 0
#endif
#include "Includes/Common.hlsl" // First: the game's cbuffers ("LumaSettings.GameSettings"), which the global composition doesn't declare
#include "../Includes/CInfinityRolloff.hlsl"
#if TWAU_HDR10_OUTPUT // The global composition's "sourceTexture" (t0, the swapchain copy) reads the float scene instead
#define t0 t64
#endif
#define main LumaDisplayCompositionScRGB
#include "../Global/Luma_DisplayComposition.hlsl"
#undef main
#if TWAU_HDR10_OUTPUT
#undef t0
#endif

float4 main(float4 pos : SV_Position) : SV_Target0
{
	float4 color = LumaDisplayCompositionScRGB(pos);

	uint width, height;
	sourceTexture.GetDimensions(width, height);
	const float2 uv = pos.xy / float2(max(width, 1u), max(height, 1u));

#if TWAU_HDR10_OUTPUT
	float3 c = BT709_To_BT2020(color.rgb * sRGB_WhiteLevelNits); // Linear scRGB (1 = sRGB_WhiteLevelNits) to nits, in BT.2020

	// Highlights rolloff in units of the brighter of the two whites, so neither scene white nor UI white is compressed.
#if UI_DRAW_TYPE == 2
	const float whiteNits = max(GamePaperWhiteNits, UIPaperWhiteNits);
#else
	const float whiteNits = GamePaperWhiteNits;
#endif
	c /= whiteNits;
	float peak = LumaSettings.PeakWhiteNits / whiteNits;
	float anchor = min(1.0, 0.8 * peak);
	float strength = max(LumaSettings.GameSettings.HighlightsRolloffStrength, 0.6); // Below ~0.65 the curve slightly overshoots the peak (0.6: +1%) and stops being monotonic; 0.5 overshoots by 5%
	// 0 = max channel (keeps hue), 1 = per channel (vanilla-like hue shift/whitening).
	if (LumaSettings.GameSettings.HighlightsRolloffMode == 1)
		c = Tonemap::CInfinityRollOff::Apply(c, (float3)peak, (float3)anchor, strength);
	else
		c = Tonemap::CInfinityRollOff::MaxChannel(c, peak, anchor, strength);

	c = max(c, 0.0) * whiteNits;
	// Linear_to_PQ expects nits / HDR10_MaxWhiteNits (0-1 maps to 0-10000 nits).
	float3 pq = Linear_to_PQ(c / HDR10_MaxWhiteNits, GCT_SATURATE);
	ApplyDithering(pq, uv, true, 1.0, 10u, LumaSettings.FrameIndex, true);
	color.rgb = saturate(pq);
#else // !TWAU_HDR10_OUTPUT
	if (LumaSettings.DisplayMode != 1 && LumaSettings.GameSettings.Dithering > 0.0)
	{
		float3 encoded = linear_to_sRGB_gamma(saturate(color.rgb), GCT_NONE);
		ApplyDithering(encoded, uv, true, 1.0, 8u, LumaSettings.FrameIndex, true);
		color.rgb = gamma_sRGB_to_linear(saturate(encoded), GCT_NONE);
	}
#endif // TWAU_HDR10_OUTPUT
	return color;
}
