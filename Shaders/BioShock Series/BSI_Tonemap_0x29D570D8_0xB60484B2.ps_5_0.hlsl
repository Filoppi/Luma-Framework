#define LUT_SIZE 16.0

#define GCT_DEFAULT GCT_MIRROR

#include "Includes/Common.hlsl"
#include "../Includes/ColorGradingLUT.hlsl"
// The asymptotic shoulder intentionally rounds FLT_MAX minus mid gray to FLT_MAX.
#pragma warning(disable : 4122) // TODO: fix
#include "../Includes/Reinhard.hlsl"
#include "Includes/Tonemap.hlsl"
#include "../Includes/Spectre.hlsl"

// The permutation without a grading LUT uses a different tonemapper (exponential, in linear space, without the exposure adjustment),
// and directly does the same grading math the LUT builder would have baked into the LUT, in linear space instead of gamma space.
// This is probably never used in BSI.
#if _B60484B2
#define HAS_GRADING_LUT 0
#else
#define HAS_GRADING_LUT 1
#endif

cbuffer _Globals : register(b0)
{
  float4 SceneShadowsAndDesaturation : packoffset(c0);
  float4 SceneInverseHighLights : packoffset(c1);
  float4 SceneMidTones : packoffset(c2);
  float4 SceneScaledLuminanceWeights : packoffset(c3);
  float4 GammaColorScaleAndInverse : packoffset(c4);
  float4 GammaOverlayColor : packoffset(c5);
  float4 RenderTargetExtent : packoffset(c6);
  float2 DownsampledDepthScale : packoffset(c7);
  float4 ImageAdjustment : packoffset(c8);
}

SamplerState SceneColorTexture_s : register(s0);
SamplerState DOFAndMotionBlurImage_s : register(s1);
SamplerState DOFAndMotionBlurInfoImage_s : register(s2);
SamplerState BloomOnlyImage_s : register(s3);
SamplerState LightShaftTexture_s : register(s4);
#if HAS_GRADING_LUT
SamplerState ColorGradingLUT_s : register(s5);
#endif
Texture2D<float4> SceneColorTexture : register(t0);
Texture2D<float4> DOFAndMotionBlurImage : register(t1);
Texture2D<float4> DOFAndMotionBlurInfoImage : register(t2);
Texture2D<float4> BloomOnlyImage : register(t3);
Texture2D<float4> LightShaftTexture : register(t4); // Luma: Linear RGB with a 4x scale on read. Alpha attenuates the scene. This was UNORM 16bpc but luma might upgrade it.
#if HAS_GRADING_LUT
Texture2D<float4> ColorGradingLUT : register(t5);
#endif

#ifndef ENABLE_POST_PROCESS
#define ENABLE_POST_PROCESS 1
#endif

static const float StockShoulderOffset = 0.187;
static const float StockShoulderScale = 1.035;
static const float GradingGamma = 2.2;
static const float StockExponentialScale = 1.7; // The permutation without LUT tonemaps with "1 - 2^(-1.7 * x)"

// The tonemapper of the permutation without LUT, the output is linear
float3 TonemapExponential(float3 color)
{
  return 1.0 - exp2(-StockExponentialScale * color);
}

// The grading of the permutation without LUT, the same math the LUT builder bakes (but in linear space). Vanilla clamped the output too.
// Works on HDR sources too.
float3 ApplyGrading(float3 color, bool clampOutput = true, bool fixMin = false)
{
  if (fixMin)
  {
    color = max(color - SceneShadowsAndDesaturation.xyz, min(color, 0.0)) * SceneInverseHighLights.xyz;
    // This was a pow "contrast" curve that could darker or brighten, however beyond 1 the effect direction is inverted. This was never meant to be run on HDR colors (beyond 1), so temporarily normalize by max channel.
    float colorMax = max(max3(abs(color)), 1.0);
    color = pow(abs(color) / colorMax, SceneMidTones.xyz) * colorMax * Sign_Fast(color);
  }
  else
  {
    color = saturate(color - SceneShadowsAndDesaturation.xyz) * SceneInverseHighLights.xyz;
    color = pow(max(color, fixMin ? 0.0 : 9.99999994e-009), SceneMidTones.xyz);
  }
  color = color * SceneShadowsAndDesaturation.w + dot(color, SceneScaledLuminanceWeights.xyz);
  // Desaturation could have caused negative values or anyway invalid luminances
  if (fixMin)
  {
    color = CorrectOutOfRangeColor(color, true, false);
  }

  color *= GammaColorScaleAndInverse.xyz;
  if (clampOutput)
    return saturate(color + GammaOverlayColor.xyz);
  return max(color + GammaOverlayColor.xyz, min(color, 0.0)); // Luma: don't expand the gamut
}

