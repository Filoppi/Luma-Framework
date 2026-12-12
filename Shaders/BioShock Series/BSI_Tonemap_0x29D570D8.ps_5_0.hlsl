#define LUT_SIZE 16.0

#define GCT_DEFAULT GCT_MIRROR

#include "Includes/Common.hlsl"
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

#ifndef ENABLE_POST_PROCESS
#define ENABLE_POST_PROCESS 1
#endif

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
  // Luma: UE3 packs the blue slices horizontally, so the atlas height is the cube size.
  uint lutWidth, lutSize;
  ColorGradingLUT.GetDimensions(lutWidth, lutSize);

#if ENABLE_LUT_EXTRAPOLATION
  // Luma: Keep the lookup neutral through mid-gray and restore highlight brightness after grading.
  float3 lutInput = gamma_to_linear(encodedColor, GCT_MIRROR, GradingGamma);
  const float inputMax = max(max3(lutInput), MidGray);
  const float brightnessRatio = Reinhard::ReinhardAdvanced(inputMax, MidGray, relativePeak, 1.0, 2.0).x / inputMax;
  lutInput = saturate(CorrectOutOfRangeColor(lutInput * brightnessRatio, true, true));
  const float3 encodedInput = linear_to_gamma(lutInput, GCT_NONE, GradingGamma);
  const float3 encodedOutput = SampleLUT(ColorGradingLUT, ColorGradingLUT_s, encodedInput, lutSize, true).rgb;

  const float3 black = ColorGradingLUT.Load(int3(0, 0, 0)).rgb;
  const float3 white = ColorGradingLUT.Load(int3(lutWidth - 1, lutSize - 1, 0)).rgb;
  if (any(white <= black))
    return encodedOutput;

  // Suppress brightness restoration as a grading LUT fades toward black or white.
  const float3 gray = SampleLUT(ColorGradingLUT, ColorGradingLUT_s, 0.5, lutSize, true).rgb;
  const float3 flattened = saturate((abs(gray - 0.5) - 0.25) * 4.0);
  float3 lutOutput = gamma_to_linear(encodedOutput, GCT_MIRROR, GradingGamma);
  const float shadowWeight = 0.5 * sqr(1.0 - saturate(length(lutInput) / (sqrt(3.0) * MidGray)));
  const float shadowLuminance = max(min(GetLuminance(lutInput), GetLuminance(lutOutput)), 0.0);
  lutOutput = lerp(lutOutput, RestoreLuminance(lutOutput, shadowLuminance, false), shadowWeight);
  return lerp(linear_to_gamma(lutOutput / brightnessRatio, GCT_MIRROR, GradingGamma), encodedOutput, flattened);
#else
  return SampleLUT(ColorGradingLUT, ColorGradingLUT_s, saturate(encodedColor), lutSize, true).rgb;
#endif
}
#endif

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

  float3 mixedSceneColor = lerp(sceneColor, blurredSceneColor, blurStrength) + (bloomedSceneColor * LumaSettings.GameSettings.BloomIntensity);
  const bool useVanillaSDR = !ENABLE_LUMA || TONEMAP_TYPE == 0 || (LumaSettings.DisplayMode == 1 && ShouldForceSDR(v0.zw));
#if 1 // TODO: review the light shafts in HDR, their texture is SDR and their color fades out on bright pixels. Also fix bad luminance calculations.
  const float lightShaftWeight = min(1.0, exp2(dot(mixedSceneColor, float3(0.30, 0.59, 0.11)) * -3.0));
  mixedSceneColor = mixedSceneColor * lightShaftsColor.w + lightShaftsColor.rgb * (4.0 * lightShaftWeight);
#else
  if (useVanillaSDR)
  {
    const float lightShaftWeight = min(1.0, exp2(dot(mixedSceneColor, float3(0.30, 0.59, 0.11)) * -3.0));
    mixedSceneColor = mixedSceneColor * lightShaftsColor.w + lightShaftsColor.rgb * (4.0 * lightShaftWeight);
  }
  else
    mixedSceneColor *= lightShaftsColor.w;
#endif
#if !ENABLE_POST_PROCESS
  mixedSceneColor = sceneColor;
#endif
  mixedSceneColor *= ImageAdjustment.x; // Exposure (e.g. a possible/common value is 1.75)

  if (useVanillaSDR)
  {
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
    return;
  }

#if ENABLE_LUMA && TONEMAP_TYPE == 1
  const float3 color = max(mixedSceneColor, 0.0);
  const float3 sdr = color / (color + StockShoulderOffset) * StockShoulderScale;
  const float relativePeak = max(LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits, 1.0);
  float3 encodedColor = ExtendShoulderHDR(color, sdr, relativePeak);
  const float restoration = 1.0 - rcp(relativePeak);
  if (restoration > 0.0 && any(encodedColor != sdr))
  {
    const float3 sdrLinear = gamma_to_linear(saturate(sdr), GCT_NONE, GradingGamma);
    const float3 hdrLinear = gamma_to_linear(encodedColor, GCT_MIRROR, GradingGamma);
    // Luma: Fade both weights before Spectre skips hue and chroma restoration on grays.
    const float sdrMax = max3(sdrLinear);
    const float sdrSaturation = (sdrMax - min3(sdrLinear)) / max(sdrMax, 1e-6);
    const float weight = smoothstep(0.005, 0.05, sdrSaturation);
    const float3 restored = Spectre::RestoreHueChromaLuminanceRGB(0, sdrLinear, hdrLinear, true, 0.4 * restoration * weight, 0.2 * restoration * weight, 0.0);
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

#elif ENABLE_LUMA && TONEMAP_TYPE >= 2
#if ENABLE_HDR_BOOST // The game doesn't have many bright highlights, the dynamic range is relatively low, this helps alleviate that
  const float normalizationPoint = 0.75;
  const float fakeHDRIntensity = 0.25;
  // Boost by the brightest channel to preserve the original RGB ratios.
  mixedSceneColor = FakeHDR(mixedSceneColor, normalizationPoint, fakeHDRIntensity, 0.0, 1, CS_BT709);
#endif

  // Luma: Match vanilla mid-gray without rolling off highlights.
  float outMidGray = linear_to_gamma1(MidGray); // Gamma space (~0.5)
  float inMidGray = -(StockShoulderOffset * outMidGray) / (outMidGray - 1.0);
  float3 tonemappedHDRColor = mixedSceneColor * (inMidGray / MidGray);

  outColor.rgb = tonemappedHDRColor * gamma_to_linear1(StockShoulderScale);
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
