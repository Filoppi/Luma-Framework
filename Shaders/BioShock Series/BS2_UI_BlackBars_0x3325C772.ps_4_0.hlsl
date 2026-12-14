#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float ColorSelect : packoffset(c0);
  float EnablePreMultipliedAlphaCorrection : packoffset(c1);
  float Brightness : packoffset(c2);
}

void main(
  float4 v0 : SV_Position0,
  float4 v1 : COLOR0,
  out float4 o0 : SV_Target0)
{
#if DISABLE_BLACK_BARS
  // Check is the color black.
  // Alpha blending is used.
  //
  // Besides black bars this renders some elenments on the map,
  // including black elemets. But it may not be a significant issue (eg. black outline to red arrow).
  // TODO: this doesn't work on top/bottom black bars during cutscenes.
  if (length(v1.xyz) <= 1e-6)
  {
    o0 = 0.0;
    return;
  }
#endif
#if ENABLE_LUMA
  o0.xyz = pow(abs(v1.xyz), 1.0 - Brightness) * Sign_Fast(v1.xyz);
#else
  o0.xyz = saturate(v1.xyz + Brightness);
#endif
  o0.w = v1.w;
}