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
  float3x3 LocalToWorldMatrix : packoffset(c14);
  float3x3 WorldToLocalMatrix : packoffset(c17);
  float3x3 WorldToViewMatrix : packoffset(c20);
  float4 UniformPixelVector_0 : packoffset(c23);
  float4 UniformPixelVector_1 : packoffset(c24);
  float4 UniformPixelVector_2 : packoffset(c25);
  float4 UniformPixelVector_3 : packoffset(c26);
  float4 UniformPixelVector_4 : packoffset(c27);
  float4 UniformPixelVector_5 : packoffset(c28);
  float4 UniformPixelVector_6 : packoffset(c29);
  float UniformPixelScalar_0 : packoffset(c30);
  float UniformPixelScalar_1 : packoffset(c30.y);
  float UniformPixelScalar_2 : packoffset(c30.z);
  float UniformPixelScalar_3 : packoffset(c30.w);
  float UniformPixelScalar_4 : packoffset(c31);
  float UniformPixelScalar_5 : packoffset(c31.y);
  float UniformPixelScalar_6 : packoffset(c31.z);
  float UniformPixelScalar_7 : packoffset(c31.w);
  float UniformPixelScalar_8 : packoffset(c32);
  float UniformPixelScalar_9 : packoffset(c32.y);
  float UniformPixelScalar_10 : packoffset(c32.z);
  float UniformPixelScalar_11 : packoffset(c32.w);
  float UniformPixelScalar_12 : packoffset(c33);
  float UniformPixelScalar_13 : packoffset(c33.y);
  float UniformPixelScalar_14 : packoffset(c33.z);
  float UniformPixelScalar_15 : packoffset(c33.w);
  float UniformPixelScalar_16 : packoffset(c34);
  float UniformPixelScalar_17 : packoffset(c34.y);
  float UniformPixelScalar_18 : packoffset(c34.z);
  float UniformPixelScalar_19 : packoffset(c34.w);
  float UniformPixelScalar_20 : packoffset(c35);
  float UniformPixelScalar_21 : packoffset(c35.y);
  float UniformPixelScalar_22 : packoffset(c35.z);
  float UniformPixelScalar_23 : packoffset(c35.w);
  float UniformPixelScalar_24 : packoffset(c36);
  float UniformPixelScalar_25 : packoffset(c36.y);
  float UniformPixelScalar_26 : packoffset(c36.z);
  float UniformPixelScalar_27 : packoffset(c36.w);
  float UniformPixelScalar_28 : packoffset(c37);
  float UniformPixelScalar_29 : packoffset(c37.y);
  float UniformPixelScalar_30 : packoffset(c37.z);
  float UniformPixelScalar_31 : packoffset(c37.w);
  float UniformPixelScalar_32 : packoffset(c38);
  float UniformPixelScalar_33 : packoffset(c38.y);
  float UniformPixelScalar_34 : packoffset(c38.z);
  float UniformPixelScalar_35 : packoffset(c38.w);
  float UniformPixelScalar_36 : packoffset(c39);
  float UniformPixelScalar_37 : packoffset(c39.y);
  float UniformPixelScalar_38 : packoffset(c39.z);
  float UniformPixelScalar_39 : packoffset(c39.w);
  float UniformPixelScalar_40 : packoffset(c40);
  float UniformPixelScalar_41 : packoffset(c40.y);
  float UniformPixelScalar_42 : packoffset(c40.z);
  float UniformPixelScalar_43 : packoffset(c40.w);
  float4x4 LocalToWorld : packoffset(c41);
  float4x4 PreviousLocalToWorld : packoffset(c45);
  float LocalToWorldRotDeterminantFlip : packoffset(c49);
  float3x3 WorldToLocal : packoffset(c50);
  float4 LightmapCoordinateScaleBias : packoffset(c53);
  float4 ShadowmapCoordinateScaleBias : packoffset(c54);
  float4 LightColorAndFalloffExponent : packoffset(c55);
  float3 DistanceFieldParameters : packoffset(c56);
  float4x4 ScreenToShadowMatrix : packoffset(c57);
  float3 ShadowBufferAndTexelSize : packoffset(c61);
  bool bReceiveDynamicShadows : packoffset(c61.w);
  float4 AlphaTestSetup : packoffset(c62);
  float MotionBlurMask : packoffset(c63) = {0};
  float3 SpotDirection : packoffset(c63.y);
  float2 SpotAngles : packoffset(c64);
  float3 UpperSkyColor : packoffset(c65);
  float3 LowerSkyColor : packoffset(c66);
  float4 AmbientColorAndSkyFactor : packoffset(c67);
}