#if ENABLE_HDR_BOOST // Doesn't match vanilla math wise, but feels more like it, due to vanilla being very over exposed and clipped
static const float ShoulderStart = MidGray;
#else // Matches vanilla up to highlights much more closely
static const float ShoulderStart = 0.5;
#endif

// Continue the stock shoulder along its linear-light tangent at the shoulder start, then roll off to the display peak.
// Below the shoulder start (linear output) the stock curve is kept as it is.
float3 ExtendShoulderHDR(float3 color, float3 shoulder, float relativePeak)
{
  const float shoulderStart = ShoulderStart;
  const float encodedShoulderStart = pow(shoulderStart, 1.0 / GradingGamma);
  const float inputPivot = StockShoulderOffset * encodedShoulderStart / (StockShoulderScale - encodedShoulderStart);
  const float slope = shoulderStart * GradingGamma * StockShoulderOffset / (inputPivot * (inputPivot + StockShoulderOffset));
  const float3 tangent = shoulderStart + (color - inputPivot) * slope;
  const float highlightsSoftening = (LumaSettings.DisplayMode == 1) ? 1.0 : 0.0; // Retain more clipped look in SDR
  const float3 hdr = Reinhard::ReinhardAdvanced(tangent, shoulderStart, FLT_MAX, relativePeak, rcp(1.0 + highlightsSoftening));
  return lerp(shoulder, hdr, step(inputPivot, color));
}

// The same for the exponential tonemapper of the permutation without LUT, which is already in linear space
float3 ExtendExponentialShoulderHDR(float3 color, float3 shoulder, float relativePeak)
{
  const float shoulderStart = ShoulderStart;
  const float inputPivot = -log2(1.0 - shoulderStart) / StockExponentialScale;
  // Derivative of "1 - 2^(-k * x)" at the pivot
  const float slope = StockExponentialScale * log(2.0) * (1.0 - shoulderStart);
  const float3 tangent = shoulderStart + (color - inputPivot) * slope;
  const float highlightsSoftening = 1.0;
  const float3 hdr = Reinhard::ReinhardAdvanced(tangent, shoulderStart, FLT_MAX, relativePeak, rcp(1.0 + highlightsSoftening));
  return lerp(shoulder, hdr, step(inputPivot, color));
}

// How much to lower the black floor raised by grading, when re-applying it on HDR (0 to 1, 0 matches vanilla)
static const float GradingRaisedBlacksReduction =
#if ENABLE_LUMA
  0.5;
#else
  0.0;
#endif

// The SDR copy of the HDR color that grading is applied on: the HDR color scaled down by its max channel (keeping its hue) to fit in the SDR range.
// Below the shoulder start nothing is scaled, and the HDR color matches the vanilla SDR one there, so grading stays identical to vanilla.
// This looks better than grading the vanilla SDR color: the vanilla tonemapper compresses each channel on its own, so its highlights have a different hue from the HDR ones,
// and re-applying grading from one onto the other kept the HDR tonemapper's hue on highlights, ignoring how grading treats bright colors (e.g. bright skies fading into a tinted white).
// With a copy proportional to the HDR color, highlights follow the hues grading gives to bright colors (as vanilla showed them), only stretched over the HDR range,
// and the result is about 3 times closer to an ideal HDR version of the same grading.
float3 GetGradingSDRCopy(float3 hdrColor, float relativePeak)
{
  const float colorMax = max(max3(hdrColor), ShoulderStart);
  const float ratio = Reinhard::ReinhardAdvanced(colorMax, ShoulderStart, relativePeak, 1.0, 2.0).x / colorMax; // Note: this only works because we tonemap in BT.709 (and not in BT.2020) for HDR too.
  return saturate(CorrectOutOfRangeColor(hdrColor * ratio, true, false)); // Desaturate negative channels back into the gamut
}

// Grading for the permutation without LUT, in linear space.
// "sdr" is the vanilla tonemapper output for the same color, "color" the HDR one.
float3 ApplyExtendedGrading(float3 hdrColor, float relativePeak)
{
  float3 graded = ApplyGrading(hdrColor, false, true); // This can be directly applied to HDR

  const float3 black = ApplyGrading(0.0, false, true);
  const float3 offset = min(max(black, 0.0), max(graded, 0.0));
  graded = RemapColorOffsetAsContrast(graded - offset, offset, GradingRaisedBlacksReduction, MidGray, false, true);

  return graded;
}

