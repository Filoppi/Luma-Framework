#define LUT_SIZE 16.0

#define GCT_DEFAULT GCT_MIRROR

#include "Includes/Common.hlsl"
#include "../Includes/DICE.hlsl"
#include "../Includes/ColorGradingLUT.hlsl"
#if ENABLE_LUMA && TONEMAP_TYPE == 1
// The asymptotic shoulder intentionally rounds FLT_MAX minus mid gray to FLT_MAX.
#pragma warning(disable : 4122)
#include "../Includes/Reinhard.hlsl"
#include "../Includes/Spectre.hlsl"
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
SamplerState ColorGradingLUT_s : register(s5);
Texture2D<float4> SceneColorTexture : register(t0);
Texture2D<float4> DOFAndMotionBlurImage : register(t1);
Texture2D<float4> DOFAndMotionBlurInfoImage : register(t2);
Texture2D<float4> BloomOnlyImage : register(t3);
Texture2D<float4> LightShaftTexture : register(t4); // Note: this texture is SDR (UNORM)
Texture2D<float4> ColorGradingLUT : register(t5);

#ifndef ENABLE_FAKE_HDR
#define ENABLE_FAKE_HDR 1
#endif

#ifndef TONEMAP_IN_WIDER_GAMUT
#define TONEMAP_IN_WIDER_GAMUT 1
#endif

#ifndef FIX_SDR_TONEMAPPER_TYPE
#define FIX_SDR_TONEMAPPER_TYPE 1
#endif

#ifndef ENABLE_LUT_NORMALIZATION_TYPE
#define ENABLE_LUT_NORMALIZATION_TYPE 1
#endif

#ifndef ENABLE_HUE_RESTORATION
#define ENABLE_HUE_RESTORATION 1
#endif

#ifndef ENABLE_POST_PROCESS
#define ENABLE_POST_PROCESS 1
#endif

#if ENABLE_LUMA && TONEMAP_IN_WIDER_GAMUT && TONEMAP_TYPE == 2
#define COLOR_SPACE CS_BT2020
#else
#define COLOR_SPACE CS_BT709
#endif

float3 DecodeInput(float3 input)
{
#if COLOR_SPACE == CS_BT2020
  input = BT709_To_BT2020(input);
#endif
  return input;
}
float4 DecodeInput(float4 input)
{
  return float4(DecodeInput(input.rgb), input.a);
}
float3 EncodeOutput(float3 output)
{
#if COLOR_SPACE == CS_BT2020
  output = BT2020_To_BT709(output);
#endif
  return output;
}

static const float StockShoulderOffset = 0.187;
static const float StockShoulderScale = 1.035;
static const float GradingGamma = 2.2;

#if ENABLE_LUMA && TONEMAP_TYPE == 1
// Continue the stock shoulder along its linear-light tangent at mid gray, then roll off to the display peak.
float3 ExtendShoulderHDR(float3 color, float3 encodedShoulder, float relativePeak)
{
  const float encodedMidGray = pow(MidGray, 1.0 / GradingGamma);
  const float inputPivot = StockShoulderOffset * encodedMidGray / (StockShoulderScale - encodedMidGray);
  const float slope = MidGray * GradingGamma * StockShoulderOffset / (inputPivot * (inputPivot + StockShoulderOffset));
  const float3 tangent = MidGray + (color - inputPivot) * slope;
  const float highlightsSoftening = 1.0;
  const float3 hdr = Reinhard::ReinhardAdvanced(tangent, MidGray, FLT_MAX, relativePeak, rcp(1.0 + highlightsSoftening));
  return lerp(encodedShoulder, linear_to_gamma(hdr, GCT_POSITIVE, GradingGamma), step(inputPivot, color));
}

