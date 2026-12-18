#ifndef LUT_SIZE
#define LUT_SIZE 32
#endif
#if !DIMENSIONS_2D
#define LUT_3D 1
#endif

// The size of the LUT we write, in case the tonemappers were patched to sample a bigger one (3D only).
// The source LUT keeps the game's size, and is sampled with interpolation.
#ifndef LUMA_UE_TARGET_LUT_SIZE
#define LUMA_UE_TARGET_LUT_SIZE LUT_SIZE
#endif
// The LUT builder divided its output by 1.05 and the tonemappers multiplied it back in, but we patched the original shaders inline to not do it.
// Automatically set from c++ if we patched it correctly in the tonemapper which samples the LUT and the LUT generator.
#ifndef LUMA_UE_FIX_LUT_OUTPUT_SCALE
#define LUMA_UE_FIX_LUT_OUTPUT_SCALE 0
#endif
// UE 4.8-4.15 encoded the LUT input without the black offset, though we patch the original LUT builder and tonemappers inline to fix this even with the legacy HDR.
// Automatically set from c++ if we patched it correctly in the tonemapper which samples the LUT and the LUT generator, or if the engine is detected to be UE4.16+ (which fixes this issue).
#ifndef LUMA_UE_LUT_LOG_ZERO_OFFSET
#define LUMA_UE_LUT_LOG_ZERO_OFFSET 1
#endif
// UE log range. Might be increased by Luma original shader inline edits.
#ifndef LUMA_UE_LOG_RANGE
#define LUMA_UE_LOG_RANGE 14.0
#endif

#ifndef LEGACY_HDR_TONEMAP_TYPE
#define LEGACY_HDR_TONEMAP_TYPE 2
#endif

#include "Includes/Common.hlsl"

#include "../Includes/ColorGradingLUT.hlsl"
#include "../Includes/DICE.hlsl"

#if DIMENSIONS_2D
Texture2D<float4> sourceLUT : register(t0);
RWTexture2D<float4> targetLUT : register(u0);
#else
Texture3D<float4> sourceLUT : register(t0);
RWTexture3D<float4> targetLUT : register(u0);
#endif

SamplerState linearSampler : register(s0);

// Scale UE uses for LUTs, supposedly to avoid clipping on the upper edge (I don't think it's necessary thought)
static const float InOutScale = 1.05;

// Scale LUT input coordinates to acknowledge the half texel offset. Meant for 3D LUTs only.
float3 EncodedColorToUVZ(float3 color, float3 size = LUT_SIZE)
{
  float3 scale = (size - 1.0) / size;
  float3 bias = 0.5 / size;
  return saturate(color) * scale + bias;
}

float3 DecodeLUTInput(float3 lutEncodedColor)
{
#if LUMA_UE_LUT_LOG_ZERO_OFFSET
  return ACES::LogToLinear(lutEncodedColor);
#else // Vanilla 4.8-4.15 patch
  return ACES::LogToLinear_Internal(lutEncodedColor);
#endif
}
float3 EncodeLUTInput(float3 color)
{
#if LUMA_UE_LUT_LOG_ZERO_OFFSET
  return ACES::LinearToLog(color);
#else // Vanilla 4.8-4.15 patch
  return saturate((log2(color) / ACES::LogLinearRange) - (log2(ACES::LogLinearGrey) / ACES::LogLinearRange) + ACES::LogGrey);
#endif
}
float3 EncodeLUTOutput(float3 color)
{
#if VANILLA_ENCODING_TYPE == 0
  color = linear_to_sRGB_gamma(color, GCT_MIRROR);
#else
  color = linear_to_gamma(color, GCT_MIRROR);
#endif
#if !LUMA_UE_FIX_LUT_OUTPUT_SCALE
  color /= InOutScale;
#endif
  return color;
}
float3 DecodeLUTOutput(float3 color)
{
#if !LUMA_UE_FIX_LUT_OUTPUT_SCALE
  color *= InOutScale;
#endif
#if VANILLA_ENCODING_TYPE == 0
  color = gamma_sRGB_to_linear(color, GCT_MIRROR);
#else
  color = gamma_to_linear(color, GCT_MIRROR);
#endif
  return color;
}

