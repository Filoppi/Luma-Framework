#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float4 LightAttenuationMask : packoffset(c0);
  float4 SpotPositionAndInverseRadius : packoffset(c1);
  float4 SpotColorAndFalloffExponent : packoffset(c2);
  float4 SpotDirectionAndAngles : packoffset(c3);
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
Texture2D<float4> MaterialBufferTexture : register(t0);
Texture2D<float4> SceneDepthTexture : register(t1);
Texture2D<float4> LightAttenuationTexture : register(t2);

void main(
  float4 v0 : TEXCOORD0,
  float3 v1 : TEXCOORD1,
  out float4 o0 : SV_Target0,
  out float4 o1 : SV_Target1)
{
  float4 r0,r1,r2;
  r0.x = SceneDepthTexture.SampleLevel(SceneDepthTexture_s, v0.xy, 0).x;
  r0.x = min(0.999000013, r0.x);
  r0.x = r0.x * MinZ_MaxZRatio.z + -MinZ_MaxZRatio.w;
  r0.x = 1 / r0.x;
  r0.xyz = -v1.xyz * r0.xxx + SpotPositionAndInverseRadius.xyz;
  r1.xyz = SpotPositionAndInverseRadius.www * r0.xyz;
  r0.w = dot(r1.xyz, r1.xyz);
  r0.w = 1 + -r0.w;
  r0.w = max(0, r0.w);
  r0.w = log2(r0.w);
  r0.w = SpotColorAndFalloffExponent.w * r0.w;
  r0.w = exp2(r0.w);
  r1.xyzw = LightAttenuationTexture.Sample(LightAttenuationTexture_s, v0.xy).xyzw;
#if BIOSHOCK_INFINITE_UPGRADE_ALL_TEXTURE_FORMATS
  r1.xyzw = saturate(r1.xyzw); // Luma!
  r1.xyz = gamma_sRGB_to_linear(r1.xyz, GCT_NONE);
#endif
  r1.x = dot(r1.xyzw, LightAttenuationMask.xyzw);
  r0.w = r1.x * r0.w;
  r1.x = dot(r0.xyz, r0.xyz);
  r1.x = rsqrt(r1.x);
  r0.xyz = r1.xxx * r0.xyz;
  r1.x = dot(r0.xyz, SpotDirectionAndAngles.xyz);
  r1.x = saturate(-SpotDirectionAndAngles.w + r1.x);
  r1.x = r1.x * r1.x;
  r0.w = r1.x * r0.w;
  r1.xyz = SpotColorAndFalloffExponent.xyz * r0.www;
  r2.xyzw = MaterialBufferTexture.Sample(MaterialBufferTexture_s, v0.xy).xyzw;
  r2.xyz = r2.xyz * float3(2,2,2) + float3(-1,-1,-1);
  r0.w = r2.w * r2.w;
  r0.w = r0.w * 512 + 3;
  r1.w = dot(r2.xyz, r2.xyz);
  r1.w = rsqrt(r1.w);
  r2.xyz = r2.xyz * r1.www;
  r1.w = dot(r0.xyz, r2.xyz);
  r2.w = saturate(r1.w);
  r1.w = r1.w + r1.w;
  r0.xyz = r1.www * r2.xyz + -r0.xyz;
  r1.xyz = r2.www * r1.xyz;
  o0.xyz = r1.xyz;
  o0.w = 1;
  r1.w = dot(v1.xyz, v1.xyz);
  r1.w = rsqrt(r1.w);
  r2.xyz = v1.xyz * r1.www;
  r0.x = saturate(dot(r0.xyz, -r2.xyz));
  r0.x = log2(r0.x);
  r0.x = r0.w * r0.x;
  r0.x = exp2(r0.x);
  o1.xyz = r1.xyz * r0.xxx;
  o1.w = 1;

#if BIOSHOCK_INFINITE_UPGRADE_ALL_TEXTURE_FORMATS && 0 // Disabled as it doesn't seem to be needed (also the original engine likely supports FP16 targets with negative values here, not just R11G11B10_FLOAT)
  // Luma: prevent negative values on float render targets
  o1.xyz = max(o1.xyz, 0.0);
  o0.xyz = max(o0.xyz, 0.0);
#endif
}