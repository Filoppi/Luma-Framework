// Use a hash-named ps_5_0 wrapper and set the number of authored LUTs.
#ifndef LUMA_UE_VERSION
#define LUMA_UE_VERSION 300
#endif
#ifndef LUMA_UE_LUT_COUNT
#define LUMA_UE_LUT_COUNT 0
#endif
#if LUMA_UE_VERSION != 300 || LUMA_UE_LUT_COUNT < 0 || LUMA_UE_LUT_COUNT > 4
#error Invalid UE3 LUT permutation
#endif

// Luma defines:
#ifndef ENABLE_LUMA
#define ENABLE_LUMA 1
#endif

#include "Includes/Common.hlsl"

cbuffer GradeParameters : register(b0)
{
#if GAME_SHADOWS_OF_THE_DAMNED
   // Seems like it skipped unused params?
   float4 ShadowsAndSaturation : packoffset(c0);
   float3 InverseHighlights : packoffset(c1);
   float3 MidtonePower : packoffset(c2);
   float3 DesaturationWeights : packoffset(c3);
   float4 ScaleAndInverseGamma : packoffset(c4);
   float3 Overlay : packoffset(c5);
   float BlendWeights[5] : packoffset(c7);
#else
   float4x4 ScreenToWorldMatrix : packoffset(c0); // Unused
   bool bDecompressSceneColor : packoffset(c4); // Unused
   float4 ShadowsAndSaturation : packoffset(c5); // SceneShadowsAndDesaturation
   float3 InverseHighlights : packoffset(c6); // SceneInverseHighLights
   float3 MidtonePower : packoffset(c7); // SceneMidTones
   float3 DesaturationWeights : packoffset(c8); // SceneScaledLuminanceWeights
   float3 Colorize : packoffset(c9); // SceneColorize
   float4 ScaleAndInverseGamma : packoffset(c10); // GammaColorScaleAndInverse
   float3 Overlay : packoffset(c11); // GammaOverlayColor
   float4 RenderTargetExtent : packoffset(c12); // Unused
   float BlendWeights[5] : packoffset(c13); // LUTWeights
#endif
};

Texture2D<float4> Grade1 : register(t0);
Texture2D<float4> Grade2 : register(t1);
Texture2D<float4> Grade3 : register(t2);
Texture2D<float4> Grade4 : register(t3);
SamplerState GradeSampler1 : register(s0);
SamplerState GradeSampler2 : register(s1);
SamplerState GradeSampler3 : register(s2);
SamplerState GradeSampler4 : register(s3);

static float LUTSize = 16.0;

static float PowMin = 1e-8;

float4 main(float2 uv : TEXCOORD0) : SV_Target0
{
   const float2 grid = floor(uv * float2(LUTSize * LUTSize, LUTSize));
   const float slice = floor(grid.x / LUTSize);
   const float3 neutral = float3(grid.x - slice * LUTSize, grid.y, slice) / (LUTSize - 1.0);

   // The sum of the weights is 1
#if GAME_SHADOWS_OF_THE_DAMNED
   float4 color = float4(neutral.bgr, 0.0) * BlendWeights[0];
#else
   float4 color = float4(neutral, 0.0) * BlendWeights[0];
#endif
#if LUMA_UE_LUT_COUNT >= 1
   color += Grade1.Sample(GradeSampler1, uv) * BlendWeights[1];
#endif
#if LUMA_UE_LUT_COUNT >= 2
   color += Grade2.Sample(GradeSampler2, uv) * BlendWeights[2];
#endif
#if LUMA_UE_LUT_COUNT >= 3
   color += Grade3.Sample(GradeSampler3, uv) * BlendWeights[3];
#endif
#if LUMA_UE_LUT_COUNT >= 4
   color += Grade4.Sample(GradeSampler4, uv) * BlendWeights[4];
#endif

#if GAME_SHADOWS_OF_THE_DAMNED
   // This interface stores the neutral atlas in BGR before grading.
   // Blend all detected authored LUTs before applying the game's grading controls.
   float3 remapped = saturate(color.rgb - ShadowsAndSaturation.rgb) * InverseHighlights;
   remapped = pow(max(remapped, 0.0), MidtonePower);
   remapped = remapped * ShadowsAndSaturation.a + dot(remapped, DesaturationWeights) + Overlay;
   return PrepareOutputForStorage(float4(remapped * ScaleAndInverseGamma.rgb, 0.0));
#else
#if ENABLE_LUMA
   float3 remapped = saturate(color.rgb - ShadowsAndSaturation.rgb) * InverseHighlights; // TODO: fix raised blacks?
   remapped = pow(abs(remapped), MidtonePower) * Sign_Fast(color.rgb);
#else
   float3 remapped = saturate(color.rgb - ShadowsAndSaturation.rgb) * InverseHighlights;
   remapped = pow(max(remapped, PowMin), MidtonePower);
#endif
   remapped = remapped * ShadowsAndSaturation.a + dot(remapped, DesaturationWeights);
   color.rgb = remapped * ScaleAndInverseGamma.rgb;

   // Fade/fog?
#if ENABLE_LUMA
   color.rgb = max(color.rgb + Overlay, min(color.rgb, 0.0)); // Prevent it from expanding gamut
#else
   color.rgb += Overlay;
#endif

   // Fade to black or just channel multiplier
   color.rgb *= max(Colorize, 0.0); // Luma: add max 0 to prevent inverted colors on float outputs

   float gammaAdjustment = 2.2 * ScaleAndInverseGamma.w; // Brightness/gamma modulation of the game, usually 1. Supposedly it's neutral at the default user settings, otherwise we should find a better way of applying it as it skews saturation/hues
#if ENABLE_LUMA
   color.rgb = pow(abs(color.rgb), gammaAdjustment) * Sign_Fast(color.rgb);
#else
   color.rgba = pow(max(color.rgba, PowMin), gammaAdjustment); // The original applied pow on alpha too, even if it's never read back. Waste of performance.
#endif

   return PrepareOutputForStorage(color);
#endif
}