// UE LUT builder stored output in R10G10B10A2_UNORM and that turns NaNs to 0.
// Theoretically we could simply run a quick max with 0, however, that would remove any negative colors,
// which, if we customized LUTs, we could have, due to grading being run in AP1.
float3 SanitizeLUTSample(float3 color)
{
  return IsNaN_Strict(color) ? 0.0 : color;
}
float4 SanitizeLUTSample(float4 color)
{
  return IsNaN_Strict(color) ? 0.0 : color;
}

// The size (per channel) of the game's LUT we read from, which isn't necessarily "LUT_SIZE" (e.g. UE 5.2+ takes it from "r.LUT.Size")
uint GetSourceLUTSize()
{
  uint width, height;
#if DIMENSIONS_2D
  sourceLUT.GetDimensions(width, height);
  return height; // The height tells us the actual 3D size
#else
  uint depth;
  sourceLUT.GetDimensions(width, height, depth);
  return width;
#endif
}

// TODO: move these to generic funcs!
float4 SampleLUTTexel(int3 pixelCoords)
{
#if DIMENSIONS_2D
  return SanitizeLUTSample(sourceLUT.Load(int3(pixelCoords.x + pixelCoords.z * int(GetSourceLUTSize()), pixelCoords.y, 0)));
#else
  return SanitizeLUTSample(sourceLUT.Load(int4(pixelCoords, 0)));
#endif
}
float4 SampleLUTColor(float3 encodedColor, uint sourceSize)
{
#if DIMENSIONS_2D
  encodedColor = saturate(encodedColor);

  const float size = sourceSize;
  const float maxTexel = size - 1.0;

  // Convert to texel space [0..maxTexel]
  float3 tc = encodedColor * maxTexel;

  // Blue slice lerp
  float b0 = min(floor(tc.b), maxTexel - 1.0); // clamp so b0+1 is valid
  float t  = tc.b - b0;

  // 2D packed dimensions
  float2 dim = float2(size * size, size);

  // UVs at texel centers for slice b0 and b0+1
  float2 uv0 = (float2(tc.r + b0 * size, tc.g) + 0.5) / dim;
  float2 uv1 = uv0 + float2(1.0 / size, 0.0); // exactly one slice to the right

  float4 c0 = SanitizeLUTSample(sourceLUT.SampleLevel(linearSampler, uv0, 0));
  float4 c1 = SanitizeLUTSample(sourceLUT.SampleLevel(linearSampler, uv1, 0));
  return lerp(c0, c1, t);
#else
  return SanitizeLUTSample(sourceLUT.SampleLevel(linearSampler, EncodedColorToUVZ(encodedColor, sourceSize), 0));
#endif
}
float3 SampleLUTCoords(float3 uvw)
{
#if DIMENSIONS_2D
  uvw = saturate(uvw);

  const float size = GetSourceLUTSize();
  const float maxTexel = size - 1.0;

  // Undo half-texel bias -> texel space [0..maxTexel]
  float3 tc = uvw * size - 0.5;
  tc = clamp(tc, 0.0, maxTexel);

  float b0 = min(floor(tc.b), maxTexel - 1.0);
  float t  = tc.b - b0;

  float2 dim = float2(size * size, size);

  float2 uv0 = (float2(tc.r + b0 * size, tc.g) + 0.5) / dim;
  float2 uv1 = uv0 + float2(1.0 / size, 0.0);

  float3 c0 = SanitizeLUTSample(sourceLUT.SampleLevel(linearSampler, uv0, 0).rgb);
  float3 c1 = SanitizeLUTSample(sourceLUT.SampleLevel(linearSampler, uv1, 0).rgb);
  return lerp(c0, c1, t);
#else
  return SanitizeLUTSample(sourceLUT.SampleLevel(linearSampler, uvw, 0).rgb);
#endif
}

