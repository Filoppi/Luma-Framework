#include "Includes/Common.hlsl"
#if TONEMAP_TYPE >= 1
#include "Includes/HDR.hlsl"
#endif

SamplerState uSampletDefaultTex : register(s0);
Texture2D<float4> uTex_tDefaultTex : register(t0);
#if TONEMAP_TYPE >= 1
Texture2D<float4> uLumaBloomTex : register(t2);
#endif

void main(
	float4 v0 : SV_POSITION0,
	float2 v1 : TEXCOORD0,
	float4 v2 : COLOR0,
	out float4 o0 : SV_TARGET0)
{
#if TONEMAP_TYPE >= 1
	float2 sampleUV = v1.xy;
	if (LumaData.GameData.PassType == 1u)
	{
		const float2 srScale = (LumaData.GameData.SRInputScale.x > 0.0 && LumaData.GameData.SRInputScale.y > 0.0) ? LumaData.GameData.SRInputScale : float2(1.0, 1.0);
		sampleUV = v1.xy / srScale;
	}
	float4 color = uTex_tDefaultTex.SampleLevel(uSampletDefaultTex, sampleUV, 0) * v2;
	if (LumaData.GameData.PassType == 1u)
	{
		float3 linearScene = 0.0;
		bool hasLinear = false;
		if (LumaData.GameData.ApplyLumaBloom > 0.0)
		{
			const float3 bloom = SampleBSplineBicubic(uLumaBloomTex, sampleUV);
			linearScene = AddLumaBloomLinear(color.rgb, bloom);
			if (LumaSettings.DisplayMode == 1)
				hasLinear = true;
			else
				color.rgb = EncodeLikeDisplayComposition(linearScene);
		}
		color.rgb = FinalSceneToHDR(color.rgb, linearScene, hasLinear);
	}
#else
	float4 color = uTex_tDefaultTex.SampleLevel(uSampletDefaultTex, v1.xy, 0) * v2;
#endif
	o0 = color;
}
