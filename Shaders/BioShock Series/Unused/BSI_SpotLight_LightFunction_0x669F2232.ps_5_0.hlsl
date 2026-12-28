#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float4 LightAttenuationMask : packoffset(c0);
  float4x4 InvViewProjectionMatrix : packoffset(c1);
  float3 CameraWorldPos : packoffset(c5);
  float4 ObjectWorldPositionAndRadius : packoffset(c6);
  float3 ObjectOrientation : packoffset(c7);
  float3 ObjectPostProjectionPosition : packoffset(c8);
  float3 ObjectNDCPosition : packoffset(c9);
  float4 ObjectMacroUVScales : packoffset(c10);
  float3 FoliageImpulseDirection : packoffset(c11);
  float4 FoliageNormalizedRotationAxisAndAngle : packoffset(c12);
  float4 WindDirectionAndSpeed : packoffset(c13);
  float3 CameraWorldDirection : packoffset(c14) = {1,0,0};
  float4 ObjectOriginAndPrimitiveID : packoffset(c15) = {0,0,0,0};
  float4 UniformPixelVector_0 : packoffset(c16);
  float4 UniformPixelVector_1 : packoffset(c17);
  float4 UniformPixelVector_2 : packoffset(c18);
  float4 UniformPixelVector_3 : packoffset(c19);
  float4 UniformPixelVector_4 : packoffset(c20);
  float4 UniformPixelVector_5 : packoffset(c21);
  float4 UniformPixelVector_6 : packoffset(c22);
  float4 UniformPixelVector_7 : packoffset(c23);
  float4 UniformPixelVector_8 : packoffset(c24);
  float4 UniformPixelScalars_0 : packoffset(c25);
  float4 UniformPixelScalars_1 : packoffset(c26);
  float4 UniformPixelScalars_2 : packoffset(c27);
  float4 UniformPixelScalars_3 : packoffset(c28);
  float4 UniformPixelScalars_4 : packoffset(c29);
  float4 UniformPixelScalars_5 : packoffset(c30);
  float4x4 ScreenToLight : packoffset(c31);
  float4 SpotPositionAndInverseRadius : packoffset(c35);
  float4 SpotColorAndFalloffExponent : packoffset(c36);
  float4 SpotDirectionAndAngles : packoffset(c37);
}

cbuffer PSOffsetConstants : register(b2)
{
  float4 ScreenPositionScaleBias : packoffset(c0);
  float4 MinZ_MaxZRatio : packoffset(c1);
  float NvStereoEnabled : packoffset(c2);
}

SamplerState SceneDepthTexture_s : register(s0);
SamplerState MaterialBufferTexture_s : register(s1);
SamplerState LightAttenuationTexture_s : register(s2);
SamplerState Texture2D_0_s : register(s3);
Texture2D<float4> MaterialBufferTexture : register(t0);
Texture2D<float4> SceneDepthTexture : register(t1);
Texture2D<float4> LightAttenuationTexture : register(t2);
Texture2D<float4> Texture2D_0 : register(t3);