// Find the input value mapped to a lut output (on the grey scale), basically inverts the LUT.
// Both input and output are meant to be in "decoded" lut space, and thus linear.
float3 FindLUTInputForOutput(float targetValue /*= MidGray*/, uint sourceSize, float3 black, out float3 slope, out float3 offset)
{
  // Start at texel 0 along the grey diagonal (0,0,0)
  float prevInput = 0.0;
  float3 prevOutput3 = black; // Input is already encoded with the LUT input encoding, so the steps ("LUT_SIZE") are roughly equal
  float prevOutput = average(prevOutput3); // The best we can do is the average on the grey diagonal here (luminance isn't particularly relevant)

  [loop]
  for (int i = 1; i < int(sourceSize); ++i)
  {
    // Normalized position for texel i
    float input = (float)i / (float)(sourceSize - 1);
    float3 output3 = DecodeLUTOutput(SampleLUTTexel(i).rgb);
    float output = average(output3);

    // First crossing from below to above (or equal)
    if (output >= targetValue)
    {
      // x = linear input, y = LUT output (already in the same “target” space as targetValue)
      float3 x1 = DecodeLUTInput(prevInput);   // linear input for previous texel
      float3 x2 = DecodeLUTInput(input);       // linear input for current texel
      float3 y1 = prevOutput3;             // output at x1
      float3 y2 = output3;                 // output at x2

      float3 dx = x2 - x1;
      bool3 validSlope = abs(dx) >= 1e-6f;
      // The second case is degenerate: inputs collapsed, just fall back to constant
      slope = validSlope ? ((y2 - y1) / dx) : 0.0;
      offset = validSlope ? (y1 - slope * x1) : targetValue;

      // Interpolate between texel (i-1) and i in *value* space
      float denom = output - prevOutput;
      float alpha = (denom != 0.0) ? ((targetValue - prevOutput) / denom) : 0.0;
      alpha = saturate(alpha);

      // Interpolated normalized coordinate between prev and current coordinates.
      // Assuming the coordinates are encoded with the LUT input encoding,
      // doing an inverse lerp with them should be fairly accurate (we couldn't do any better really).
      float interpolatedInput = lerp(prevInput, input, alpha);
      return DecodeLUTInput(interpolatedInput); // Decode it to return the "linear" value
    }

    // Step forward
    prevInput = input;
    prevOutput3 = output3;
    prevOutput = output;
  }

  // If we could not find the target, return the mid point of the LUT,
  // which statistically is likely to be the closest to the point we are looking for,
  // given that the LUT is likely to be all black or all white in case the target value isn't present.
  // Alternatively we could return black, or white, or directly the target value but that'd be random.
  slope = 1.0;
  offset = 0.0;
#if 1
  return DecodeLUTOutput(SampleLUTCoords(0.5));
#endif
  return targetValue;
}

#if LEGACY_HDR_TONEMAP_TYPE == 2
// The analysis of the whole source LUT is the same for every thread, so only the first thread of each group runs it and shares it
groupshared float3 sharedWhiteEncoded;
groupshared float3 sharedBlackEncoded;
groupshared float3 sharedMidGraySlope;
groupshared float3 sharedMidGrayOffset;
#endif