float3 ApplyExtendedColorGrading(float3 encodedColor, float relativePeak)
{
#if ENABLE_LUT_EXTRAPOLATION
  // Compress into the 16x LUT's domain and restore the brightness in linear light after sampling.
  float3 lutInput = gamma_to_linear(encodedColor, GCT_MIRROR, GradingGamma);
  const float inputMax = max(max3(lutInput), 1.0);
  const float brightnessRatio = Reinhard::ReinhardAdvanced(inputMax, MidGray, relativePeak, 1.0, 2.0).x / inputMax;
  lutInput = saturate(CorrectOutOfRangeColor(lutInput * brightnessRatio, true, true));
  const float3 encodedInput = linear_to_gamma(lutInput, GCT_NONE, GradingGamma);
  const float3 encodedOutput = SampleLUT(ColorGradingLUT, ColorGradingLUT_s, encodedInput, LUT_SIZE, true).rgb;

  const float3 black = ColorGradingLUT.Load(int3(0, 0, 0)).rgb;
  const float3 white = ColorGradingLUT.Load(int3(LUT_SIZE * LUT_SIZE - 1, LUT_SIZE - 1, 0)).rgb;
  if (any(white <= black))
    return encodedOutput;

  // Suppress brightness restoration as a grading LUT fades toward black or white.
  const float3 gray = SampleLUT(ColorGradingLUT, ColorGradingLUT_s, 0.5, LUT_SIZE, true).rgb;
  const float3 flattened = saturate((abs(gray - 0.5) - 0.25) * 4.0);
  float3 lutOutput = gamma_to_linear(encodedOutput, GCT_MIRROR, GradingGamma);
  const float shadowWeight = 0.5 * sqr(1.0 - saturate(length(lutInput) / (sqrt(3.0) * MidGray)));
  const float shadowLuminance = max(min(GetLuminance(lutInput), GetLuminance(lutOutput)), 0.0);
  lutOutput = lerp(lutOutput, RestoreLuminance(lutOutput, shadowLuminance, false), shadowWeight);
  return lerp(linear_to_gamma(lutOutput / brightnessRatio, GCT_MIRROR, GradingGamma), encodedOutput, flattened);
#else
  return SampleLUT(ColorGradingLUT, ColorGradingLUT_s, saturate(encodedColor), LUT_SIZE, true).rgb;
#endif
}
#endif

#if !ENABLE_LUMA || TONEMAP_TYPE == 0
float4 SampleVanillaLUT(float3 color)
{
  // Match the original 16x atlas sampling, including its baked FXAA luma.
  const float slice = floor(color.b * (LUT_SIZE - 1.0001));
  const float2 atlasSize = float2(LUT_SIZE * LUT_SIZE, LUT_SIZE);
  const float2 uv = (color.rg * (LUT_SIZE - 1.0) + float2(slice * LUT_SIZE, 0.0) + 0.5) / atlasSize;
  const float4 lower = ColorGradingLUT.Sample(ColorGradingLUT_s, uv);
  const float4 upper = ColorGradingLUT.Sample(ColorGradingLUT_s, uv + float2(1.0 / LUT_SIZE, 0.0));
  return lerp(lower, upper, color.b * (LUT_SIZE - 1.0) - slice);
}
#endif