void main(
  float4 v0 : TEXCOORD0,
  float4 v1 : TEXCOORD1,
  float4 v2 : TEXCOORD2,
  out float4 o0 : SV_Target0,
  out float4 o1 : SV_Target1)
{
  float4 r0,r1,r2,r3,r4;
  r0.x = SceneDepthTexture.SampleLevel(SceneDepthTexture_s, v0.xy, 0).x;
  r0.x = min(0.999000013, r0.x);
  r0.x = r0.x * MinZ_MaxZRatio.z + -MinZ_MaxZRatio.w;
  r0.x = 1 / r0.x;
  r0.yz = v2.xy * r0.xx;
  r0.zw = ScreenToLight._m01_m11 * r0.zz;
  r0.yz = ScreenToLight._m00_m10 * r0.yy + r0.zw;
  r0.yz = ScreenToLight._m02_m12 * r0.xx + r0.yz;
  r1.xyz = -v1.xyz * r0.xxx + SpotPositionAndInverseRadius.xyz;
  r0.xy = ScreenToLight._m03_m13 + r0.yz;
  r2.xyzw = float4(-0.100000001,-0.100000001,-0.5,-0.5) + r0.xyxy;
  r3.x = dot(float2(0.00579623412,0.999983191), r2.zw);
  r3.y = dot(float2(-0.999983191,0.00579623412), r2.zw);
  r0.zw = float2(0.400000006,0.400000006) + r3.xy;
  r3.x = dot(UniformPixelVector_4.xy, r0.zw);
  r3.y = dot(UniformPixelVector_5.xy, r0.zw);
  r0.zw = float2(0.100000001,0.100000001) + r3.xy;
  r2.zw = UniformPixelVector_6.xy + r0.xy;
  r0.xy = UniformPixelVector_3.xy + r0.xy;
  r0.zw = r2.zw + r0.zw;
  r3.xyz = Texture2D_0.Sample(Texture2D_0_s, r0.zw).xyz;
  r3.xyz = max(float3(9.99999997e-007,9.99999997e-007,9.99999997e-007), abs(r3.xyz));
  r3.xyz = log2(r3.xyz);
  r3.xyz = float3(0.400000006,0.400000006,0.400000006) * r3.xyz;
  r3.xyz = exp2(r3.xyz);
  r4.x = dot(UniformPixelVector_1.xy, r2.xy);
  r4.y = dot(UniformPixelVector_2.xy, r2.xy);
  r0.zw = float2(0.100000001,0.100000001) + r4.xy;
  r0.xy = r0.zw + r0.xy;
  r0.xyz = Texture2D_0.Sample(Texture2D_0_s, r0.xy).xyz;
  r0.xyz = max(float3(9.99999997e-007,9.99999997e-007,9.99999997e-007), abs(r0.xyz));
  r0.xyz = log2(r0.xyz);
  r0.xyz = float3(0.400000006,0.400000006,0.400000006) * r0.xyz;
  r0.xyz = exp2(r0.xyz);
  r0.xyz = r0.xyz * r3.xyz;
  r0.xyz = r0.xyz * float3(5,3,2) + UniformPixelVector_7.xyz;
  r2.xyz = SpotPositionAndInverseRadius.www * r1.xyz;
  r0.w = dot(r2.xyz, r2.xyz);
  r0.w = 1 + -r0.w;
  r0.w = max(0, r0.w);
  r0.w = log2(r0.w);
  r0.w = SpotColorAndFalloffExponent.w * r0.w;
  r0.w = exp2(r0.w);
  r2.xyzw = LightAttenuationTexture.Sample(LightAttenuationTexture_s, v0.xy).xyzw;
#if BIOSHOCK_INFINITE_UPGRADE_ALL_TEXTURE_FORMATS
  r2.xyzw = saturate(r2.xyzw); // Luma!
  r2.xyz = gamma_sRGB_to_linear(r2.xyz, GCT_NONE);
#endif
  r1.w = dot(r2.xyzw, LightAttenuationMask.xyzw);
  r0.w = r1.w * r0.w;
  r1.w = dot(r1.xyz, r1.xyz);
  r1.w = rsqrt(r1.w);
  r1.xyz = r1.xyz * r1.www;
  r1.w = dot(r1.xyz, SpotDirectionAndAngles.xyz);
  r1.w = saturate(-SpotDirectionAndAngles.w + r1.w);
  r1.w = r1.w * r1.w;
  r0.w = r1.w * r0.w;
  r2.xyz = SpotColorAndFalloffExponent.xyz * r0.www;
  r0.xyz = r2.xyz * r0.xyz;
  r2.xyzw = MaterialBufferTexture.Sample(MaterialBufferTexture_s, v0.xy).xyzw;
  r2.xyz = r2.xyz * float3(2,2,2) + float3(-1,-1,-1);
  r0.w = r2.w * r2.w;
  r0.w = r0.w * 512 + 3;
  r1.w = dot(r2.xyz, r2.xyz);
  r1.w = rsqrt(r1.w);
  r2.xyz = r2.xyz * r1.www;
  r1.w = dot(r1.xyz, r2.xyz);
  r2.w = saturate(r1.w);
  r1.w = r1.w + r1.w;
  r1.xyz = r1.www * r2.xyz + -r1.xyz;
  r0.xyz = r2.www * r0.xyz;
  o0.xyz = r0.xyz;
  o0.w = 1;
  r1.w = dot(v1.xyz, v1.xyz);
  r1.w = rsqrt(r1.w);
  r2.xyz = v1.xyz * r1.www;
  r1.x = saturate(dot(r1.xyz, -r2.xyz));
  r1.x = log2(r1.x);
  r0.w = r1.x * r0.w;
  r0.w = exp2(r0.w);
  o1.xyz = r0.xyz * r0.www;
  o1.w = 1;

#if BIOSHOCK_INFINITE_UPGRADE_ALL_TEXTURE_FORMATS && 0 // Disabled as it doesn't seem to be needed (also the original engine likely supports FP16 targets with negative values here, not just R11G11B10_FLOAT)
  // Luma: prevent negative values on float render targets
  o1.xyz = max(o1.xyz, 0.0);
  o0.xyz = max(o0.xyz, 0.0);
#endif
}