// Upgrades the UE Tonemap/Grade/Encode LUT from SDR to HDR
#if DIMENSIONS_2D
[numthreads(8, 8, 1)]
#else
[numthreads(8, 8, 8)]
#endif
void main(uint3 DispatchThreadId : SV_DispatchThreadID, uint GroupIndex : SV_GroupIndex)
{
  uint3 pixelPos = DispatchThreadId;
  // Read the actual sizes, as they might differ from the defines (e.g. UE 5.2+ takes them from "r.LUT.Size")
  const uint sourceSize = GetSourceLUTSize();
  uint targetSize;
#if DIMENSIONS_2D
  uint width;
  targetLUT.GetDimensions(width, targetSize); // The actual 3D size is on Y
#else
  uint height, depth;
  targetLUT.GetDimensions(targetSize, height, depth);
#endif

#if LEGACY_HDR_TONEMAP_TYPE == 2
  // This needs to happen before any thread returns, as they all need to reach the barrier
  [branch]
  if (GroupIndex == 0)
  {
    // TODO: Detect white clipping point and skip from there up?
    sharedWhiteEncoded = SampleLUTTexel(sourceSize - 1).rgb;
    sharedBlackEncoded = SampleLUTTexel(0).rgb;
    float3 midGraySlope, midGrayOffset;
    // "midGrayIn" is theoretically always the same as "midGrayOut" in UE as it guarantees fixed 0.18 in and out (at least for the filmic tonemapper, not the SDR LUTs)
    // The returned input isn't needed, "midGrayIn" is theoretically always the same as "midGrayOut" in UE as it guarantees fixed 0.18 in and out (at least for the filmic tonemapper, not the SDR LUTs)
    FindLUTInputForOutput(MidGray, sourceSize, DecodeLUTOutput(sharedBlackEncoded), midGraySlope, midGrayOffset);
    sharedMidGraySlope = midGraySlope;
    sharedMidGrayOffset = midGrayOffset;
  }
  GroupMemoryBarrierWithGroupSync();
#endif

#if DIMENSIONS_2D
  if (pixelPos.x >= (targetSize * targetSize) || pixelPos.y >= targetSize)
    return;

  const uint r = pixelPos.x % targetSize;
  const uint b = pixelPos.x / targetSize;
  const uint g = pixelPos.y;

  const uint2 pixelPos2D = pixelPos.xy;
  pixelPos = uint3(r, g, b); // Set the 3D one
#else
  if (any(pixelPos >= targetSize))
    return;
#endif

  // The neutral LUT input of the texel we write, so on the grid of the target (the source is interpolated if its size differs)
  const float3 neutralEncodedColor = (float3)pixelPos / (float)(targetSize - 1);
  // The raw HDR input color of the original LUT
  const float3 originalHDRColor = DecodeLUTInput(neutralEncodedColor);

#if 0 && !DIMENSIONS_2D // Test: Passthrough
  targetLUT[pixelPos.xyz] = SanitizeLUTSample(sourceLUT.Load(int4(pixelPos.xyz, 0)));
  return;
#endif

  float4 originalLUTEncodedColor;
  // Interpolate the source when its grid differs from the target's.
  if (sourceSize != targetSize)
    originalLUTEncodedColor = SampleLUTColor(neutralEncodedColor, sourceSize);
  else
    originalLUTEncodedColor = SampleLUTTexel(pixelPos);
  const float4 originalLUTColor = float4(DecodeLUTOutput(originalLUTEncodedColor.rgb), originalLUTEncodedColor.a);

  float3 upgradedColor = originalLUTColor.rgb;

#if LEGACY_HDR_TONEMAP_TYPE == 0 // Vanilla (supposedly SDR)

  // Do nothing

#elif LEGACY_HDR_TONEMAP_TYPE == 1 // Lame AutoHDR method (just for testing really)

  upgradedColor.rgb = PumboAutoHDR(upgradedColor.rgb, FLT_MAX, LumaSettings.GamePaperWhiteNits, 3.333, 0.333);

#elif LEGACY_HDR_TONEMAP_TYPE == 2 // Extrapolate HDR out of SDR

  const float midGrayOut = MidGray;
  const float3 midGreySlope = sharedMidGraySlope;
  const float3 midGreyOffset = sharedMidGrayOffset;
  const float3 whiteEncoded = sharedWhiteEncoded;
  const float3 blackEncoded = sharedBlackEncoded;
  // The LUT output where its highest input lands, so where the SDR tonemapper clipped
  const float3 white = DecodeLUTOutput(whiteEncoded);
  const float3 black = DecodeLUTOutput(blackEncoded);

  // Detects fullscreen fades or inverted LUTs.
  static float flattenedLUTThreshold = 0.5;
  float3 flattenedLUTAmount = saturate((flattenedLUTThreshold - (whiteEncoded - blackEncoded)) / flattenedLUTThreshold);

#if 0
  float4 midGrey = sourceLUT.SampleLevel(linearSampler, EncodedColorToUVZ(0.5), 0.0); // Is 0.5 really mid grey here? It is if the LUT was SDR, kinda.
  float4 white = sourceLUT.SampleLevel(linearSampler, EncodedColorToUVZ(1.0), 0.0);
  float4 red = sourceLUT.SampleLevel(linearSampler, EncodedColorToUVZ(float3(1, 0, 0)), 0.0);
  float4 green = sourceLUT.SampleLevel(linearSampler, EncodedColorToUVZ(float3(0, 1, 0)), 0.0);
  float4 blue = sourceLUT.SampleLevel(linearSampler, EncodedColorToUVZ(float3(0, 0, 1)), 0.0);
#endif

  if (LumaSettings.GameSettings.RaisedBlacksReduction > 0.0 && any(black > 0.0))
  {
    // Work in linear light. A flat or inverted channel has no reliable black floor.
    const float3 offset = min(max(upgradedColor.rgb, 0.0), max(black, 0.0));
    const float3 base = upgradedColor.rgb - offset;
    // The remap returns "base + offset" (the original color) once the base reaches the offset, and does nothing on a 0 offset, so there's no need to restrict it to the shadows.
    // Flat or inverted LUTs (e.g. fades) are restored to the original LUT through "flattenedLUTAmount" anyway.
    upgradedColor.rgb = RemapColorOffsetAsContrast(base, offset, LumaSettings.GameSettings.RaisedBlacksReduction);
  }

  // Luma: Blend or Branch with untonemapped above mid grey
  // This is recomputed every frame, so we can always branch
  if (LumaSettings.DisplayMode == 1)
  {
    float3 midGrayProgress = saturate(upgradedColor.rgb / midGrayOut);
    float maxMidGrayProgress = max3(midGrayProgress);
#if 1
    // Measure the progress to the LUT's own white (clipping) point, from which the SDR LUT is flat, rather than to 1
    float3 midGrayToWhiteProgress = saturate((max(upgradedColor.rgb, midGrayOut) - midGrayOut) / max(white - midGrayOut, 1e-3));
#else
    float3 midGrayToWhiteProgress = saturate((max(upgradedColor.rgb, midGrayOut) - midGrayOut) / (1.0 - midGrayOut));
#endif
    float maxMidGrayToWhiteProgress = max3(midGrayToWhiteProgress);

    // Match the slope on of untonemapped with tonemapped on mid grey.
    // This will also re-apply the same hue shifts (at least the ones around on mid grey...).
    float3 remappedHDRColor = (originalHDRColor * midGreySlope) + midGreyOffset;

#if 1

    const float3 originalRemappedHDRColor = remappedHDRColor;

    static bool debug = false;
    float colorGradingIntensity = debug ? DVS1 : 1.0; // At 0, we pass through the raw scene color, at 1, we do the full SDR->HDR grading remastering
    
    // Keep the vanilla shadow levels, per channel, it's already saturated and constrasty in UE generally, and we can't really expand it without distorting colors.
    remappedHDRColor = lerp(upgradedColor.rgb, remappedHDRColor, sqrt(midGrayProgress)); // Note use sqr or neutral if we wanted to delay the passage to the "nuetral" HDR color here, possibly meaning either more or less saturated shadow

    // The more we are above mid grey, the more we restore the original hue, but from the "halved" tonemapped color,
    // so theren't no weird hue shift or desaturation from strong highlights.
    float tonemapHalveScale = lerp(1.0, lerp(0.667, 1.0, saturate((LumaSettings.GameSettings.HDRHighlightsHuePreservation - 0.75) / (1.0 - 0.75))) * (debug ? DVS2 : 1.0), sqrt(maxMidGrayProgress)); // Lower seems to break gradients. The value is fixed though the optimal value might depend by game or by scene.
    float3 hueSourceTonemappedColor = DecodeLUTOutput(SampleLUTColor(EncodeLUTInput(originalHDRColor * tonemapHalveScale), sourceSize).rgb) / tonemapHalveScale;
    //hueSourceTonemappedColor = lerp(upgradedColor.rgb, hueSourceTonemappedColor, sqrt(maxMidGrayProgress) /*sqrt(saturate(upgradedColor.rgb))*/); // We'd do the same lerp twice, we already do it above. Also it's probably bad to do it by channel.
    float hueRestorationAmount = LumaSettings.GameSettings.HDRHighlightsHuePreservation;
    float shadowChrominanceRestorationAmount = 1.0 - sqrt(maxMidGrayProgress); // We always do it to improve blends and preserve chrominance in shadow
    remappedHDRColor = RestoreHueAndChrominance(remappedHDRColor, hueSourceTonemappedColor, hueRestorationAmount, shadowChrominanceRestorationAmount);

    // The more we are above mid grey, the more we restore the original chrominance (saturation),
    // but as we reach 1, we lower the restoration intensity, because in SDR highlights often coverge to white (too much).
    // We don't go too high to leave enough HDR "saturation" on highlights.
    float maxHighlightsDiscoloration = LumaSettings.GameSettings.HDRHighlightsChrominancePreservation;
    remappedHDRColor = RestoreHueAndChrominance(remappedHDRColor, upgradedColor.rgb, 0.0, sqrt(maxMidGrayToWhiteProgress) * maxHighlightsDiscoloration);

    remappedHDRColor = lerp(originalRemappedHDRColor, remappedHDRColor, colorGradingIntensity);

#if 0 // Blend with "upgradedColor.rgb" already handled above, though some shadow seems to break here (likely UCS problems), so ... blend again instead!!!
    upgradedColor = remappedHDRColor;
#elif 1 // Uniform blend
    upgradedColor = lerp(upgradedColor.rgb, remappedHDRColor, sqr(maxMidGrayProgress)); // Do a square to further delay the transition to the HDR color
#else // Per channel blend used to look better, but it breaks gradients given that we operated with UCS
    upgradedColor = lerp(upgradedColor.rgb, remappedHDRColor, sqr(midGrayProgress));
#endif

#else // Bad implementation: this will create steps as the LUT's tonemapper isn't fully per channel, find the mid grey in/out for red/green/magenta/yellow etc, and then blend to the closest ones based on the current color cube
    
    upgradedColor = upgradedColor.rgb >= midGrayOut ? remappedHDRColor : upgradedColor.rgb;
    
#endif
  }

#else // Untonemapped

  upgradedColor = originalHDRColor;

#endif

  if (LumaSettings.DisplayMode == 1)
  {
    upgradedColor = Saturation(upgradedColor, LumaSettings.GameSettings.HDRChrominance);

#if LEGACY_HDR_TONEMAP_TYPE == 2
    const float paperWhite = LumaSettings.GamePaperWhiteNits / sRGB_WhiteLevelNits;
    const float peakWhite = LumaSettings.PeakWhiteNits / sRGB_WhiteLevelNits;
    DICESettings settings = DefaultDICESettings(DICE_TYPE_BY_CHANNEL_PQ);
    upgradedColor = DICETonemap(upgradedColor * paperWhite, peakWhite, settings) / paperWhite;
#endif
  }

  upgradedColor.rgb = EncodeLUTOutput(upgradedColor.rgb);

#if LEGACY_HDR_TONEMAP_TYPE == 2
  // Restore part of the original LUT if there's a fade ongoing, we don't want highlights/edges to cut through the fade.
  // We arguably do this in encoded space as the ratio was calculated for perceptual blends (hue blends barely matter here).
  upgradedColor.rgb = lerp(upgradedColor.rgb, originalLUTEncodedColor.rgb, flattenedLUTAmount);
#endif

#if DIMENSIONS_2D
  targetLUT[pixelPos2D.xy] = PrepareOutputForStorage(float4(upgradedColor, originalLUTEncodedColor.a));
#else
  targetLUT[pixelPos.xyz] = PrepareOutputForStorage(float4(upgradedColor, originalLUTEncodedColor.a));
#endif
}