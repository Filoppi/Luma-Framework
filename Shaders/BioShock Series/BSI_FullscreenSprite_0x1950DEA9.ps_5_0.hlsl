#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float4x4 LocalToWorld : packoffset(c0);
  float4x4 InvViewProjectionMatrix : packoffset(c4);
  float3 CameraWorldPos : packoffset(c8);
  float4 ObjectWorldPositionAndRadius : packoffset(c9);
  float3 ObjectOrientation : packoffset(c10);
  float3 ObjectPostProjectionPosition : packoffset(c11);
  float3 ObjectNDCPosition : packoffset(c12);
  float4 ObjectMacroUVScales : packoffset(c13);
  float3 FoliageImpulseDirection : packoffset(c14);
  float4 FoliageNormalizedRotationAxisAndAngle : packoffset(c15);
  float4 WindDirectionAndSpeed : packoffset(c16);
  float3 CameraWorldDirection : packoffset(c17) = {1,0,0};
  float4 ObjectOriginAndPrimitiveID : packoffset(c18) = {0,0,0,0};
  float OcclusionPercentage : packoffset(c19);
  float4 UniformPixelVector_0 : packoffset(c20);
  float4 UniformPixelVector_1 : packoffset(c21);
  float4 UniformPixelVector_2 : packoffset(c22);
  float4 UniformPixelVector_3 : packoffset(c23);
  float4 UniformPixelVector_4 : packoffset(c24);
  float4 UniformPixelVector_5 : packoffset(c25);
  float4 UniformPixelVector_6 : packoffset(c26);
  float4 UniformPixelVector_7 : packoffset(c27);
  float4 UniformPixelScalars_0 : packoffset(c28);
  float4 UniformPixelScalars_1 : packoffset(c29);
  float4 UniformPixelScalars_2 : packoffset(c30);
  float4 UniformPixelScalars_3 : packoffset(c31);
  float4 UniformPixelScalars_4 : packoffset(c32);
  float4 CameraWorldPosition : packoffset(c33);
  float4 CameraRight : packoffset(c34);
  float4 CameraUp : packoffset(c35);
  float4 ScreenAlignment : packoffset(c36);
  float NormalsType : packoffset(c37);
  float4 NormalsSphereCenter : packoffset(c38);
  float4 NormalsCylinderUnitDirection : packoffset(c39);
  float AxisRotationVectorSourceIndex : packoffset(c40);
  float4 AxisRotationVectors[2] : packoffset(c41);
  float3 ParticleUpRightResultScalars : packoffset(c43);
  float3 IrradianceUVWScale : packoffset(c44);
  float3 IrradianceUVWBias : packoffset(c45);
}

SamplerState Texture2D_0_s : register(s0);
SamplerState Texture2D_1_s : register(s1);
SamplerState Texture2D_2_s : register(s2);
Texture2D<float4> Texture2D_0 : register(t0);
Texture2D<float4> Texture2D_1 : register(t1);
Texture2D<float4> Texture2D_2 : register(t2);

// This draws a fullscreen sprite, however in ultrawide it stretches
void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : TEXCOORD5,
  float4 v2 : TEXCOORD6,
  uint v3 : SV_IsFrontFace0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1;
  r0.xy = UniformPixelScalars_0.w * v0.xy + UniformPixelScalars_1.yy;
  r0.xy = UniformPixelVector_2.xy + r0.xy;
  r0.zw = float2(-0.5,-0.5) + r0.xy;
  r1.x = dot(float2(0.453596115,-0.891207397), r0.zw);
  r1.y = dot(float2(0.891207397,0.453596115), r0.zw);
  r0.zw = UniformPixelVector_4.xy + r1.xy;
  r0.zw = float2(0.5,0.5) + r0.zw;
  r0.zw = Texture2D_1.Sample(Texture2D_1_s, r0.zw).xy;
  r0.zw = r0.wz * float2(2,2) + float2(-1,-1);
  r0.zw = UniformPixelScalars_3.w * r0.zw;
  r1.xy = UniformPixelVector_3.xy + r0.xy;
  r1.xy = Texture2D_0.Sample(Texture2D_0_s, r1.xy).xy;
  r1.xy = r1.xy * float2(2,2) + float2(-1,-1);
  r1.xy = UniformPixelScalars_2.zz * r1.xy;
  r0.zw = r1.xy * float2(0.1,0.1) + r0.zw;
  r0.zw = r0.zw + r0.xy;

#if ENABLE_LUMA // TODO: make sure this isn't used by any other non fullscreen object!!!
  // Unstretch and wrap around 16:9
  float aspectRatio = LumaSettings.SwapchainSize.x * LumaSettings.SwapchainInvSize.y;
  float relativeAspectRatio = max(aspectRatio / (16.0 / 9.0), 1.0);
  r0.xz = ((r0.xz - 0.5) * relativeAspectRatio) + 0.5;
  r0.xz = MirrorUV(r0.xz);
#endif

  r1.xyz = Texture2D_2.Sample(Texture2D_2_s, r0.xy).xyz;
  r0.xy = Texture2D_2.Sample(Texture2D_2_s, r0.zw).xy;
  r0.zw = -r0.xy * float2(1,0.5) + r1.xy;
  r0.xy = float2(1,0.5) * r0.xy;
  r0.xy = r1.zz * r0.zw + r0.xy;
  r0.x = UniformPixelScalars_4.x * r0.x + r0.y;
  r0.x = UniformPixelScalars_4.z + r0.x;
  o0.xyzw = UniformPixelVector_5.xyzz + r0.x;
}