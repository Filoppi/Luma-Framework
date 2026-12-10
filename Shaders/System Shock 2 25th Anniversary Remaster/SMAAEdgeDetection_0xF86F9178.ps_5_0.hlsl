// System Shock 2: 25th Anniversary Remaster - SMAA luma edge detection (threshold 0.05, local contrast adaptation 2), before the final composite.
// Luma: the luminance is compressed above 1 first (see "Includes/SMAAHDR.hlsl"), identical to vanilla within the SDR range.
#include "Includes/Common.hlsl"
#include "Includes/SMAAHDR.hlsl"

SamplerState uSampletEdgeRenderTarget : register(s0);
Texture2D<float4> uTex_tEdgeRenderTarget : register(t0);

float SMAALuma(float2 uv)
{
	const float luma = dot(uTex_tEdgeRenderTarget.Sample(uSampletEdgeRenderTarget, uv).rgb, float3(0.2126, 0.7152, 0.0722));
#if TONEMAP_TYPE >= 1
	if (SMAAHDREnabled())
		return SMAACompress(luma);
#endif
	return luma;
}

void main(
	float4 v0 : SV_POSITION0,
	float2 v1 : TEXCOORD0,
	float4 v2 : TEXCOORD1,
	float4 v3 : TEXCOORD2,
	float4 v4 : TEXCOORD3,
	out float4 o0 : SV_TARGET0)
{
	const float luma = SMAALuma(v1.xy);
	const float lumaLeft = SMAALuma(v2.xy);
	const float lumaTop = SMAALuma(v2.zw);
	float4 delta;
	delta.xy = abs(luma - float2(lumaLeft, lumaTop));
	float2 edges = step(0.05, delta.xy);
	if (dot(edges, 1.0) == 0.0)
		discard;

	delta.zw = abs(luma - float2(SMAALuma(v3.xy), SMAALuma(v3.zw))); // Right, bottom
	float2 maxDelta = max(delta.xy, delta.zw);
	delta.zw = abs(float2(lumaLeft, lumaTop) - float2(SMAALuma(v4.xy), SMAALuma(v4.zw))); // Left-left, top-top
	maxDelta = max(maxDelta.xy, delta.zw);
	const float finalDelta = max(maxDelta.x, maxDelta.y);
	edges.xy *= step(finalDelta, 2.0 * delta.xy);

	o0 = float4(edges, 0.0, 0.0);
}
