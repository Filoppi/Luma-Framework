// System Shock 2: 25th Anniversary Remaster - SMAA neighborhood blending (writes the anti aliased scene).
// Luma: on edge pixels, the two blended samples are taken from the compressed scene and the result is decompressed (see "Includes/SMAAHDR.hlsl"),
// so very bright pixels don't dominate the blend. Identical to vanilla within the SDR range.
#include "Includes/Common.hlsl"
#include "Includes/SMAAHDR.hlsl"

cbuffer PostProcess_MSAA : register(b0)
{
	float4 uRTSize : packoffset(c0);
}

SamplerState uSampletSMAADest : register(s0);
SamplerState uSampletBlendWeights : register(s1);
Texture2D<float4> uTex_tSMAADest : register(t0);
Texture2D<float4> uTex_tBlendWeights : register(t1);

void main(
	float4 v0 : SV_POSITION0,
	float2 v1 : TEXCOORD0,
	float4 v2 : TEXCOORD1,
	out float4 o0 : SV_TARGET0)
{
	// Super resolution anti aliased the scene already (the edge and weights passes were skipped): pass it through
	if (LumaSettings.GameSettings.SuperResolutionActive > 0.f)
	{
		o0 = uTex_tSMAADest.SampleLevel(uSampletSMAADest, v1.xy, 0);
		return;
	}

	float4 a;
	a.x = uTex_tBlendWeights.SampleLevel(uSampletBlendWeights, v2.xy, 0).w; // Right
	a.y = uTex_tBlendWeights.SampleLevel(uSampletBlendWeights, v2.zw, 0).y; // Bottom
	a.wz = uTex_tBlendWeights.SampleLevel(uSampletBlendWeights, v1.xy, 0).xz; // Left, top
	if (dot(a, 1.0) < 1e-5)
	{
		o0 = uTex_tSMAADest.SampleLevel(uSampletSMAADest, v1.xy, 0);
		return;
	}

	const bool horizontal = max(a.x, a.z) > max(a.y, a.w);
	const float4 blendingOffset = horizontal ? float4(a.x, 0.0, a.z, 0.0) : float4(0.0, a.y, 0.0, a.w);
	float2 blendingWeight = horizontal ? a.xz : a.yw;
	blendingWeight /= dot(blendingWeight, 1.0);
	const float4 blendingCoord = blendingOffset * float4(uRTSize.xy, -uRTSize.xy) + v1.xyxy;

#if TONEMAP_TYPE >= 1
	if (SMAAHDREnabled())
	{
		o0 = blendingWeight.x * SMAASampleCompressed(uTex_tSMAADest, blendingCoord.xy) + blendingWeight.y * SMAASampleCompressed(uTex_tSMAADest, blendingCoord.zw);
		o0.rgb = SMAADecompressColor(o0.rgb);
		return;
	}
#endif
	o0 = blendingWeight.x * uTex_tSMAADest.SampleLevel(uSampletSMAADest, blendingCoord.xy, 0) + blendingWeight.y * uTex_tSMAADest.SampleLevel(uSampletSMAADest, blendingCoord.zw, 0);
}
