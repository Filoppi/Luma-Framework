#include "Includes/Common.hlsl"

cbuffer DrunkEffectParameters : register(b0)
{
   float3 ColorOffset : packoffset(c37);
   float2 SampleOffset1 : packoffset(c38);
   float2 SampleOffset2 : packoffset(c39);
   float3 Tint1 : packoffset(c40);
   float3 Tint2 : packoffset(c41);
   float DoubleVisionStrength : packoffset(c46.y);
   float ContrastPower : packoffset(c46.z);
   float Desaturation : packoffset(c46.w);
   float VignetteStrength : packoffset(c47.x);
};

cbuffer PSOffsetConstants : register(b2)
{
   float4 ScreenPositionScaleBias : packoffset(c0);
};

Texture2D<float4> SceneColor : register(t0);
Texture2D<float4> TintMask : register(t1);
SamplerState SceneSampler : register(s0);
SamplerState MaskSampler : register(s1);

float3 SampleOffsetScene(float2 uv)
{
   float2 position = clamp(uv, 0.005, 0.995) * float2(2.0, -2.0) + float2(-1.0, 1.0);
   return SceneColor.Sample(SceneSampler, position * ScreenPositionScaleBias.xy + ScreenPositionScaleBias.wz).rgb;
}

// M_BS_DrunkEffect_filter_01
float4 main(float4 v0 : TEXCOORD10, float4 v1 : TEXCOORD11, float4 v2 : COLOR0, float4 uv : TEXCOORD0,
            float4 v4 : TEXCOORD6, float4 screen : TEXCOORD5, uint frontFace : SV_IsFrontFace) : SV_Target0
{
   const float2 sceneUV = (screen.xy / screen.w) * ScreenPositionScaleBias.xy + ScreenPositionScaleBias.wz;
   const float3 scene = SceneColor.Sample(SceneSampler, sceneUV).rgb;
   const float3 doubleVision = (SampleOffsetScene(uv.xy + SampleOffset1) + SampleOffsetScene(uv.xy + SampleOffset2)) * 0.5; // TODO: make sure this isn't horizontally stretched in UW
   const float3 color = lerp(scene, doubleVision, DoubleVisionStrength);

#if ENABLE_LUMA
   // Keep the sign of wide gamut colors through the contrast curve and the final tint.
   float3 vignette = safePow(color, ContrastPower);
#else
   float3 vignette = pow(max(color, 1e-6), ContrastPower);
#endif
   vignette = lerp(vignette, GetLuminance(vignette), Desaturation); // Luma: fixed BT.601 luminance (though it's still calculated in gamma space)
   vignette += 0.1 - 0.05 * DoubleVisionStrength;
   vignette *= lerp(Tint1, Tint2, TintMask.SampleBias(MaskSampler, uv.xy, 0.0).r);

   const float2 offset = uv.xy * float2(1.0, 1.4) - float2(0.5, 0.7); // UW friendly (vignette stretches)
   const float weight = sqr(saturate(VignetteStrength * dot(offset, offset)));
   float3 result = lerp(vignette, color, 1.0 - weight) + ColorOffset;
#if ENABLE_LUMA
   result = max(result, min(color, 0.0)); // Luma: prevent math from expanding gamut
#else // Luma: fix gamut clamping
   result = max(result, 0.0);
#endif
   result = IsNaN_Strict(result) ? 0.0 : result; // Luma: improve nan check (likely unnecessary at this point)
   return float4(result, GetLuminance(result)); // Luma: fixed BT.601 luminance
}
