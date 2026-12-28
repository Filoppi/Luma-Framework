#include "../includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float4x4 InvViewProjectionMatrix : packoffset(c0);
  float3 CameraWorldPos : packoffset(c4);
  float4 ObjectWorldPositionAndRadius : packoffset(c5);
  float3 ObjectOrientation : packoffset(c6);
  float3 ObjectPostProjectionPosition : packoffset(c7);
  float3 ObjectNDCPosition : packoffset(c8);
  float4 ObjectMacroUVScales : packoffset(c9);
  float3 FoliageImpulseDirection : packoffset(c10);
  float4 FoliageNormalizedRotationAxisAndAngle : packoffset(c11);
  float4 WindDirectionAndSpeed : packoffset(c12);
  bool bEnableDistanceShadowFading : packoffset(c13);
  float2 DistanceFadeParameters : packoffset(c13.y);
  float4 UniformPixelVector_0 : packoffset(c14);
  float4 UniformPixelVector_1 : packoffset(c15);
  float4 UniformPixelVector_2 : packoffset(c16);
  float4 UniformPixelVector_3 : packoffset(c17);
  float4 UniformPixelVector_4 : packoffset(c18);
  float4 UniformPixelVector_5 : packoffset(c19);
  float UniformPixelScalar_0 : packoffset(c20);
  float UniformPixelScalar_1 : packoffset(c20.y);
  float UniformPixelScalar_2 : packoffset(c20.z);
  float UniformPixelScalar_3 : packoffset(c20.w);
  float UniformPixelScalar_4 : packoffset(c21);
  float UniformPixelScalar_5 : packoffset(c21.y);
  float UniformPixelScalar_6 : packoffset(c21.z);
  float UniformPixelScalar_7 : packoffset(c21.w);
  float UniformPixelScalar_8 : packoffset(c22);
  float UniformPixelScalar_9 : packoffset(c22.y);
  float UniformPixelScalar_10 : packoffset(c22.z);
  float4x4 LocalToWorld : packoffset(c23);
  float4x4 PreviousLocalToWorld : packoffset(c27);
  float LocalToWorldRotDeterminantFlip : packoffset(c31);
  float3x3 WorldToLocal : packoffset(c32);
  float4 LightmapCoordinateScaleBias : packoffset(c35);
  float4 ShadowmapCoordinateScaleBias : packoffset(c36);
  float4 LightColorAndFalloffExponent : packoffset(c37);
  float3 DistanceFieldParameters : packoffset(c38);
  float4x4 ScreenToShadowMatrix : packoffset(c39);
  float3 ShadowBufferAndTexelSize : packoffset(c43);
  bool bReceiveDynamicShadows : packoffset(c43.w);
  float4 AlphaTestSetup : packoffset(c44);
  float MotionBlurMask : packoffset(c45) = {0};
  float3 SpotDirection : packoffset(c45.y);
  float2 SpotAngles : packoffset(c46);
  float3 UpperSkyColor : packoffset(c47);
  float3 LowerSkyColor : packoffset(c48);
  float4 AmbientColorAndSkyFactor : packoffset(c49);
}

cbuffer PSOffsetConstants : register(b2)
{
  float4 ScreenPositionScaleBias : packoffset(c0);
  float4 MinZ_MaxZRatio : packoffset(c1);
}

SamplerState SceneColorTexture_s : register(s0);
SamplerState SpecialMaskColorTexture_s : register(s1);
SamplerState Texture2D_0_s : register(s2);
Texture2D<float4> SceneColorTexture : register(t0);
Texture2D<float4> SpecialMaskColorTexture : register(t1);
Texture2D<float4> Texture2D_0 : register(t2);

void main(
  float4 v0 : COLOR0,
  float4 v1 : TEXCOORD0,
  float4 v2 : TEXCOORD4,
  float4 v3 : TEXCOORD5,
  float4 v4 : TEXCOORD6,
  uint v5 : SV_IsFrontFace0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2;

  if ((AlphaTestSetup.x == 5.0 && AlphaTestSetup.y >= 1.0) ||
    (AlphaTestSetup.x == 7.0 && AlphaTestSetup.y > 1.0))
  {
    discard;
  }

  r0.xy = v3.xy / v3.ww;
  r0.xy = r0.xy * ScreenPositionScaleBias.xy + ScreenPositionScaleBias.wz;
  r1.xyzw = SceneColorTexture.Sample(SceneColorTexture_s, r0.xy).xyzw;
  r2.xyz = pow(abs(r1.xyz), 1.5); // Luma: fixed tiny min that raised blacks
  r2.xyz = r2.xyz + r2.xyz;
  r0.z = GetLuminance(r2.xyz); // Luma: fixed BT.601 luminance
  r2.xyzw = SpecialMaskColorTexture.Sample(SpecialMaskColorTexture_s, r0.xy).xyzw;
  r0.xyw = r1.xyz - r0.z;
  r0.xyz = r2.z * r0.xyw + r0.z;
  r0.xyz = r0.xyz - r1.xyz;
  r0.xyz = UniformPixelScalar_0 * r0.xyz + r1.xyz;
  r1.xy = float2(-0.5,-0.5) + v1.xy;
  r2.x = dot(UniformPixelVector_1.xy, r1.xy);
  r2.y = dot(UniformPixelVector_2.xy, r1.xy);
  r0.w = dot(r2.xy, r2.xy);
  r0.w = sqrt(r0.w);
  r0.w = r2.x / r0.w;
  r0.w = 0.5 * r0.w;
  r2.x = dot(UniformPixelVector_3.xy, r1.xy);
  r2.y = dot(UniformPixelVector_4.xy, r1.xy);
  r1.x = dot(r2.xy, r2.xy);
  r1.x = sqrt(r1.x);
  r1.x = r2.y / r1.x;
  r1.x = 3 + r1.x;
  r1.x = r1.x * r0.w;
  r1.zw = r2.xy * r2.xy;
  r0.w = r1.w + r1.z;
  r1.y = UniformPixelScalar_10 + r0.w;
  r1.xy = 0.1 * r1.xy;
  r1.xyzw = Texture2D_0.Sample(Texture2D_0_s, r1.xy).xyzw;
  r1.x = r1.z + r1.z;
  r1.xyz = UniformPixelVector_5.xyz * r1.xxx;
  r1.w = (r0.w < 9.99999997e-007);
  r0.w = dot(r0.ww, r0.ww);
  r0.w = min(1, r0.w);
  r0.w = r1.w ? 0 : r0.w;
  r1.xyz = r0.w * r1.xyz;
  r0.xyz = UniformPixelScalar_0 * r1.xyz + r0.xyz;
  r0.xyz = UniformPixelVector_0.xyz + r0.xyz;

  o0.xyz = r0.xyz * v2.w + v2.xyz;
  o0.w = 1;
}