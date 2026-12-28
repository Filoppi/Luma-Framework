#include "Includes/Common.hlsl"

cbuffer HDREffects : register(b0)
{
  float4 AdditionalBlurParams : packoffset(c0);
  float4 BokehParams : packoffset(c1);
  float4 CoCComputation : packoffset(c2);
  float4 DirectionalBlurUVScaleBias : packoffset(c3);
  float4 SourceSize : packoffset(c4);
  float2 BokehContrast : packoffset(c5);
  float CoCTexelBlurRange : packoffset(c5.z);
  float2 CoCRange : packoffset(c6);
}

SamplerState ColorClamp : register(s0);
SamplerState ColorPointClamp2D : register(s1);
Texture2D<float4> HDREffects__CoCBuffer__TexObj__ : register(t0);
Texture2D<float4> HDREffects__OriginalSceneTexture__TexObj__ : register(t1);

// Downscale and blur
void main(
  linear centroid float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0,
  out float4 o1 : SV_Target1)
{
  float4 r0,r1;
  float2 uv = v0.xy * float2(0.5,-0.5) + float2(0.5,0.5);
  float2 sceneUV = uv;
  r0.xy = uv;
#if ENABLE_LUMA
  float2 sceneSize;
  HDREffects__OriginalSceneTexture__TexObj__.GetDimensions(sceneSize.x, sceneSize.y);
  sceneUV += GetDownscaleJitterPixels() / sceneSize;
#endif

#if ENABLE_LUMA && LUMA_SUPER_RESOLUTION_PLACEMENT == 1
  // The half-res CoC comes from jittered depth before the temporal resolve. Point sampling would lose the subpixel offset.
  float2 renderSize = LumaData.GameData.RenderResolution;
  if (LumaSettings.SRType != 0 && all(renderSize > 0.0))
    r0.xy += GetSceneJitterPixels() / renderSize;
#define CoCSampler ColorClamp
#else
#define CoCSampler ColorPointClamp2D
#endif
  r0.z = HDREffects__CoCBuffer__TexObj__.SampleLevel(CoCSampler, r0.xy, 0.0, int2(0, -5)).x;
  r0.z = saturate(r0.z);
  r0.z = 0.300000012 * r0.z;
  r0.w = HDREffects__CoCBuffer__TexObj__.SampleLevel(CoCSampler, r0.xy, 0.0, int2(0, -4)).x;
  r0.w = saturate(r0.w);
  r0.w = 0.5 * r0.w;
  r0.z = max(r0.z, r0.w);
  r0.w = HDREffects__CoCBuffer__TexObj__.SampleLevel(CoCSampler, r0.xy, 0.0, int2(0, -3)).x;
  r0.w = saturate(r0.w);
  r0.w = 0.600000024 * r0.w;
  r0.z = max(r0.z, r0.w);
  r0.w = HDREffects__CoCBuffer__TexObj__.SampleLevel(CoCSampler, r0.xy, 0.0, int2(0, -2)).x;
  r0.w = saturate(r0.w);
  r0.w = 0.699999988 * r0.w;
  r0.z = max(r0.z, r0.w);
  r0.w = HDREffects__CoCBuffer__TexObj__.SampleLevel(CoCSampler, r0.xy, 0.0, int2(0, -1)).x;
  r0.w = saturate(r0.w);
  r0.w = 0.899999976 * r0.w;
  r0.z = max(r0.z, r0.w);
  r0.w = HDREffects__CoCBuffer__TexObj__.SampleLevel(CoCSampler, r0.xy, 0.0, int2(0, 1)).x;
  r0.w = saturate(r0.w);
  r0.w = 0.899999976 * r0.w;
  r0.z = max(r0.z, r0.w);
  r0.w = HDREffects__CoCBuffer__TexObj__.SampleLevel(CoCSampler, r0.xy, 0.0, int2(0, 2)).x;
  r0.w = saturate(r0.w);
  r0.w = 0.699999988 * r0.w;
  r0.z = max(r0.z, r0.w);
  r0.w = HDREffects__CoCBuffer__TexObj__.SampleLevel(CoCSampler, r0.xy, 0.0, int2(0, 3)).x;
  r0.w = saturate(r0.w);
  r0.w = 0.600000024 * r0.w;
  r0.z = max(r0.z, r0.w);
  r0.w = HDREffects__CoCBuffer__TexObj__.SampleLevel(CoCSampler, r0.xy, 0.0, int2(0, 4)).x;
  r0.w = saturate(r0.w);
  r0.w = 0.5 * r0.w;
  r0.z = max(r0.z, r0.w);
  r0.w = HDREffects__CoCBuffer__TexObj__.SampleLevel(CoCSampler, r0.xy, 0.0, int2(0, 5)).x;
  r0.w = saturate(r0.w);
  r0.w = 0.300000012 * r0.w;
  r0.z = max(r0.z, r0.w);
  r0.w = HDREffects__CoCBuffer__TexObj__.SampleLevel(CoCSampler, r0.xy, 0.0).x;
  r0.z = max(abs(r0.w), r0.z);
  r0.z = saturate(AdditionalBlurParams.w + r0.z);
  r0.w = BokehParams.z * r0.z;
  o1.z = r0.z;
  r1.xy = uv * DirectionalBlurUVScaleBias.xy + DirectionalBlurUVScaleBias.zw;
  r0.xyz = HDREffects__OriginalSceneTexture__TexObj__.SampleLevel(ColorClamp, sceneUV, 0.0).xyz;
  r0.xyz = log2(abs(r0.xyz));
  r0.xyz = BokehContrast.x * r0.xyz; // Applies a gamma, likely so it can blur the texture in gamma space to better control highlights
  o0.xyz = exp2(r0.xyz);
  r0.x = dot(abs(r1.xy), SourceSize.xy);
  o1.xy = float2(8.0,8.0) * r1.xy;
  r0.y = max(r0.x, r0.w);
  r0.x = max(r0.x, r0.y);
  r0.x = -0.899999976 + r0.x;
  r0.x = max(0.0, r0.x);
  o0.w = BokehParams.w + r0.x;
  o1.w = 0.0;
}