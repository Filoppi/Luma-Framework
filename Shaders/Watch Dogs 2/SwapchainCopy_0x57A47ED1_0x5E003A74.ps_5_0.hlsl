#include "Includes/Common.hlsl"
#include "../Includes/ColorGradingLUT.hlsl"
#include "../Includes/Reinhard.hlsl"
#include "../Includes/Oklab.hlsl"
#include "Includes/HillACES.hlsl"

cbuffer PostFxSimple : register(b0)
{
  float4 Color : packoffset(c0);
  float4 QuadParams : packoffset(c1);
  float4 UVScaleOffset : packoffset(c2);
  float3 GammaBrightnessContrastParams : packoffset(c3);
  float2 Tiling : packoffset(c4);
}

// Names from 0x57A47ED1
SamplerState PostFxSimple__TextureSampler__SampObj___s : register(s0); // "PostFxSimple__FilteredTextureSampler__SampObj___s" with 0x5E003A74
Texture2D<float4> PostFxSimple__TextureSampler__TexObj__ : register(t0); // "PostFxSimple__FilteredTextureSampler__TexObj__" with 0x5E003A74

// This is always called after rendering and post process, while copying the output on the swapchain, before UI starts drawing on it.
// It originally read and wrote on UNORM_SRGB views, so linear in and out. The UI after this will instead write in gamma space.
// Given that Luma upgrades RTs formats to FLOAT, we don't have SRGB for them, we turn the image to gamma space here, so the UI blends in in the same space. See "POST_PROCESS_SPACE_TYPE_HASH".
// Note: this does upscaling too from the rendering resolution.
void main(
  linear centroid float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  o0.rgba = PostFxSimple__TextureSampler__TexObj__.Sample(PostFxSimple__TextureSampler__SampObj___s, v0.xy).xyzw;
  o0.rgb = pow(abs(o0.rgb), GammaBrightnessContrastParams.x) * sign(o0.rgb); // Luma: fixed negative values support
  o0.rgb = o0.rgb * GammaBrightnessContrastParams.y + GammaBrightnessContrastParams.z; // These are best left at neutral default (1 and 0)

  // Luma: display mapping. Do it here because it's the "final" shader before UI, after AA etc.
  const float peakWhite = LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits;
#if 1
  // Per channel in AP1 (the space the game's tonemapper worked in), from mid gray (the tonemapper and the color grading LUT leave the highlights untonemapped beyond it),
  // then gamut mapped (in Oklab) to the output gamut, as the AP1 colors can be beyond it, and the conversion can push channels beyond the peak.
  if (LumaSettings.DisplayMode == 1 || ImproveSDRTonemapping)
  {
    float3 colorAP1 = BT709_To_AP1(o0.rgb);
#if ACES_BLUE_CORRECTION
    // Per channel compression in AP1 skews blues for the same reason the ACES curve does (see "ACESFittedAP1()"), so do the same blue correction around it.
    // There's no need to fade it out in the shadows here, as it's an exact round trip below mid gray, where Reinhard leaves the channels untouched.
    const float blueCorrection = 0.6; // Unreal's default
    const float2 blueCorrectionRG = lerp(1.0, float2(0.9386393778, 0.8307941329), blueCorrection);
    colorAP1.rg = lerp(colorAP1.bb, colorAP1.rg, blueCorrectionRG);
#endif
    float softenHighlights = LumaSettings.DisplayMode == 1 ? 0.667 : 1.0; // They are too harsh in HDR otherwise
    colorAP1 = Reinhard::ReinhardAdvanced(colorAP1, MidGray, FLT_MAX, peakWhite, softenHighlights);
#if ACES_BLUE_CORRECTION
    colorAP1.rg = lerp(colorAP1.bb, colorAP1.rg, 1.0 / blueCorrectionRG);
#endif
    // Highlights that are still beyond the peak are darkened before being desaturated.
    // BT.2020 is nearly as wide as AP1, so few colors go beyond it and smoothing would mostly desaturate colors within it, while in SDR it rounds the chroma limit (no kinks in gradients reaching it).
    if (LumaSettings.DisplayMode == 1)
      o0.rgb = BT2020_To_BT709(Oklab::gamut_map(AP1_To_BT2020(colorAP1), Oklab::gamut_bt2020, peakWhite, 0.0, 1.0));
    else
      o0.rgb = Oklab::gamut_map(AP1_To_BT709(colorAP1), Oklab::gamut_bt709, peakWhite, 0.05, 1.0);
  }
#else
  // Per channel in BT.2020, from mid gray (the tonemapper and the color grading LUT leave the highlights untonemapped beyond it).
  if (LumaSettings.DisplayMode == 1) // TODO: should we do it in BT.2020??? Blue->Purple? Fixed above...!
  {
    o0.rgb = BT2020_To_BT709(Reinhard::ReinhardAdvanced(BT709_To_BT2020(o0.rgb), MidGray, FLT_MAX, peakWhite));
  }
  else if (ImproveSDRTonemapping)
  {
    o0.rgb = Reinhard::ReinhardAdvanced(o0.rgb, MidGray, FLT_MAX, peakWhite);
  }
  // TODO: gamut mapping back to BT.2020 and sRGB from AP1?
#endif

#if UI_DRAW_TYPE == 2
	ColorGradingLUTTransferFunctionInOutCorrected(o0.rgb, VANILLA_ENCODING_TYPE, GAMMA_CORRECTION_TYPE, true);
  o0.rgb *= LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits;
	ColorGradingLUTTransferFunctionInOutCorrected(o0.rgb, GAMMA_CORRECTION_TYPE, VANILLA_ENCODING_TYPE, true);
#endif
  
#if HDR_ENABLED
  o0.rgb = linear_to_sRGB_gamma(o0.rgb, GCT_MIRROR);

  o0.rgb = ApplyFP16StoreRoundingCorrection(o0.rgb);
#endif
}