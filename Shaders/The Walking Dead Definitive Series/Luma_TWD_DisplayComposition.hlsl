// The Walking Dead Definitive Series - display composition (replaces Luma's "Display Composition" native shader).
// Luma's own composition (mod-local "Includes/DisplayComposition.hlsl", a copy of "Global/Luma_DisplayComposition.hlsl" with linear UI blending: gamma decode, paper white, UI paper white, gamut mapping) runs unchanged
// and outputs linear scRGB (BT.709, 1 = 80 nits); this adds the highlights rolloff and encodes for the swapchain:
// - HDR10 ("TWD_HDR10_OUTPUT" 1, swapped in by main.cpp when the swapchain is HDR10): the rolloff (moved here from the final pass) compresses
//   highlights to the display peak in BT.2020, then PQ (ST.2084), dithered at the 10 bit code it's stored with.
//   With the separated UI ("TWD_SCENE_ROLLOFF", UI_DRAW_TYPE 3) the rolloff runs on the SCENE only, inside the composition right before the UI is composed,
//   in units of the scene paper white, so the UI (and its brightness) never moves it. Otherwise it runs on the final image (UI_DRAW_TYPE 2: in units of the brighter white).
//   The HDR10 variant reads the redirected float scene at t64 (the global composition's "sourceTexture" slot) instead of the swapchain copy.
// - SDR (TWD_HDR10_OUTPUT 0): returns the composition color, with 8 bit output dithering when "Dithering" is on (SDR only, TONEMAP_TYPE >= 1).
#ifndef TWD_HDR10_OUTPUT
#define TWD_HDR10_OUTPUT 0
#endif
#include "Includes/Common.hlsl" // First: the game's cbuffers ("LumaSettings.GameSettings"), which the global composition doesn't declare
#include "../Includes/CInfinityRolloff.hlsl"

// The highlights rolloff of the scene alone (before the UI is composed), when the UI is a separate layer. The mod-local "Includes/DisplayComposition.hlsl" calls it.
#define TWD_SCENE_ROLLOFF (TWD_HDR10_OUTPUT && UI_DRAW_TYPE == 3 && POST_PROCESS_SPACE_TYPE == 1 && !EARLY_DISPLAY_ENCODING)

// Per-channel highlights rolloff in BT.2020 (very bright colors desaturate toward white near the display peak, like the vanilla per-channel curve).
float3 TwdHighlightsRolloff(float3 colorBT2020, float whiteNits)
{
	float3 result = colorBT2020;
#if TONEMAP_TYPE >= 1
	if (LumaSettings.DisplayMode == 1 && LumaSettings.PeakWhiteNits > 0.0 && whiteNits > 0.0)
	{
		float peak = LumaSettings.PeakWhiteNits / whiteNits;
		float anchor = min(1.0, 0.8 * peak);
		float strength = max(LumaSettings.GameSettings.HighlightsRolloffStrength, 0.7); // >= 0.7 (> ln(2)) keeps CInfinityRollOff strictly monotonic without overshooting peak
		result = Tonemap::CInfinityRollOff::Apply(colorBT2020, (float3)peak, (float3)anchor, strength);
	}
#endif
	return result;
}
// Scene color (linear BT.709, 1 = scene paper white) in, rolled off scene color out
float3 TwdSceneRolloff(float3 sceneColor)
{
	float3 result = sceneColor;
#if TONEMAP_TYPE >= 1
	if (LumaSettings.DisplayMode == 1)
		result = BT2020_To_BT709(TwdHighlightsRolloff(BT709_To_BT2020(sceneColor), GamePaperWhiteNits));
#endif
	return result;
}
#if TWD_HDR10_OUTPUT // The global composition's "sourceTexture" (t0, the swapchain copy) reads the float scene instead
#define t0 t64
#endif
#define main LumaDisplayCompositionScRGB
#include "Includes/DisplayComposition.hlsl"
#undef main
#if TWD_HDR10_OUTPUT
#undef t0
#endif

float4 main(float4 pos : SV_Position) : SV_Target0
{
	float4 color = LumaDisplayCompositionScRGB(pos);

	uint width, height;
	sourceTexture.GetDimensions(width, height);
	const float2 uv = pos.xy / float2(max(width, 1u), max(height, 1u));

#if TWD_HDR10_OUTPUT
	float3 c = BT709_To_BT2020(color.rgb * sRGB_WhiteLevelNits); // Linear scRGB (1 = sRGB_WhiteLevelNits) to nits, in BT.2020

#if !TWD_SCENE_ROLLOFF
	// Highlights rolloff in units of the brighter of the two whites, so neither scene white nor UI white is compressed.
#if UI_DRAW_TYPE >= 2
	const float whiteNits = max(GamePaperWhiteNits, UIPaperWhiteNits);
#else
	const float whiteNits = GamePaperWhiteNits;
#endif
	c = TwdHighlightsRolloff(c / whiteNits, whiteNits) * whiteNits;
#endif

	c = max(c, 0.0);
	// Linear_to_PQ expects nits / HDR10_MaxWhiteNits (0-1 maps to 0-10000 nits).
	float3 pq = Linear_to_PQ(c / HDR10_MaxWhiteNits, GCT_SATURATE);
	ApplyDithering(pq, uv, true, 1.0, 10u, LumaSettings.FrameIndex, true);
	color.rgb = saturate(pq);
#else // !TWD_HDR10_OUTPUT
#if TONEMAP_TYPE >= 1
	if (LumaSettings.DisplayMode == 0 && LumaSettings.GameSettings.Dithering > 0.0)
	{
		float3 encoded = linear_to_sRGB_gamma(saturate(color.rgb), GCT_NONE);
		ApplyDithering(encoded, uv, true, 1.0, 8u, LumaSettings.FrameIndex, true);
		color.rgb = gamma_sRGB_to_linear(saturate(encoded), GCT_NONE);
	}
#endif // TONEMAP_TYPE >= 1
#endif // TWD_HDR10_OUTPUT
	return color;
}
