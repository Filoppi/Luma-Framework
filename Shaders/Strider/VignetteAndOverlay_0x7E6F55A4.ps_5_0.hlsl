#include "../Includes/Common.hlsl"
#include "../Includes/ColorGradingLUT.hlsl"

SamplerState texture0_sampler : register(s0);
SamplerState texture1_sampler : register(s1);
Texture2D<float4> texture0 : register(t0);
Texture2D<float4> texture1 : register(t1);

#ifndef ENABLE_VIGNETTE
#define ENABLE_VIGNETTE 1
#endif // ENABLE_VIGNETTE
#ifndef ENABLE_SCANLINES
#define ENABLE_SCANLINES 1
#endif // ENABLE_SCANLINES

void main(
  float4 v0 : TEXCOORD0,
  float4 v1 : COLOR0,
  float4 v2 : SV_POSITION0,
  out float4 o0 : SV_TARGET0)
{
  float4 r0,r1,r2;
  r0.xyzw = texture0.Sample(texture0_sampler, v0.xy).xyzw;
#if !ENABLE_SCANLINES
  r0 = 0;
#endif
  r1.xyzw = texture1.Sample(texture1_sampler, v0.zw).xyzw;
#if !ENABLE_VIGNETTE
  r1 = 0;
#endif
  r2.x = r1.w + r0.w;
  o0.w = -r0.w * r1.w + r2.x;
  r0.xyz = r0.xyz * r0.www;
  o0.xyz = r1.xyz * r1.www + r0.xyz;

#if UI_DRAW_TYPE == 2 // The tonemap pass scaled the scene for the UI brightness, this blends on the scene (pre-multiplied alpha) so scale it the same way
  // See the tonemap shader. This is pre-multiplied and blended on top of the scene, so it's approximate within the gamma correction range, but the overlay is mostly darkening and subtle.
  float3 overlayColor = o0.xyz;
  ColorGradingLUTTransferFunctionInOutCorrected(overlayColor, VANILLA_ENCODING_TYPE, GAMMA_CORRECTION_TYPE, true);
  overlayColor *= LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits;
  ColorGradingLUTTransferFunctionInOutCorrected(overlayColor, GAMMA_CORRECTION_TYPE, VANILLA_ENCODING_TYPE, true);
  o0.xyz = overlayColor;
#endif
}