#if HAS_GRADING_LUT
float3 ApplyExtendedGradingLUT(float3 hdrColor, float relativePeak)
{
  // UE3 packs the blue slices horizontally, so the atlas height is the cube size.
  uint lutWidth, lutSize;
  ColorGradingLUT.GetDimensions(lutWidth, lutSize);

  // Grade an SDR copy of the HDR color, then re-apply the LUT's change on the HDR color in linear space, per channel from the LUT's black output.
  const float3 sdr = GetGradingSDRCopy(hdrColor, relativePeak);
  float3 encodedSDR = linear_to_gamma(sdr, GCT_NONE, GradingGamma);

  const float3 encodedGradedSDR = SampleLUT(ColorGradingLUT, ColorGradingLUT_s, encodedSDR, lutSize, true).rgb;
  const float3 black = ColorGradingLUT.Load(int3(0, 0, 0)).rgb;
#if 0 // Not needed until proven otherwise
  const float3 gray = SampleLUT(ColorGradingLUT, ColorGradingLUT_s, 0.5, lutSize, true).rgb;
  const float3 white = ColorGradingLUT.Load(int3(lutWidth - 1, lutSize - 1, 0)).rgb;
  // Inverted or flattened LUTs can't be extrapolated (e.g. a bright color would map to a negative one)
  if (any(white <= gray) || any(gray <= black))
    return encodedGradedSDR;
#endif
  const float3 gradedSDR = gamma_to_linear(encodedGradedSDR, GCT_MIRROR, GradingGamma); // Mirror these too in case the LUT contained HDR colors due to our upgrade
  const float3 gradedBlack = gamma_to_linear(black, GCT_MIRROR, GradingGamma);

  const float3 gradedHDR = RestorePostProcessFromBlack(hdrColor, sdr, gradedSDR, gradedBlack, GradingRaisedBlacksReduction, 1.0 / 100.0, false, Rec709_Luminance);
  return gradedHDR;
}

float4 SampleVanillaLUT(float3 color)
{
  // Match the original 16x atlas sampling, including its baked FXAA luma.
  // Luma: Keep both blue slices in bounds without biasing the slice boundaries (og was slightly wrong).
  const float blue = color.b * (LUT_SIZE - 1.0);
  const float slice = min(floor(blue), LUT_SIZE - 2.0);
  const float2 atlasSize = float2(LUT_SIZE * LUT_SIZE, LUT_SIZE);
  const float2 uv = (color.rg * (LUT_SIZE - 1.0) + float2(slice * LUT_SIZE, 0.0) + 0.5) / atlasSize;
  const float4 lower = ColorGradingLUT.Sample(ColorGradingLUT_s, uv);
  const float4 upper = ColorGradingLUT.Sample(ColorGradingLUT_s, uv + float2(1.0 / LUT_SIZE, 0.0));
  return lerp(lower, upper, blue - slice);
}
#endif // HAS_GRADING_LUT

