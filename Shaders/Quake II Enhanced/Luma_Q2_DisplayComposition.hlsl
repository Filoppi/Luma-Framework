#ifndef Q2_HDR10_OUTPUT
#define Q2_HDR10_OUTPUT 0
#endif
#include "Includes/Common.hlsl"
#include "Includes/DevFlags.hlsl"
#if Q2_HDR10_OUTPUT
#define t0 t64
#endif
#define main LumaDisplayCompositionScRGB
#include "../Global/Luma_DisplayComposition.hlsl"
#undef main
#if Q2_HDR10_OUTPUT
#undef t0
#endif

float4 main(float4 pos : SV_Position) : SV_Target0
{
	float4 color = LumaDisplayCompositionScRGB(pos);

	uint width, height;
	sourceTexture.GetDimensions(width, height);
	const float2 uv = pos.xy / float2(max(width, 1u), max(height, 1u));

#if Q2_HDR10_OUTPUT
	const float3 normalized = max(BT709_To_BT2020(color.rgb * (sRGB_WhiteLevelNits / HDR10_MaxWhiteNits)), 0.0);
	float3 pq = Linear_to_PQ(normalized, GCT_SATURATE);
	if (!IsBypassed(Q2_BYPASS_HDR10_DITHERING))
		ApplyDithering(pq, uv, true, 1.0, 10u, LumaSettings.FrameIndex, true);
	const float maxPQ = Linear_to_PQ(saturate(max(LumaSettings.PeakWhiteNits, LumaSettings.UIPaperWhiteNits) / HDR10_MaxWhiteNits), GCT_SATURATE);
	color.rgb = clamp(pq, 0.0, maxPQ);
#else
	if (LumaSettings.DisplayMode != 1 && LumaSettings.GameSettings.Dithering > 0.0)
	{
		float3 encoded = linear_to_sRGB_gamma(saturate(color.rgb), GCT_NONE);
		ApplyDithering(encoded, uv, true, 1.0, 8u, LumaSettings.FrameIndex, true);
		color.rgb = gamma_sRGB_to_linear(saturate(encoded), GCT_NONE);
	}
#endif
	return color;
}
