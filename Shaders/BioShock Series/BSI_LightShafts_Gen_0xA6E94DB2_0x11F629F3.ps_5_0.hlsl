#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float4x4 ScreenToWorld : packoffset(c0);
  float2 TextureSpaceBlurOrigin : packoffset(c4);
  float4 WorldSpaceBlurOriginAndRadius : packoffset(c5);
  float4 WorldSpaceCameraPositionAndDistance : packoffset(c6);
  float4 UVMinMax : packoffset(c7);
  float4 AspectRatioAndInvAspectRatio : packoffset(c8);
  float4 LightShaftParameters : packoffset(c9);
  float4 BloomTintAndThreshold : packoffset(c10);
  float DistanceFade : packoffset(c11);
  float4 SampleOffsets[2] : packoffset(c12);
  float BlurPassIndex : packoffset(c14);
}

cbuffer PSOffsetConstants : register(b2)
{
  float4 ScreenPositionScaleBias : packoffset(c0);
  float4 MinZ_MaxZRatio : packoffset(c1);
  float NvStereoEnabled : packoffset(c2);
}

SamplerState SceneDepthTexture_s : register(s0);
SamplerState SceneColorTexture_s : register(s1);
Texture2D<float4> SceneColorTexture : register(t0);
Texture2D<float4> SceneDepthTexture : register(t1);

float LightShaftEdgeMask(float2 uv, float aspectRatio)
{
  float2 p = (uv - UVMinMax.xy) / UVMinMax.zw;
#if ENABLE_LUMA
  // Luma: Keep the side fades anchored to the screen edges without stretching them on ultrawide.
  if (aspectRatio > 16.0 / 9.0)
    p.x = min(min(p.x, 1.0 - p.x) * (aspectRatio / (16.0 / 9.0)), 0.5);
#endif
  float edge = 1.0 - 8.0 * (p.x * (1.0 - p.x) * p.y * (1.0 - p.y));
  return (edge * edge) * (edge * edge);
}

#if _11F629F3
// Luma: 0x11F629F3 uses four depth samples to mask bloom and occlusion.
// Bloom fades with screen-space distance from the projected light.
float GetShaftDepth(float2 uv)
{
  float depth = min(SceneDepthTexture.SampleLevel(SceneDepthTexture_s, uv, 0).x, 0.999);
  return rcp(depth * MinZ_MaxZRatio.z - MinZ_MaxZRatio.w);
}

