#define LUT_SIZE 256

#include "../Includes/Common.hlsl"
#include "../Includes/Reinhard.hlsl"
#include "../Includes/ColorGradingLUT.hlsl"

cbuffer M_Common_PSConstants_Framebuffer : register(b2)
{
  float2 mRenderTargetScale : packoffset(c0);
}

cbuffer BFX_CinemaFilters_PSConstants : register(b7)
{
  float4 mTintAmountBrightnessContrast : packoffset(c0);
  float4 mTintColor : packoffset(c1);
  float3 mBloomLuminanceThresholdAndSlope : packoffset(c2);
  float mBloomBandSrcWeight : packoffset(c2.w);
  float mBloomBandDstWeight : packoffset(c3);
  float4 mPoissonTaps[8] : packoffset(c4);
  float4 mGaussianData[25] : packoffset(c12);
  float2 mOOTexSize : packoffset(c37);
  float mCurveLookupLerpAmount : packoffset(c37.z);
  float4 mToViewScales : packoffset(c38);
  float mMirrorDistance : packoffset(c39);
  float mMirrorMaxMip : packoffset(c39.y);
  float4 mNoise : packoffset(c40);
  float4 mPosterize : packoffset(c41);
  float mAddExclusionMasks : packoffset(c42);
}

SamplerState backBufferTexture_sampler : register(s0); // Point
SamplerState bloomTexture_sampler : register(s1); // Linear
SamplerState colorCurveTexture_sampler : register(s2); // Linear
Texture2D<float4> backBufferTexture : register(t0);
Texture2D<float4> bloomTexture : register(t1);
Texture2D<float4> colorCurveTexture : register(t2);

#ifndef ENABLE_LUMA
#define ENABLE_LUMA 1
#endif // ENABLE_LUMA

#ifndef ENABLE_RAISED_BLACKS_REDUCTION
#define ENABLE_RAISED_BLACKS_REDUCTION 1
#endif // ENABLE_RAISED_BLACKS_REDUCTION

// Compress the scene highlights before adding bloom, to avoid segmentation around strong lights (which this game is full off)
#ifndef ENABLE_HIGHLIGHTS_SOFTENING
#define ENABLE_HIGHLIGHTS_SOFTENING 1
#endif // ENABLE_HIGHLIGHTS_SOFTENING

// HDR only: the game's shadows are very crushed (especially after the LUT), this boosts them (below mid gray) before bloom is added
#ifndef ENABLE_BLACKS_CRUSH_FIX
#define ENABLE_BLACKS_CRUSH_FIX 1
#endif // ENABLE_BLACKS_CRUSH_FIX

// Looks worse with this on
#ifndef ENABLE_LUT_EXTRAPOLATION
#define ENABLE_LUT_EXTRAPOLATION 0
#endif // ENABLE_LUT_EXTRAPOLATION

#ifndef ENABLE_COLOR_GRADING
#define ENABLE_COLOR_GRADING 1
#endif // ENABLE_COLOR_GRADING

