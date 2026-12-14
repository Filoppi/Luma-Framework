#include "Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  float Brightness : packoffset(c0);
}

SamplerState TextureSampler_s : register(s0);
Texture2D<float4> Tex0 : register(t0);

void main(
  float4 v0 : SV_Position0,
  float2 v1 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  float4 r0;
  r0.xyzw = Tex0.Sample(TextureSampler_s, v1.xy).xyzw;
#if ENABLE_LUMA // Luma: removed saturate!
  o0.xyz = pow(abs(r0.xyz), 1.0 - Brightness) * Sign_Fast(r0.xyz);
#else
  o0.xyz = saturate(r0.xyz + Brightness);
#endif
  o0.w = r0.w;

#if UI_DRAW_TYPE == 2 // Luma: Use game paper white for videos drawn during the UI pass.
  o0.rgb *= pow(LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits, 1.0 / DefaultGamma);
#endif
}