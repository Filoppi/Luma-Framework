#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float ColorSelect : packoffset(c0);
  float EnablePreMultipliedAlphaCorrection : packoffset(c0.y);
  float Brightness : packoffset(c0.z);
}

void main(
  float4 v0 : SV_POSITION0,
  float4 v1 : COLOR0,
  out float4 o0 : SV_Target0)
{
#if ENABLE_LUMA // Luma: shift the brightness to act as gamma, and remove the saturate
  o0.xyz = pow(abs(v1.xyz), 1.0 - (Brightness * 1.0)) * Sign_Fast(v1.xyz);
#else
  o0.xyz = saturate(Brightness + v1.xyz);
#endif
  o0.w = v1.w;
}