void main(
  linear noperspective float4 v0 : SV_POSITION0,
  out float4 outColor : SV_TARGET0)
{
  float2 uv = mRenderTargetScale.xy * v0.xy;

  const bool vanilla = !ENABLE_LUMA || (ShouldForceSDR(uv, true) && LumaSettings.DisplayMode == 1);
  const float relativePeakWhite = LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits;
  const float shoulderStart = MidGray; // Higher looks more like clipping but is too harsh and hue distorted.
  const float highlightsHardness = 0.8; // Soften a bit to avoid highlights going too high

  float brightness = mTintAmountBrightnessContrast.y; // Brightness (defaults to 1.2, depends on user brightness)
  float gamma = mTintAmountBrightnessContrast.z; // Contast (defaults to 1.2, depends on user brightness) (this is gamma but with brightness it becomes contrast maybe)
#if ENABLE_BLACKS_CRUSH_FIX
  if (!vanilla)
    gamma /= 1.1; // 1.2 crushes shadow too much, halve it (it can also be customized from the menu but the effects are too big)
#endif

  float3 sceneColor = backBufferTexture.Sample(backBufferTexture_sampler, uv).rgb;
  float3 bloomColor = bloomTexture.Sample(bloomTexture_sampler, uv).rgb;
#if 1 // Luma: prevent NaNs. It seems like in vanilla there can be some in the scene and bloom.
  sceneColor.xyz = max(sceneColor.xyz, 0.0);
  bloomColor.xyz = max(bloomColor.xyz, 0.0);
#endif
  // Bloom and Scene were in approximate gamma space. The game did lighting in linear through UNORM_SRGB albedo textures, but encoded the output with gamma (2.0, sqrt) before writes, even if it used R16G16B16A16_FLOAT textures, making it a suboptimal encoding for that.
  sceneColor = sqr(sceneColor);
  bloomColor = sqr(bloomColor);

#if ENABLE_BLACKS_CRUSH_FIX
  // Boost the shadows with a toe curve (per channel): "x + strength * x * (1 - x / midGray)^2" below mid gray.
  // It keeps black at 0, multiplies near black values by "1 + strength", and fades out to the original value and slope at mid gray, so the curve is smooth there (and it's monotonic for strengths up to 3).
  if (!vanilla)
  {
    const float blackCrushFixStrength = 0.4; // How much near black shadows get boosted by (e.g. 0.75 is +75%, ~0.8 stops), fading out to no boost at mid gray
    sceneColor += blackCrushFixStrength * sceneColor * sqr(1.0 - saturate(sceneColor / MidGray));
  }
#endif // ENABLE_BLACKS_CRUSH_FIX

  if (!vanilla)
  {
#if ENABLE_HIGHLIGHTS_SOFTENING
    const float softeningStrength = 2.0; // ~0 is no compression, 1 maps 4x SDR white to 2.4x and 10x to 3.3x, 2 maps 4x to 2x and 10x to 2.5x
    const float softeningShoulderStart = 1.0;
    // "s + s * ln(1 + a * (x / s - 1)) / a" above the shoulder start "s": it starts with a slope of 1 (smooth with the uncompressed values below), and has no max
    const float3 compressedSceneColor = softeningShoulderStart + (softeningShoulderStart * log(1.0 + (softeningStrength * ((sceneColor / softeningShoulderStart) - 1.0))) / softeningStrength);
    sceneColor = (sceneColor > softeningShoulderStart) ? compressedSceneColor : sceneColor;
#endif // ENABLE_HIGHLIGHTS_SOFTENING
  }

  sceneColor += bloomColor;
  
#if _5ED15C55 // Permutation without tint and LUT, it uses a simple Reinhard tonemapper instead

  float3 gradedColor = sceneColor * brightness;
  gradedColor = pow(gradedColor, gamma);
  if (vanilla)
  {
    outColor.xyz = saturate(Reinhard::ReinhardSimple(gradedColor));
  }
  else
  {
    // Match vanilla exactly up to mid gray, then extend from its tangent to the HDR peak (identical to vanilla with a peak of 1)
    outColor.xyz = Reinhard::ReinhardExtendedFromTangent(gradedColor, relativePeakWhite, MidGray);
  }

#else // _2ED09EA8

  float sceneLuminance = GetLuminance(sceneColor); // Luma: fixed BT.601 luminance
  float sceneLuminanceCentered = (sceneLuminance * 2.0) - 1.0; // 0|0.5|1 to -1|0|+1 (note: 0.5 in linear is already mid highlights so this makes little sense technically)
  float3 tintedColor = lerp(mTintColor.xyz, sceneLuminance, min(1.0, abs(sceneLuminanceCentered))); // Tints midtones, leaves shadows and highlights untouched
  float3 gradedColor;
  gradedColor = lerp(sceneColor, tintedColor, mTintAmountBrightnessContrast.x);
  gradedColor *= brightness;
  gradedColor = pow(gradedColor, gamma);

  float3 gradedColorHDR = gradedColor;
#if !ENABLE_LUMA // Luma: fix SDR clamping
  gradedColor = min(1.0, gradedColor);
#endif
  gradedColor = sqrt(gradedColor); // Linear to approximate gamma

#if ENABLE_LUMA

  float4 lutEncodedInput;
  lutEncodedInput.rgb = gradedColor;
  if (!vanilla)
  {
    lutEncodedInput.rgb = (lutEncodedInput.rgb * (LUT_SIZE - 1.0) + 0.5) / float(LUT_SIZE);
    lutEncodedInput.w = 0.5; // Luma: best sample in the center (why not)
  }
  else
  {
    lutEncodedInput.rgb += 0.5 / float(LUT_SIZE);
    lutEncodedInput.w = 0.0;
  }

#if !ENABLE_LUT_EXTRAPOLATION || !ENABLE_COLOR_GRADING

  float3 gradedColorSDR = 0;
  if (!vanilla)
  {
    gradedColorSDR = Reinhard::ReinhardAdvanced(gradedColorHDR, shoulderStart, FLT_MAX, 1.0, highlightsHardness);
    gradedColorHDR = Reinhard::ReinhardAdvanced(gradedColorHDR, shoulderStart, FLT_MAX, relativePeakWhite, highlightsHardness);
    lutEncodedInput.rgb = (sqrt(gradedColorSDR) * (LUT_SIZE - 1.0) + 0.5) / float(LUT_SIZE); // Re-encode LUT input on the tonemapped input
  }

#if ENABLE_COLOR_GRADING
  gradedColor.x = colorCurveTexture.Sample(colorCurveTexture_sampler, lutEncodedInput.xw).x;
  gradedColor.y = colorCurveTexture.Sample(colorCurveTexture_sampler, lutEncodedInput.yw).y;
  gradedColor.z = colorCurveTexture.Sample(colorCurveTexture_sampler, lutEncodedInput.zw).z;
  gradedColor = sqr(gradedColor);
  if (!vanilla)
  {
    const float4 gradedBlack = colorCurveTexture.Load(int3(0, 0, 0));
#if ENABLE_RAISED_BLACKS_REDUCTION // Note: this is likely irrelevant as I don't think there's ever any raised blacks in the game
    const static float raisedBlacksCorrection = 0.5;
#else
    const static float raisedBlacksCorrection = 0.0;
#endif
    // Linear in/out
    gradedColor = RestorePostProcessFromBlack(gradedColorHDR, gradedColorSDR, gradedColor, sqr(gradedBlack.rgb), raisedBlacksCorrection);

    // Compress by max channel given we applied LUT after tonemapping.
    // Generally mathematically unnecessary unless the LUT outputted values beyond 1.
    gradedColor.xyz *= relativePeakWhite / max(max3(gradedColor.xyz), relativePeakWhite);
  }
#else
  gradedColor = vanilla ? saturate(gradedColorHDR) : gradedColorHDR;
#endif
  outColor.xyz = gradedColor;

#else // ENABLE_LUT_EXTRAPOLATION

  lutEncodedInput.rgb = gradedColor; // "Sample1DLUTWithExtrapolation" handles UV half offsets itself
  float3 lutMin = 0.0;
  float3 lutMax = 1.0;
  if (!vanilla)
  {
    Find1DLUTClippingEdges(colorCurveTexture, 256, 0.0375, 0, 0, 0, lutMin, lutMax); // TODO: move this to the vertex shader or something? It can be extremely slow per pixel, though for now we lowered the max search range so much that it doesn't matter!
#if DEVELOPMENT && 0 // Print purple when LUTs present clipping
    bool eq = false;
#if 0 // Disable the double checked testing, this is only needed to verify "Find1DLUTClippingEdges" is working properly!
    bool rEq = abs(colorCurveTexture.Load(int3(0, 0, 0)).r - colorCurveTexture.Load(int3(1, 0, 0)).r) <= 0.001;
    bool gEq = abs(colorCurveTexture.Load(int3(0, 1, 0)).g - colorCurveTexture.Load(int3(1, 1, 0)).g) <= 0.001;
    bool bEq = abs(colorCurveTexture.Load(int3(0, 2, 0)).b - colorCurveTexture.Load(int3(1, 2, 0)).b) <= 0.001;
    eq = rEq || gEq || bEq;
#endif
    if (any(lutMin != 0.0) || any(lutMax != 1.0) || eq)
    {
      outColor = float4(1, 0, 1, 1);
      return;
    }
#endif // DEVELOPMENT
  }
  // Compress the input to be 100% within the LUT clipping range. Some LUTs clipped inputs like 1 2 and 3 (out of 255) to 0 in this game. Possibly the same for highlights (but mirrored).
  // Note that this might expand the gamut, possibly in weird ways!
  lutEncodedInput.rgb = remap(lutEncodedInput.rgb, 0, 1, lutMin, lutMax);

  // Note: LUTs were already smoothed in the previous pass, but a 2nd smoothing won't hurt really
  gradedColor = Sample1DLUTWithExtrapolation(colorCurveTexture, colorCurveTexture_sampler, lutEncodedInput.rgb, 0, 0, 0, 0, 1, 2, 3, false, !vanilla, !vanilla).rgb;

  // Re-expand the LUT output from its clipping range, to the full range, preventing colors from clipping. This possibly generates a wider gamut too.
  gradedColor = remap(gradedColor, lutMin, lutMax, 0, 1);
  
  outColor.xyz = sqr_mirrored(gradedColor.xyz);

  // Just tonemap in Rec.709 even for HDR, it's whatever
  if (!vanilla)
  {
    outColor.xyz = Reinhard::ReinhardAdvanced(outColor.xyz, shoulderStart, FLT_MAX, relativePeakWhite, highlightsHardness);
  }

#endif // !ENABLE_LUT_EXTRAPOLATION
  
#elif ENABLE_COLOR_GRADING

  gradedColor.x = colorCurveTexture.Sample(colorCurveTexture_sampler, lutEncodedInput.xw).x;
  gradedColor.y = colorCurveTexture.Sample(colorCurveTexture_sampler, lutEncodedInput.yw).y;
  gradedColor.z = colorCurveTexture.Sample(colorCurveTexture_sampler, lutEncodedInput.zw).z;

  outColor.xyz = sqr(gradedColor.xyz); // From approximate gamma to linear. Output is UNORM_SRGB so it's ~linear.

#else

  outColor.xyz = sqr(gradedColor.xyz);

#endif // ENABLE_LUMA

#endif // _5ED15C55

  // Turn to gamma space to calculate luminance!
#if ENABLE_LUMA // Luma: fixed luminance being calculated in gamma space instead of being turned to gamma after
  outColor.w = pow(max(GetLuminance(outColor.xyz), 0.0), 1.0 / 2.2);
#else
  // Turn to gamma space to calculate luminance!
  outColor.w = GetLuminance(pow(outColor.xyz, 1.0 / 2.2)); // Luma: fixed BT.601 luminance
#endif

#if UI_DRAW_TYPE == 2 // Scale the scene for the UI brightness, the UI is then drawn on top at its native brightness, and the display composition scales everything by the UI paper white
  ColorGradingLUTTransferFunctionInOutCorrected(outColor.rgb, VANILLA_ENCODING_TYPE, GAMMA_CORRECTION_TYPE, true);
  outColor.rgb *= LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits;
  ColorGradingLUTTransferFunctionInOutCorrected(outColor.rgb, GAMMA_CORRECTION_TYPE, VANILLA_ENCODING_TYPE, true);
#endif

  outColor = ApplyFP16StoreRoundingCorrection(outColor);
}