#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float4 TextureComponentReplicate : packoffset(c0);
  float4 TextureComponentReplicateAlpha : packoffset(c1);
  float Gamma : packoffset(c2);
  float ClipRef : packoffset(c2.y);
  float SmoothWidth : packoffset(c2.z);
  bool EnableShadow : packoffset(c2.w);
  float2 ShadowDirection : packoffset(c3);
  float4 ShadowColor : packoffset(c4);
  float ShadowSmoothWidth : packoffset(c5);
  bool EnableGlow : packoffset(c5.y);
  float4 GlowColor : packoffset(c6);
  float2 GlowOuterRadius : packoffset(c7);
  float2 GlowInnerRadius : packoffset(c7.z);
}

SamplerState _Texture_s : register(s0);
Texture2D<float4> _Texture : register(t0);

void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : TEXCOORD1,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1;
  r0.x = dot(TextureComponentReplicate.xyzw, TextureComponentReplicate.xyzw);
  r0.x = (r0.x != 0.0);
  r1.xyzw = _Texture.Sample(_Texture_s, v0.xy).xyzw;
  r0.y = dot(r1.xyzw, TextureComponentReplicate.xyzw);
  r0.xyzw = r0.xxxx ? r0.yyyy : r1.xyzw;
  r0.w = dot(r0.xyzw, TextureComponentReplicateAlpha.xyzw);
  r0.xyzw = v1.xyzw * r0.xyzw;
  r1.xyz = pow(abs(r0.xyz), Gamma) * Sign_Fast(r0.xyz); // Luma: removed saturate, min and mirrored pow
  o0.xyz = (Gamma != 1.0) ? r1.xyz : r0.xyz; // Pointless
  o0.w = saturate(r0.w); // Luma: added saturate to support FLOAT render targets
}