void main(
  float4 v0 : TEXCOORD0,
  float2 v1 : TEXCOORD1,
  out float4 outColor : SV_Target0)
{
  float3 sceneColor = SceneColorTexture.Sample(SceneColorTexture_s, v0.zw).xyz;
  float3 bloomedSceneColor = BloomOnlyImage.Sample(BloomOnlyImage_s, v1.xy).xyz;
  float3 blurredSceneColor = DOFAndMotionBlurImage.Sample(DOFAndMotionBlurImage_s, v1.xy).xyz;
  float blurStrength = DOFAndMotionBlurInfoImage.Sample(DOFAndMotionBlurInfoImage_s, v1.xy).z;
  float4 lightShaftsColor = LightShaftTexture.Sample(LightShaftTexture_s, v0.zw).xyzw;

  const bool useVanillaSDR = TONEMAP_TYPE == 0 || (LumaSettings.DisplayMode == 1 && ShouldForceSDR(v0.zw));
  const float relativePeak = max(LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits, 1.0); // Below 1, the shader's math breaks, so we clamp it
#if HAS_GRADING_LUT
  const float userGamma = 1.0;
  const float userGammaRelativePeak = relativePeak;
#else
  const float userGamma = GradingGamma * GammaColorScaleAndInverse.w;
  const float userGammaRelativePeak = pow(relativePeak, rcp(userGamma));
#endif

  float3 mixedSceneColor = lerp(sceneColor, blurredSceneColor, blurStrength) + (bloomedSceneColor * LumaSettings.GameSettings.BloomIntensity);

  // Luma: let the SDR and HDR tonemappers handle their full brightness.
  const float lightShaftWeight = useVanillaSDR ? min(1.0, exp2(GetLuminance(mixedSceneColor) * -3.0)) : 1.0;
  // We through about skipping this in HDR but it's art driven background darkening and usually doesn't do anything
  mixedSceneColor *= lightShaftsColor.w;
  mixedSceneColor += lightShaftsColor.rgb * (4.0 * lightShaftWeight);

#if !ENABLE_POST_PROCESS
  // Undo bloom and light shafts
  mixedSceneColor = sceneColor;
#endif
#if HAS_GRADING_LUT
  mixedSceneColor *= ImageAdjustment.x; // Exposure (e.g. a possible/common value is 1.75)
#endif

  if (useVanillaSDR)
  {
#if HAS_GRADING_LUT
    const float3 encodedColor = saturate((mixedSceneColor / abs(mixedSceneColor + StockShoulderOffset)) * StockShoulderScale);
#if ENABLE_COLOR_GRADING
    outColor = saturate(SampleVanillaLUT(encodedColor)); // Luma: saturate in case the LUT was upgraded to contain HDR values
#else
    outColor = float4(encodedColor, GetLuminance(encodedColor)); // Luma: fix BT.601 luminance
#endif // ENABLE_COLOR_GRADING
#else // !HAS_GRADING_LUT
    const float3 tonemappedColor = TonemapExponential(mixedSceneColor);
#if ENABLE_COLOR_GRADING
    const float3 encodedColor = pow(max(ApplyGrading(tonemappedColor), 9.99999994e-009), GammaColorScaleAndInverse.w); // User gamma (1/2.2 by default)
#else
    const float3 encodedColor = linear_to_gamma(saturate(tonemappedColor), GCT_NONE, GradingGamma);
#endif // ENABLE_COLOR_GRADING
    outColor = float4(encodedColor, GetLuminance(encodedColor)); // Luma: fix BT.601 luminance
#endif // HAS_GRADING_LUT
  }
  else
  {
#if TONEMAP_TYPE >= 1
#if ENABLE_HDR_BOOST && 0 // The game doesn't have many bright highlights, the dynamic range is relatively low, this helps alleviate that, however it also looks good without it when we expand the vanilla tonemapper, due to the strong slope
    const float normalizationPoint = 0.025;
    const float fakeHDRIntensity = 0.05;
    const float saturationBoost = 0.4;
    // Boost by the brightest channel to preserve the original RGB ratios.
    mixedSceneColor = FakeHDR(mixedSceneColor, normalizationPoint, fakeHDRIntensity, saturationBoost, 0, CS_BT709);
#endif

    const float3 color = mixedSceneColor;
    const float3 colorSign = Sign_Fast(color);
    const float3 colorAbs = abs(color);

#if TONEMAP_TYPE <= 1

#if HAS_GRADING_LUT
    const float3 sdrTonemapGamma = (colorAbs / (colorAbs + StockShoulderOffset) * StockShoulderScale) * colorSign; // Simple UE tonemap+gamma in one func
    float3 sdrTonemapLinear = gamma_to_linear(sdrTonemapGamma, GCT_MIRROR, GradingGamma);
    float3 hdrTonemapLinear = ExtendShoulderHDR(color, sdrTonemapLinear, userGammaRelativePeak); // Note: I tried to tonemap this in BT.2020 but it didn't look good (especially on reds)
#else // !HAS_GRADING_LUT
    float3 sdrTonemapLinear = TonemapExponential(colorAbs) * colorSign;
    // Account for the user gamma applied after grading so the shoulder still reaches the display peak.
    float3 hdrTonemapLinear = ExtendExponentialShoulderHDR(color, sdrTonemapLinear, userGammaRelativePeak);
#endif // HAS_GRADING_LUT

#if !ENABLE_HDR_BOOST || 1 // Always enabled for now, the game is too saturated otherwise, and the sky takes on a more plain hue
    float restoration = 1.0 - rcp(relativePeak);
    const bool needsHueRestoration = any(hdrTonemapLinear != sdrTonemapLinear);
    // Restore part of the original hue
    if (restoration > 0.0 && needsHueRestoration)
    {
#if 0 // Likely unnecessary
      sdrTonemapLinear = CorrectOutOfRangeColor(sdrTonemapLinear, true, true); // Desaturate negative channels back into the gamut, there might have been there in SDR too
#endif
      // Fade both weights before Spectre skips hue and chroma restoration on grays, which would break gradients.
      const float sdrMax = max3(sdrTonemapLinear);
      const float sdrSaturation = (sdrMax - min3(sdrTonemapLinear)) / max(sdrMax, 1e-6);
      const float restorationWeight = smoothstep(0.005, 0.05, sdrSaturation);
      restoration *= restorationWeight;
      static const float hueRestore = 0.4;
      static const float chromaRestore = 0.2;
      hdrTonemapLinear = Spectre::RestoreHueChromaLuminanceRGB(0, sdrTonemapLinear, hdrTonemapLinear, true, hueRestore * restoration, chromaRestore * restoration, 0.0);
    }
#endif

#else // TONEMAP_TYPE >= 2 // Raw version (only for testing, it doesn't retain the pastel look from the original TM)

    // Match vanilla mid-gray without rolling off highlights.
#if HAS_GRADING_LUT
    // The input that the stock tonemapper ("b*x/(x+a)", in gamma space) maps to mid gray
    float outMidGray = linear_to_gamma1(MidGray, GCT_POSITIVE, GradingGamma); // Gamma space (~0.46)
    float inMidGray = StockShoulderOffset * outMidGray / (StockShoulderScale - outMidGray);
    float3 hdrTonemapLinear = color * (MidGray / inMidGray);
#else // !HAS_GRADING_LUT
    // The input that the exponential tonemapper maps to mid gray (in linear space)
    float inMidGray = -log2(1.0 - MidGray) / StockExponentialScale;
    float3 hdrTonemapLinear = color * (MidGray / inMidGray);
#endif // HAS_GRADING_LUT

#if 1 // Optionally tonemap to peak anyway (in BT.709)
    const float highlightsSoftening = 1.0;
    hdrTonemapLinear = Reinhard::ReinhardAdvanced(hdrTonemapLinear, 0.18, FLT_MAX, userGammaRelativePeak, rcp(1.0 + highlightsSoftening));
#endif

#endif // TONEMAP_TYPE <= 1

#if ENABLE_COLOR_GRADING // Note: this will also skip the user gamma in the LUT branch, as it's baked in it. We could simply apply the LUT anyway to fix the problem given that we already skip grading in the LUT baking too, but it's whatever.
#if HAS_GRADING_LUT
    hdrTonemapLinear = ApplyExtendedGradingLUT(hdrTonemapLinear, userGammaRelativePeak);
#else // !HAS_GRADING_LUT
    hdrTonemapLinear = ApplyExtendedGrading(hdrTonemapLinear, userGammaRelativePeak);
#endif // HAS_GRADING_LUT
#endif // ENABLE_COLOR_GRADING

#if !HAS_GRADING_LUT
    // The LUT builder already applies user gamma in the other permutation. This is just a gamma user brightness tweak, not a full gamma 2.2 application.
    hdrTonemapLinear = pow(abs(hdrTonemapLinear), userGamma) * Sign_Fast(hdrTonemapLinear);
#endif // !HAS_GRADING_LUT

    if (LumaSettings.DisplayMode != 1)
    {
      hdrTonemapLinear = CorrectOutOfRangeColor(hdrTonemapLinear, true, false); // Gamut map SDR (cheap and ugly)
    }
    // Re-tonemap to peak after gamma correction, grading and hue restoration, it might have gone beyond
    hdrTonemapLinear = CompressToPeakByMaxChannel(hdrTonemapLinear, relativePeak);

    outColor.rgb = linear_to_gamma(hdrTonemapLinear, GCT_MIRROR, GradingGamma);
    const float luminance = GetLuminance(hdrTonemapLinear);
    outColor.a = linear_to_gamma1(luminance, GCT_POSITIVE, GradingGamma); // Luma: don't re-use the pre-caclulated luminance from the lut, as it wouldn't be correct anymore

#endif // TONEMAP_TYPE >= 1
  }

#if UI_DRAW_TYPE == 2
  if (!LumaSettings.GameSettings.FXAAActive)
  {
    outColor.rgb *= pow(LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits, 1.0 / DefaultGamma);
  }
#endif

  outColor.rgb = ApplyFP16StoreRoundingCorrection(outColor.rgb);
}
