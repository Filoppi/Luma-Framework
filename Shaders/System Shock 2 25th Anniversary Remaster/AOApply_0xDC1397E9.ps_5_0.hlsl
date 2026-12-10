// System Shock 2: 25th Anniversary Remaster - ASSAO apply (Intel ASSAO "PSApply"): the 4 interleaved, edge aware blurred AO layers (half
// resolution each, .x = AO, .y = packed edges) to the full resolution AO, multiplied into the scene by the blend state (only the factor is
// output). Hand ported from the original (Dump/0xDC1397E9.ps_5_0.asm); the vanilla build (TONEMAP_TYPE 0) is the same program.
// Luma (TONEMAP_TYPE >= 1):
// - XeGTAO ("XeGTAO" setting, active only when main.cpp took over the AO chain): the factor comes from the full resolution
//   XeGTAO texture (t1, R8) instead of the layers (not read then: main.cpp skipped their passes).
// - HDR: AO only darkens the part of the scene up to SDR white (t2, a copy of the scene taken before this draw, gamma space where 1 is
//   SDR white), so highlights brighter than that keep their light: factor = (ao + (s - 1)) / s with s the brightest channel, which is
//   the AO below s = 1 (continuous there), and hue preserving since it's one factor for all channels.
#include "Includes/Common.hlsl"

struct ASSAOConstants
{
   float2 ViewportPixelSize;
   float2 HalfViewportPixelSize;
   float2 DepthUnpackConsts;
   float2 CameraTanHalfFOV;
   float2 NDCToViewMul;
   float2 NDCToViewAdd;
   int2 PerPassFullResCoordOffset;
   float2 PerPassFullResUVOffset;
   float2 Viewport2xPixelSize;
   float2 Viewport2xPixelSize_x_025;
   float EffectRadius;
   float EffectShadowStrength;
   float EffectShadowPow;
   float EffectShadowClamp;
   float EffectFadeOutMul;
   float EffectFadeOutAdd;
   float EffectHorizonAngleThreshold;
   float EffectSamplingRadiusNearLimitRec;
   float DepthPrecisionOffsetMod;
   float NegRecEffectRadius;
   float LoadCounterAvgDiv;
   float AdaptiveSampleCountLimit;
   float InvSharpness;
   int PassIndex;
   float2 QuarterResPixelSize;
   float4 PatternRotScaleMatrices[5];
   float NormalsUnpackMul;
   float NormalsUnpackAdd;
   float DetailAOStrength;
   float Dummy0;
   float4x4 NormalsWorldToViewspaceMatrix;
};

cbuffer ASSAO_Params : register(b0)
{
   ASSAOConstants g_ASSAOConsts;
}

SamplerState uSampletFinalSSAO : register(s0);
Texture2DArray<float4> uTex_tFinalSSAO : register(t0);
#if TONEMAP_TYPE >= 1
Texture2D<float> tXeGTAO : register(t1);
Texture2D<float4> tScene : register(t2);
#endif

// Vanilla: the 4 ASSAO layers combined with their packed edges ("position" is SV_Position, "pixel" its integer pixel)
float ASSAOLayersAO(float2 position, uint2 pixel)
{
   const uint xBit = pixel.x & 1u;
   const uint yBit = pixel.y & 1u;

   // Own layer (interleave index x + 2 y) at half resolution: AO and packed edges
   const float2 center = uTex_tFinalSSAO.Load(int4(pixel >> 1u, xBit | (yBit << 1u), 0)).xy;

   const uint packedEdges = uint(center.y * 255.5);
   float4 edges = float4((packedEdges >> 6u) & 3u, (packedEdges >> 4u) & 3u, (packedEdges >> 2u) & 3u, packedEdges & 3u) * 0.333333;
   edges = saturate(edges + g_ASSAOConsts.InvSharpness);

   // In case of an edge, push the sampling offsets of the 3 other layers away from it
   const float2 edgeOffset = float2(edges.y - edges.x, edges.w - edges.z) + float2(xBit, yBit);
   const float2 edgeSums = float2(edges.y + edges.x, edges.w + edges.z) * 0.5;

   const float2 posA = float2(position.x - xBit + 0.5, position.y + edgeOffset.y - 0.5);
   const float2 posB = float2(position.x + edgeOffset.x - 0.5, position.y - yBit + 0.5);
   const float2 posC = float2(position.x + edgeOffset.x - 0.5, position.y + edgeOffset.y - 0.5);
   const uint sliceA = xBit | (2u - (yBit << 1u));
   const uint sliceB = (yBit << 1u) + 1u - xBit;
   const uint sliceC = (2u - (yBit << 1u)) + 1u - xBit;

   float4 layers;
   layers.x = center.x;
   layers.z = uTex_tFinalSSAO.SampleLevel(uSampletFinalSSAO, float3((posA * g_ASSAOConsts.HalfViewportPixelSize) * 0.5, sliceA), 0).x;
   layers.w = uTex_tFinalSSAO.SampleLevel(uSampletFinalSSAO, float3((posC * g_ASSAOConsts.HalfViewportPixelSize) * 0.5, sliceC), 0).x;
   layers.y = uTex_tFinalSSAO.SampleLevel(uSampletFinalSSAO, float3((posB * g_ASSAOConsts.HalfViewportPixelSize) * 0.5, sliceB), 0).x;

   const float4 weights = float4(1.0, edgeSums.x, edgeSums.y, (edgeSums.x + edgeSums.y) * 0.5);
   return dot(layers, weights) / dot(1.0, weights);
}

void main(
   float4 v0 : SV_Position0,
   float2 v1 : TEXCOORD0,
   out float4 o0 : SV_Target0)
{
   const uint2 pixel = uint2(v0.xy);

   float ao;
#if TONEMAP_TYPE >= 1
   if (LumaSettings.GameSettings.AmbientOcclusionActive > 0.0)
   {
      ao = tXeGTAO.Load(int3(pixel, 0));
   }
   else
#endif
   {
      ao = ASSAOLayersAO(v0.xy, pixel);
   }

#if TONEMAP_TYPE >= 1
   if (LumaSettings.DisplayMode == 1 || LumaSettings.GameSettings.SDRTonemap > 0.0) // HDR (or the SDR Tonemap option, which keeps it too): keep the AO off what's brighter than SDR white
   {
      const float3 scene = tScene.Load(int3(pixel, 0)).rgb;
      const float peak = max(scene.r, max(scene.g, scene.b));
      if (peak > 1.0)
         ao = (ao + (peak - 1.0)) / peak;
   }
#endif

   o0.xyz = ao;
   o0.w = 1.0;
}