cbuffer PSOffsetConstants : register(b2)
{
  float4 ScreenPositionScaleBias : packoffset(c0);
  float4 MinZ_MaxZRatio : packoffset(c1);
}

SamplerState SceneColorTexture_s : register(s0);
SamplerState SpecialMaskColorTexture_s : register(s1);
SamplerState Texture2D_0_s : register(s2);
SamplerState Texture2D_1_s : register(s3);
SamplerState Texture2D_2_s : register(s4);
SamplerState Texture2D_3_s : register(s5);
Texture2D<float4> Texture2D_0 : register(t0);
Texture2D<float4> SpecialMaskColorTexture : register(t1);
Texture2D<float4> SceneColorTexture : register(t2);
Texture2D<float4> Texture2D_1 : register(t3);
Texture2D<float4> Texture2D_2 : register(t4);
Texture2D<float4> Texture2D_3 : register(t5);

#define cmp

void main(
  float3 v0 : COLOR0,
  float4 v1 : COLOR1,
  float4 v2 : TEXCOORD0,
  float4 v3 : TEXCOORD4,
  float4 v4 : TEXCOORD5,
  float4 v5 : TEXCOORD6,
  uint v6 : SV_IsFrontFace0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2,r3,r4,r5,r6,r7;

  if ((AlphaTestSetup.x == 5.0 && AlphaTestSetup.y >= 1.0) ||
    (AlphaTestSetup.x == 7.0 && AlphaTestSetup.y > 1.0))
  {
    discard;
  }

  r0.xy = float2(3.3,3.3) * v2.xy;
  r0.xy = saturate(r0.xy);
  r0.zw = float2(1,1) + -v2.xy;
  r0.zw = saturate(float2(3.3,3.3) * r0.zw);
  r0.xy = r0.xy + r0.zw;
  r0.z = r0.x + r0.y;
  r0.x = -r0.x * r0.y + r0.z;
  r0.x = 1 + -r0.x;
  r0.yz = v2.xy * float2(5.2,2.6) + UniformPixelVector_1.xy;
  r1.xyzw = Texture2D_0.Sample(Texture2D_0_s, r0.yz).xyzw;
  r0.yz = float2(-0.5,-0.5) + v2.xy;
  r0.yz = r0.yz * r0.yz;
  r0.y = r0.z + r0.y;
  r0.z = 5 * r0.y;
  r0.w = r1.x * r0.z;
  r1.xy = v2.xy * float2(3.6,1.8) + UniformPixelVector_2.xy;
  r1.xyzw = Texture2D_0.Sample(Texture2D_0_s, r1.xy).xyzw;
  r0.z = r1.x * r0.z;
  r0.zw = r0.ww * r0.zz + v2.xy;
  r1.xy = r0.zw * float2(2,-2) + float2(-1,1);
  r1.xy = r1.xy * ScreenPositionScaleBias.xy + ScreenPositionScaleBias.wz;
  r2.xyzw = SpecialMaskColorTexture.Sample(SpecialMaskColorTexture_s, r1.xy).xyzw;
  r3.xyz = UniformPixelVector_3.www * UniformPixelVector_3.xyz;
  r1.zw = v4.xy / v4.ww;
  r1.zw = r1.zw * ScreenPositionScaleBias.xy + ScreenPositionScaleBias.wz;
  r4.xyzw = SceneColorTexture.Sample(SceneColorTexture_s, r1.zw).xyzw;
  r5.xyz = UniformPixelScalar_9 + r4.xyz;
  r2.x = v2.y * v1.w;
  r2.x = r2.x * 0.5 + 0.5;
  r2.x = UniformPixelVector_4.y + -r2.x;
  r6.xy = v2.xy * float2(1,70) + UniformPixelVector_5.xy;
  r6.xyzw = Texture2D_1.Sample(Texture2D_1_s, r6.xy).xyzw;
  r6.xyz = float3(0.5,0.5,1) * r6.xyz;
  r6.xyz = r2.xxx * float3(-0.1,-0.25,-0.26) + r6.xyz;
  r1.zw = r1.zw * float2(3.125,1.875) + UniformPixelVector_6.xy;
  r7.xyzw = Texture2D_2.Sample(Texture2D_2_s, r1.zw).xyzw;
  r7.yzw = r7.xxx * float3(8,8,8) + r6.xyz;
  r6.xyz = r7.yzw * r6.xyz;
  r6.xyz = UniformPixelScalar_35 * r6.xyz;
  r7.xyz = r6.xyz * 0.1 + r7.xxx;
  r5.xyz = r7.xyz * r5.xyz;
  r1.xyzw = SceneColorTexture.Sample(SceneColorTexture_s, r1.xy).xyzw;
  r5.xyz = r1.xyz * float3(7,5.5,4) + r5.xyz;
  r5.xyz = float3(-0.07,-0.056,0.06) + r5.xyz;
  r1.w = GetLuminance(r5.xyz); // Luma: fixed BT.601 luminance
  r7.xyz = r1.www + -r5.xyz;
  r5.xyz = r7.xyz * 0.9 + r5.xyz;
  r7.xyzw = Texture2D_3.Sample(Texture2D_3_s, r0.zw).xyzw;
  r0.y = r7.x + r0.y;
  r0.z = r0.y + r0.y;
  r0.w = cmp(abs(r0.z) < 9.99999997e-007);
  r1.w = abs(r0.z) * abs(r0.z);
  r0.z = r1.w * abs(r0.z);
  r0.z = r0.w ? 0 : r0.z;
  r5.xyz = r0.zzz * -r5.xyz + r5.xyz;
  r3.xyz = r5.xyz * r3.xyz;
  r4.xyz = UniformPixelScalar_36 + r4.xyz;
  r4.xyz = r4.xyz * r6.xyz;
  r4.xyz = r4.xyz * float3(5,5,5) + float3(1,1,1);
  r5.xyz = r1.xyz * float3(2,2.5,1) + float3(-0.02,-0.006,0.01);
  r5.xyz = UniformPixelScalar_38 * r5.xyz + UniformPixelScalar_39;
  r5.xyz = pow(abs(r5.xyz), 1.6); // Luma: fixed pow min clamps
  r0.z = GetLuminance(r5.xyz); // Luma: fixed BT.601 luminance
  r6.xyz = r0.zzz + -r5.xyz;
  r5.xyz = UniformPixelScalar_40 * r6.xyz + r5.xyz;
  r4.xyz = r5.xyz * r4.xyz;
  r0.z = min(65503, r4.w);
  r0.z = r0.z * MinZ_MaxZRatio.z + -MinZ_MaxZRatio.w;
  r0.z = 1 / r0.z;
  r0.z = -v4.w + r0.z;
  r0.z = 0.0500000007 * r0.z;
  r0.w = cmp(abs(r0.z) < 9.99999997e-007);
  r1.w = abs(r0.z) * abs(r0.z);
  r1.w = r1.w * abs(r0.z);
  r1.w = min(1, r1.w);
  r0.z = saturate(r0.z);
  r0.z = -r0.z * r0.z + 1;
  r0.z = r1.w * r0.z;
  r0.z = UniformPixelScalar_41 * r0.z;
  r0.z = r0.z * 10 + 2;
  r0.z = r0.w ? 2 : r0.z;
  r4.xyz = max(float3(0,0,0), r4.xyz);
  r4.xyz = min(r4.xyz, r0.zzz);
  r0.z = cmp(r2.w >= 0);
  r0.w = cmp(0 < r2.w);
  r2.xzw = r0.www ? r3.xyz : r4.xyz;
  r2.xzw = r0.zzz ? r2.xzw : r4.xyz;
  r1.xyz = -r2.xzw + r1.xyz;
  r1.xyz = r2.yyy * r1.xyz + r2.xzw;
  r2.xyz = r1.xyz * r0.xxx;
  r0.y = UniformPixelScalar_43 * r0.y;
  r0.z = cmp(abs(r0.y) < 9.99999997e-007);
  r0.w = abs(r0.y) * abs(r0.y);
  r0.y = abs(r0.y) * r0.w;
  r0.y = r0.z ? 0 : r0.y;
  r0.xzw = -r0.xxx * r1.xyz + float3(1,0,0);
  r0.xyz = r0.yyy * r0.xzw + r2.xyz;
  r0.xyz = UniformPixelVector_0.xyz + r0.xyz;
  o0.xyz = r0.xyz * v3.www + v3.xyz;
  o0.w = 1;
}