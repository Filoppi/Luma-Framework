#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float ColorSelect : packoffset(c0);
  float EnablePreMultipliedAlphaCorrection : packoffset(c0.y);
  float Brightness : packoffset(c0.z);
}

SamplerState TextureSampler_s : register(s0);
Texture2D<float4> Tex0 : register(t0);

void main(
  float4 v0 : SV_POSITION0,
  float2 v1 : TEXCOORD0,
  float4 v2 : COLOR0,
  float4 v3 : COLOR1,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1;
  r0.xyzw = Tex0.Sample(TextureSampler_s, v1.xy).xyzw;
  r1.x = max(EnablePreMultipliedAlphaCorrection, r0.w);
  r0.xyz = r0.xyz / r1.x;
  r1.xyzw = r0.w + -r0.xyzw;
  r0.xyzw = ColorSelect * r1.xyzw + r0.xyzw;
  r0.xyzw = r0.xyzw * v2.xyzw + v3.xyzw;
#if ENABLE_LUMA // Luma: shift the brightness to act as gamma, and remove the saturate
  o0.xyz = pow(abs(r0.xyz), 1.0 - (Brightness * 1.0)) * Sign_Fast(r0.xyz);
#else
  o0.xyz = saturate(Brightness + r0.xyz);
#endif
  o0.w = r0.w;
}