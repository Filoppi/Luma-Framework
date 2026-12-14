#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float InverseGamma : packoffset(c0);
  float4 ConstantColor : packoffset(c1);
  float4 ColorScale : packoffset(c2);
  float4 ColorBias : packoffset(c3);
  float DFWidth : packoffset(c4);
  float DFShadowWidth : packoffset(c4.y);
  bool DFShadowEnable : packoffset(c4.z);
  float4 DFShadowColor : packoffset(c5);
  float4 DFShadowOffset : packoffset(c6);
  bool DFGlowEnable : packoffset(c7);
  float4 DFGlowColor : packoffset(c8);
  float4 DFGlowRadius : packoffset(c9);
}

SamplerState TextureImage_s : register(s0);
Texture2D<float4> TextureImage : register(t0);

void main(
  float4 v0 : COLOR0,
  float4 v1 : COLOR1,
  float2 v2 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  float4 r0;
  r0.xyzw = TextureImage.Sample(TextureImage_s, v2.xy).xyzw;
  r0.xyzw = -v0.xyzw + r0.xyzw;
  r0.xyzw = v1.z * r0.xyzw + v0.xyzw;
  r0.xyzw = r0.xyzw * ColorScale.xyzw + ColorBias.xyzw;
  o0.w = saturate(v1.w * r0.w); // Luma: added saturate to support FLOAT render targets
  o0.xyz = pow(abs(r0.xyz), InverseGamma) * Sign_Fast(r0.xyz); // Luma: removed saturate, min and mirrored pow
}