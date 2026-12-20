#include "Includes/Common.hlsl"
#include "../Includes/ColorGradingLUT.hlsl"
#include "../Includes/Reinhard.hlsl"

cbuffer BlurProcess : register(b0)
{
  float4 ColorizeColor : packoffset(c0);
  float4 QuadParams : packoffset(c1);
  float4 UVOffsets[9] : packoffset(c2);
  float BilateralDepthTreshold : packoffset(c11);
  float TextureAlpha : packoffset(c11.y);
}

SamplerState BlurProcess__DiffuseSampler__SampObj___s : register(s0);
Texture2D<float4> BlurProcess__DiffuseSampler__TexObj__ : register(t0);

void main(
  linear centroid float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  // The average of these is ~1/8
  const float4 coeffs[] = { { 0.068493, 0, 0, 0},
                              { 0.089041, 0, 0, 0},
                              { 0.123288, 0, 0, 0},
                              { 0.143836, 0, 0, 0},
                              { 0.150685, 0, 0, 0},
                              { 0.143836, 0, 0, 0},
                              { 0.123288, 0, 0, 0},
                              { 0.089041, 0, 0, 0},
                              { 0.068493, 0, 0, 0} };

  float4 blurredColor = 0.0;
  int i = 0;
  // This is scaled correctly for UW!
  while (true) {
    if (i.x >= 9) break; // 8 samples
    float2 uv = v0.xy * UVOffsets[i].zw + UVOffsets[i].xy;
    float4 sceneColor = BlurProcess__DiffuseSampler__TexObj__.Sample(BlurProcess__DiffuseSampler__SampObj___s, uv).xyzw;
    // Tonemap to SDR before blurring (unless we already had), in every iteration, otherwise post blurring could end up below below 1, but still overly bright for the vanilla UI visibility design
    // We do it by luminance otherwise hues behind the UI would shift too much
    if (LumaSettings.DisplayMode == 1 || ImproveSDRTonemapping)
    {
      sceneColor.rgb = RestoreLuminance(sceneColor.rgb, Reinhard::ReinhardAdvanced(GetLuminance(sceneColor.rgb), MidGray, FLT_MAX, 1.0).x, true);
    }
    blurredColor += sceneColor.rgba * coeffs[i].x;
    i++;
  }
  o0.rgba = blurredColor;
  
#if UI_DRAW_TYPE == 2
	ColorGradingLUTTransferFunctionInOutCorrected(o0.rgb, VANILLA_ENCODING_TYPE, GAMMA_CORRECTION_TYPE, true);
  o0.rgb *= LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits;
	ColorGradingLUTTransferFunctionInOutCorrected(o0.rgb, GAMMA_CORRECTION_TYPE, VANILLA_ENCODING_TYPE, true);
#endif
  
  // This was to a "B8G8R8A8_UNORM_SRGB" and read as "B8G8R8A8_UNORM" given that the UI phase samples back the scene in linear.
  // We pre-apply the conversion here for FLOAT render targets.
#if HDR_ENABLED
  o0.rgb = linear_to_sRGB_gamma(o0.rgb, GCT_MIRROR);

  o0.rgb = ApplyFP16StoreRoundingCorrection(o0.rgb);
#endif
}