#include "Includes/Common.hlsl"
#if TONEMAP_TYPE >= 1
#include "Includes/HDR.hlsl"
#endif

cbuffer PostProcess_Bloom : register(b0)
{
	float uBloomThreshold : packoffset(c0);
}

SamplerState uSampletBloomTex : register(s0);
Texture2D<float4> uTex_tBloomTex : register(t0);

void main(
	float4 v0 : SV_POSITION0,
	float2 v1 : TEXCOORD0,
	out float4 o0 : SV_TARGET0)
{
	const float4 sa = uTex_tBloomTex.Sample(uSampletBloomTex, v1.xy);
#if TONEMAP_TYPE >= 1
	float3 rgb = all(isfinite(sa.rgb)) ? max(sa.rgb, 0.0) : 0.0;
	if (!SceneKeepsAboveSDRWhite())
	{
		rgb = min(rgb, 1.0);
	}
	else
	{
		const float ceiling = EncodeLikeDisplayComposition(max(LumaSettings.GameSettings.PrismWhiteClip, 1.0)).x;
		const float maxChannel = max(rgb.r, max(rgb.g, rgb.b));
		if (maxChannel > ceiling)
			rgb *= ceiling / maxChannel;
	}
	const float luma = dot(float3(0.2125, 0.7154, 0.0721), rgb);
	const float knee = max(uBloomThreshold * 0.25, 0.02);
	const float factor = smoothstep(max(uBloomThreshold - knee, 0.0), uBloomThreshold + knee, luma);
	o0.rgb = rgb * factor;
	o0.w = 1.0;
#else
	const float3 lumaWeights = float3(0.2125, 0.7154, 0.0721);
	const float luma = dot(lumaWeights, sa.rgb);
	const float3 mask = float3(max(0.0, luma - uBloomThreshold * lumaWeights) > 0.0);
	o0.rgb = sa.rgb * mask;
	o0.w = 1.0;
#endif
}
