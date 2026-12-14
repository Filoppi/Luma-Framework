#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float4 LightAttenuationMask : packoffset(c0);
  float3 LightDirection : packoffset(c1);
  float3 LightColor : packoffset(c2);
}

SamplerState MaterialBufferTexture_s : register(s0);
SamplerState LightAttenuationTexture_s : register(s1);
Texture2D<float4> MaterialBufferTexture : register(t0);
Texture2D<float4> LightAttenuationTexture : register(t1);

void main(
  float4 v0 : TEXCOORD0,
  float3 v1 : TEXCOORD1,
  out float4 o0 : SV_Target0,
  out float4 o1 : SV_Target1)
{
  float4 r0,r1,r2;
  r0.xyzw = LightAttenuationTexture.Sample(LightAttenuationTexture_s, v0.xy).xyzw;
#if BIOSHOCK_INFINITE_UPGRADE_ALL_TEXTURE_FORMATS
  r0.xyzw = saturate(r0.xyzw); // Luma!
  r0.xyz = gamma_sRGB_to_linear(r0.xyz, GCT_NONE);
#endif
  r0.x = dot(r0.xyzw, LightAttenuationMask.xyzw);
  r0.xyz = LightColor.xyz * r0.xxx;
  r1.xyzw = MaterialBufferTexture.Sample(MaterialBufferTexture_s, v0.xy).xyzw;
  r1.xyz = r1.xyz * float3(2,2,2) + float3(-1,-1,-1);
  r0.w = r1.w * r1.w;
  r0.w = r0.w * 512 + 3;
  r1.w = dot(r1.xyz, r1.xyz);
  r1.w = rsqrt(r1.w);
  r1.xyz = r1.xyz * r1.www;
  r1.w = dot(LightDirection.xyz, r1.xyz);
  r2.x = saturate(r1.w);
  r1.w = r1.w + r1.w;
  r1.xyz = r1.www * r1.xyz + -LightDirection.xyz;
  r0.xyz = r2.xxx * r0.xyz;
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