void main(
  float4 v0 : TEXCOORD0,
  float2 v1 : TEXCOORD1,
  out float4 outColor : SV_Target0)
{
  float3 sceneColor = DecodeInput(SceneColorTexture.Sample(SceneColorTexture_s, v0.zw).xyz);
  float3 bloomedSceneColor = DecodeInput(BloomOnlyImage.Sample(BloomOnlyImage_s, v1.xy).xyz);
  float3 blurredSceneColor = DecodeInput(DOFAndMotionBlurImage.Sample(DOFAndMotionBlurImage_s, v1.xy).xyz);
  float blurStrength = DOFAndMotionBlurInfoImage.Sample(DOFAndMotionBlurInfoImage_s, v1.xy).z;
  float4 lightShaftsColor = DecodeInput(LightShaftTexture.Sample(LightShaftTexture_s, v0.zw).xyzw);

  float3 mixedSceneColor = lerp(sceneColor, blurredSceneColor, blurStrength) + (bloomedSceneColor * LumaSettings.GameSettings.BloomIntensity); // TODO: expose Motion Blur multiplier? Also, does this game have MVs (DLSS)?
#if !ENABLE_LUMA || TONEMAP_TYPE == 0
  const float lightShaftWeight = min(1.0, exp2(dot(mixedSceneColor, float3(0.30, 0.59, 0.11)) * -3.0));
  mixedSceneColor = mixedSceneColor * lightShaftsColor.w + lightShaftsColor.rgb * (4.0 * lightShaftWeight);
#else
  mixedSceneColor *= lightShaftsColor.w;
#endif
#if !ENABLE_POST_PROCESS
  mixedSceneColor = sceneColor;
#endif
  mixedSceneColor *= ImageAdjustment.x; // Exposure (e.g. a possible/common value is 1.75)

#if !ENABLE_LUMA || TONEMAP_TYPE == 0
  const float3 encodedColor = saturate((mixedSceneColor / abs(mixedSceneColor + StockShoulderOffset)) * StockShoulderScale);
#if ENABLE_COLOR_GRADING
  outColor = SampleVanillaLUT(encodedColor);
#else
  outColor = float4(encodedColor, dot(encodedColor, float3(0.299, 0.587, 0.114)));
#endif
#if POST_PROCESS_SPACE_TYPE != 0
  outColor.rgb = gamma_to_linear(outColor.rgb, GCT_NONE, GradingGamma);
  outColor.a = gamma_to_linear1(outColor.a, GCT_NONE, GradingGamma);
#endif

#elif TONEMAP_TYPE == 1
  const float3 color = max(mixedSceneColor, 0.0);
  const float3 sdr = color / (color + StockShoulderOffset) * StockShoulderScale;
  const float relativePeak = max(LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits, 1.0);
  float3 encodedColor = ExtendShoulderHDR(color, sdr, relativePeak);
  const float restoration = 1.0 - rcp(relativePeak);
  if (restoration > 0.0 && any(encodedColor != sdr))
  {
    const float3 sdrLinear = gamma_to_linear(saturate(sdr), GCT_NONE, GradingGamma);
    const float3 hdrLinear = gamma_to_linear(encodedColor, GCT_MIRROR, GradingGamma);
    const float3 restored = Spectre::RestoreHueChromaLuminanceRGB(0, sdrLinear, hdrLinear, true, 0.4 * restoration, 0.2 * restoration, 0.0);
    encodedColor = linear_to_gamma(restored, GCT_MIRROR, GradingGamma);
  }
#if ENABLE_COLOR_GRADING
  encodedColor = ApplyExtendedColorGrading(encodedColor, relativePeak);
#endif
  const float3 linearColor = gamma_to_linear(encodedColor, GCT_MIRROR, GradingGamma);
  const float luminance = GetLuminance(linearColor);
#if POST_PROCESS_SPACE_TYPE == 0
  outColor = float4(encodedColor, linear_to_gamma1(luminance, GCT_POSITIVE, GradingGamma));
#else
  outColor = float4(linearColor, luminance);
#endif

#else
  float3 tonemappedVanillaSDRColor = mixedSceneColor / abs(mixedSceneColor + 0.187); // Custom Reinhard, this is an approximation of basic Reinhard+gamma 2.2 at once (as such, unless we consider the output as gamma space (which it is), this massively elevates midtones)
  float3 tonemappedSDRColor = tonemappedVanillaSDRColor;
  bool tonemappedSDRColorLinear = false; // It's in gamma 2.2 space by default (theoretically, it should be interpreted as such)
#if FIX_SDR_TONEMAPPER_TYPE >= 2 // Fixes crushed blacks and raised highlights
  tonemappedSDRColor = mixedSceneColor / abs(mixedSceneColor + 1.0); //TODO: why abs()?
  tonemappedSDRColorLinear = true; //TODO: restore some shadow crush
#endif
  float3 tonemappedColor = tonemappedSDRColor;

#if ENABLE_FAKE_HDR // The game doesn't have many bright highlights, the dynamic range is relatively low, this helps alleviate that
  float normalizationPoint = 1.0; // Found empyrically
  float fakeHDRIntensity = 0.5;
  mixedSceneColor = FakeHDR(mixedSceneColor, normalizationPoint, fakeHDRIntensity, 0.2, 0, COLOR_SPACE); //TODO: try to restore saturation, and tweak "normalizationPoint"
#endif

  // Match HDR with vanilla tonemaper SDR mid gray
  float outMidGray = linear_to_gamma1(MidGray); // Gamma space (~0.5)
  float inMidGray = -(0.187 * outMidGray) / (outMidGray - 1.0);
  float3 tonemappedHDRColor = mixedSceneColor * (inMidGray / MidGray);

#if TONEMAP_TYPE == 2
  bool tonemappedColorLinear = false;
#if 1 // Blend near black with SDR in linear space
  tonemappedSDRColor = tonemappedSDRColorLinear ? tonemappedSDRColor : gamma_to_linear(tonemappedSDRColor);
#if 0 // This reduces saturation a lot
  tonemappedColor = RestoreLuminance(tonemappedHDRColor, lerp(tonemappedSDRColor, tonemappedHDRColor, saturate(GetLuminance(tonemappedSDRColor, COLOR_SPACE) / MidGray)), false, COLOR_SPACE);
#else
  tonemappedColor = lerp(tonemappedSDRColor, tonemappedHDRColor, saturate(pow(tonemappedSDRColor / MidGray, 0.75)));
  //tonemappedColor = lerp(tonemappedSDRColor, tonemappedHDRColor, saturate(pow(GetLuminance(tonemappedSDRColor, COLOR_SPACE) / MidGray, 0.75))); // This also desaturates too much (or does it???)
#endif
  tonemappedColorLinear = true;
#else
  tonemappedHDRColor = linear_to_gamma(tonemappedHDRColor);
  tonemappedSDRColor = tonemappedSDRColorLinear ? linear_to_gamma(tonemappedSDRColor) : tonemappedSDRColor;
  tonemappedColor = lerp(tonemappedSDRColor, tonemappedHDRColor, saturate(tonemappedSDRColor * 2.0));
#endif

  tonemappedColor *= tonemappedColorLinear ? gamma_to_linear1(1.035) : 1.035; // Random multiplier the vanilla LUT had... we keep it for consistency

  if (!tonemappedColorLinear) tonemappedColor = gamma_to_linear(tonemappedColor);
  tonemappedColor = EncodeOutput(tonemappedColor);
  if (!tonemappedColorLinear) tonemappedColor = linear_to_gamma(tonemappedColor);

  // HDR LUT Extrapolation
  LUTExtrapolationData extrapolationData = DefaultLUTExtrapolationData();
  extrapolationData.inputColor = tonemappedColor;
  extrapolationData.vanillaInputColor = saturate(tonemappedSDRColor); // TODO: is this in the right encoding and the right color space? Also apply the "1.035" multiplier above

  LUTExtrapolationSettings extrapolationSettings = DefaultLUTExtrapolationSettings();
  extrapolationSettings.enableExtrapolation = bool(ENABLE_LUT_EXTRAPOLATION);
  extrapolationSettings.extrapolationQuality = LUT_EXTRAPOLATION_QUALITY;
  extrapolationSettings.lutSize = LUT_SIZE;
  extrapolationSettings.inputLinear = tonemappedColorLinear;
  extrapolationSettings.lutInputLinear = false;
  extrapolationSettings.lutOutputLinear = false;
  extrapolationSettings.outputLinear = true;
  extrapolationSettings.transferFunctionIn = LUT_EXTRAPOLATION_TRANSFER_FUNCTION_GAMMA_2_2; //TODOFT6: why is this changing colors even with SDR input??? Probably cuz lut sampling was broken. Try again. There's also a tiny diff between our vanilla SDR and the actual vanilla SDR. Maybe it's due to the fixed FXAA luminance
  extrapolationSettings.transferFunctionOut = LUT_EXTRAPOLATION_TRANSFER_FUNCTION_GAMMA_2_2;
  extrapolationSettings.samplingQuality = (HIGH_QUALITY_POST_PROCESS_SPACE_CONVERSIONS || ENABLE_LUT_TETRAHEDRAL_INTERPOLATION) ? (ENABLE_LUT_TETRAHEDRAL_INTERPOLATION ? 2 : 1) : 0;
#if LUT_EXTRAPOLATION_QUALITY >= 2
  extrapolationSettings.backwardsAmount = 2.0 / 3.0;
#endif
  // Empirically found value for Prey LUTs. Anything less will be too compressed, anything more won't have a noticieable effect.
  // This helps keep the extrapolated LUT colors at bay, avoiding them being overly saturated or overly desaturated.
  // At this point, Prey can have colors with brightness beyond 35000 nits, so obviously they need compressing.
  //extrapolationSettings.inputTonemapToPeakWhiteNits = 1000.0; // Relative to "extrapolationSettings.whiteLevelNits"
  // Empirically found value for Prey LUTs. This helps to desaturate extrapolated colors more towards their Vanilla (HDR tonemapper but clipped) counterpart, often resulting in a more pleasing and consistent look.
  // This can sometimes look worse, but this value is balanced to avoid hue shifts.
  //extrapolationSettings.clampedLUTRestorationAmount = 1.0 / 4.0;
  // Empirically found value for Prey LUTs. This helps to avoid staying too much from the SDR tonemapper Vanilla colors, which gave certain colors (and hues) to highlights.
  // We don't want to go too high, as SDR highlights hues were very distorted by the SDR tonemapper, and they often don't even match the diffuse color around the scene emitted by them (because it wasn't as bright and thus wouldn't have distorted),
  // so they can feel out of place.
  static const float vanillaLUTRestorationAmount = 1.0 / 3.0;
  //extrapolationSettings.vanillaLUTRestorationAmount = vanillaLUTRestorationAmount;

#if ENABLE_COLOR_GRADING
  outColor.rgb = SampleLUTWithExtrapolation(ColorGradingLUT, ColorGradingLUT_s, extrapolationData, extrapolationSettings);
#if ENABLE_HUE_RESTORATION
  tonemappedVanillaSDRColor = gamma_to_linear(tonemappedVanillaSDRColor);
  tonemappedVanillaSDRColor = EncodeOutput(tonemappedVanillaSDRColor);
  tonemappedVanillaSDRColor = linear_to_gamma(tonemappedVanillaSDRColor);
  tonemappedVanillaSDRColor *= lerp(1.035, 1.0, saturate(tonemappedVanillaSDRColor));
  tonemappedVanillaSDRColor = gamma_to_linear(SampleLUT(ColorGradingLUT, ColorGradingLUT_s, tonemappedVanillaSDRColor, LUT_SIZE));
  outColor.rgb = RestoreHueAndChrominance(outColor.rgb, tonemappedVanillaSDRColor, 0.75, 0.0); // Hue values between 0.5 and 0.8 are good for restoration
#endif // ENABLE_HUE_RESTORATION
#if ENABLE_LUT_NORMALIZATION_TYPE >= 1
#if 1 // This generates a huge amount of colors outside of the CIE graph, but preserves shadow saturation
	float3 sourceOklab = Oklab::linear_srgb_to_oklab(tonemappedColor);
	float3 targetOklab = Oklab::linear_srgb_to_oklab(outColor.rgb);
	targetOklab.x = lerp(sourceOklab.x, targetOklab.x, 0.333);
#if 1
  outColor.rgb = BT2020_To_BT709(SimpleGamutClip(Oklab::oklab_to_linear_bt2020(targetOklab), true));
  //outColor.rgb = BT2020_To_BT709(max(Oklab::oklab_to_linear_bt2020(targetOklab), 0.0));
#else
  outColor.rgb = Oklab::oklab_to_linear_srgb(targetOklab);
  outColor.rgb = SimpleGamutClip(outColor.rgb, false);
#endif
#else // This reduces the percevied saturation in shadow
  outColor.rgb = RestoreLuminance(outColor.rgb, lerp(GetLuminance(tonemappedColor), GetLuminance(outColor.rgb), 0.25));
#endif
#endif // ENABLE_LUT_NORMALIZATION_TYPE >= 1
#else // !ENABLE_COLOR_GRADING
  outColor.rgb = tonemappedColorLinear ? tonemappedColor : gamma_to_linear(tonemappedColor);
#endif // ENABLE_COLOR_GRADING

#if 0 // WIP desaturation
  float finalLuminance = GetLuminance(outColor.rgb) / MidGray;
  outColor.rgb = Saturation(outColor.rgb, pow(saturate(1.0 / finalLuminance), LumaSettings.DevSetting01 * 3));
#endif

  const float paperWhite = LumaSettings.GamePaperWhiteNits / sRGB_WhiteLevelNits;
  const float peakWhite = LumaSettings.PeakWhiteNits / sRGB_WhiteLevelNits;
	DICESettings settings = DefaultDICESettings(DICE_TYPE_BY_LUMINANCE_GAMMA_CORRECT_CHANNELS_BEYOND_PEAK_WHITE);
  outColor.rgb = DICETonemap(outColor.rgb * paperWhite, peakWhite, settings) / paperWhite; //TODO: try by channel and by luminance!
#else // TONEMAP_TYPE == 3
  outColor.rgb = tonemappedHDRColor * gamma_to_linear1(1.035);
#endif // TONEMAP_TYPE == 2

  outColor.a = GetLuminance(outColor.rgb); // Used later by FXAA
    
#if POST_PROCESS_SPACE_TYPE == 0
  outColor.rgb = linear_to_gamma(outColor.rgb);
  outColor.a = linear_to_gamma1(outColor.a);
#endif

#endif // TONEMAP_TYPE

#if DEVELOPMENT && 0 // Test LUT gradients
  bool tetrahedralInterpolation2 = LumaSettings.DevSetting02 >= 0.5;
  float z = LumaSettings.DevSetting01;
  outColor.rgb = SampleLUT(ColorGradingLUT, ColorGradingLUT_s, float3(v1.x, v1.y, z * length(v1.xy) / sqrt(2.0)), LUT_SIZE, tetrahedralInterpolation2);
#endif
}