void main(float2 uv : TEXCOORD0, float4 v1 : TEXCOORD1, out float4 o0 : SV_Target0)
{
  float2 uv1 = uv - SampleOffsets[0].zw;
  float2 uv2 = uv - SampleOffsets[1].xy;
  float2 uv3 = uv - SampleOffsets[1].zw;
  float3 color = SceneColorTexture.Sample(SceneColorTexture_s, uv).rgb;
  color += SceneColorTexture.Sample(SceneColorTexture_s, uv1).rgb;
  color += SceneColorTexture.Sample(SceneColorTexture_s, uv2).rgb;
  color += SceneColorTexture.Sample(SceneColorTexture_s, uv3).rgb;
  color *= 0.25;

  float luminance = max(dot(color, float3(0.30, 0.59, 0.11)), 6.10351999e-005);
  color = color * LightShaftParameters.y / luminance * max(luminance - BloomTintAndThreshold.w, 0.0);
  color += color;

  float4 depth = float4(GetShaftDepth(uv), GetShaftDepth(uv1), GetShaftDepth(uv2), GetShaftDepth(uv3));
  float occlusion = dot(saturate(depth * LightShaftParameters.x), 0.25.xxxx);
  float bloom = dot(saturate((depth - 0.5 / LightShaftParameters.x) * LightShaftParameters.x), 0.25.xxxx);

  // Luma: Match the edge fade and radial distance in the other shaft passes.
  float edge = LightShaftEdgeMask(uv, AspectRatioAndInvAspectRatio.y);
  float distanceToLight = length(TextureSpaceBlurOrigin - uv * AspectRatioAndInvAspectRatio.zw);
#if ENABLE_LUMA
  // UE3 measures radial distances in screen widths. Keep the 16:9 falloff at the same height.
  distanceToLight *= AspectRatioAndInvAspectRatio.y / (16.0 / 9.0);
#endif
  float fade = 1.0 - min(1.0, 5.0 * distanceToLight);
  o0.rgb = color * bloom * (1.0 - edge) * (fade * fade) * 0.25;
  o0.a = max(occlusion, edge);
}
#else
// Luma: 0xA6E94DB2 reconstructs world positions from depth and the view ray.
// Distance to the light relative to its radius controls bloom and occlusion.
void main(
  float4 v0 : TEXCOORD0,
  float4 v1 : TEXCOORD1,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2,r3;
  r0.xyz = SceneColorTexture.Sample(SceneColorTexture_s, v0.xy).xyz;
  r1.xy = -SampleOffsets[0].zw + v0.xy;
  r2.xyz = SceneColorTexture.Sample(SceneColorTexture_s, r1.xy).xyz;
  r0.w = SceneDepthTexture.SampleLevel(SceneDepthTexture_s, r1.xy, 0).x;
  r0.w = min(0.999000013, r0.w);
  r0.w = r0.w * MinZ_MaxZRatio.z + -MinZ_MaxZRatio.w;
  r0.w = 1 / r0.w;
  r1.xyz = v1.xyz * r0.www + WorldSpaceCameraPositionAndDistance.xyz;
  r1.xyz = -WorldSpaceBlurOriginAndRadius.xyz + r1.xyz;
  r0.w = dot(r1.xyz, r1.xyz);
  r1.y = sqrt(r0.w);
  r0.xyz = r2.xyz + r0.xyz;
  r2.xyzw = -SampleOffsets[1].xyzw + v0.xyxy;
  r3.xyz = SceneColorTexture.Sample(SceneColorTexture_s, r2.xy).xyz;
  r0.xyz = r3.xyz + r0.xyz;
  r3.xyz = SceneColorTexture.Sample(SceneColorTexture_s, r2.zw).xyz;
  r0.w = SceneDepthTexture.SampleLevel(SceneDepthTexture_s, r2.xy, 0).x;
  r0.w = min(0.999000013, r0.w);
  r0.w = r0.w * MinZ_MaxZRatio.z + -MinZ_MaxZRatio.w;
  r0.w = 1 / r0.w;
  r2.xyz = v1.xyz * r0.www + WorldSpaceCameraPositionAndDistance.xyz;
  r2.xyz = -WorldSpaceBlurOriginAndRadius.xyz + r2.xyz;
  r0.w = dot(r2.xyz, r2.xyz);
  r1.zw = sqrt(r0.ww);
  r0.xyz = r3.xyz + r0.xyz;
  r0.xyz = float3(0.25,0.25,0.25) * r0.xyz;
  r2.xyz = LightShaftParameters.y * r0.xyz;
  r0.x = dot(r0.xyz, float3(0.300000012,0.589999974,0.109999999));
  r0.x = max(6.10351999e-005, r0.x);
  r0.yzw = r2.xyz / r0.x;
  r0.x = -BloomTintAndThreshold.w + r0.x;
  r0.x = max(0, r0.x);
  r0.xyz = r0.yzw * r0.x;
  r0.xyz = r0.xyz + r0.xyz;
  // Luma: This permutation didn't use the aspect ratio constant, so get it from the scene.
  float2 sceneSize;
  SceneColorTexture.GetDimensions(sceneSize.x, sceneSize.y);
  r0.w = LightShaftEdgeMask(v0.xy, sceneSize.x / sceneSize.y);
  r0.xyz *= 1.0 - r0.w;
  r2.x = 1 + -DistanceFade;
  r0.xyz = r2.x * r0.xyz;
  r2.x = SceneDepthTexture.SampleLevel(SceneDepthTexture_s, v0.xy, 0).x;
  r2.x = min(0.999000013, r2.x);
  r2.x = r2.x * MinZ_MaxZRatio.z + -MinZ_MaxZRatio.w;
  r2.x = 1 / r2.x;
  r2.yzw = v1.xyz * r2.x + WorldSpaceCameraPositionAndDistance.xyz;
  r3.xyz = v1.xyz * r2.x;
  r2.x = dot(r3.xyz, r3.xyz);
  r2.x = sqrt(r2.x);
  r2.x = WorldSpaceCameraPositionAndDistance.w + -r2.x;
  r2.x = saturate(r2.x / WorldSpaceBlurOriginAndRadius.w);
  r2.x = 1 + -r2.x;
  r2.yzw = -WorldSpaceBlurOriginAndRadius.xyz + r2.yzw;
  r2.y = dot(r2.yzw, r2.yzw);
  r1.x = sqrt(r2.y);
  r1.xyzw = r1.xyzw / WorldSpaceBlurOriginAndRadius.w;
  r3.xyzw = saturate(float4(3,3,3,3) * r1.xyzw);
  r1.xyzw = saturate(r1.xyww);
  r1.x = dot(r1.xyzw, float4(0.25,0.25,0.25,0.25));
  r1.x = max(r1.x, r2.x);
  r1.x = r1.x * r1.x;
  r1.x = r1.x * r1.x;
  r0.w = max(r1.x, r0.w);
  r1.x = dot(r3.xyzw, float4(0.25,0.25,0.25,0.25));
  r1.x = 1 + -r1.x;
  r1.x = r1.x * r1.x;
  r0.xyz = r1.x * r0.xyz;
  o0.xyz = float3(0.25,0.25,0.25) * r0.xyz;
  r0.x = DistanceFade * DistanceFade;
  o0.w = max(r0.w, r0.x);
}
#endif