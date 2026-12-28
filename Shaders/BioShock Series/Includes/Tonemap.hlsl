#include "Common.hlsl"
#include "../../Includes/DICE.hlsl"
#include "../../Includes/Reinhard.hlsl"
#include "../../Includes/Spectre.hlsl"

// This is exclusively for BS2
#if GAME_BIOSHOCK != 2
#undef DEFAULT_GAMMA_RAMP_EMULATION_MODE
#define DEFAULT_GAMMA_RAMP_EMULATION_MODE 0
#endif

// Brings a color within the peak by its max channel (keeping its hue), in the display's color space (BT.2020 in HDR, BT.709 in SDR).
// Max channels below "shoulderStart" (relative to the peak) are untouched, the rest is compressed to the peak. At 1, it's a plain division by the max channel.
// "displayGamma" converts the color to the linear space it will be displayed in (1 if it already is).
float3 CompressToPeakByMaxChannel(float3 color, float relativePeak, float shoulderStart = 1.0, float displayGamma = 1.0)
{
  float3 displayColor = gamma_to_linear(color, GCT_MIRROR, displayGamma);
  if (LumaSettings.DisplayMode == 1)
    displayColor = BT709_To_BT2020(displayColor);
  const float colorMax = max3(displayColor);
  const float compressionStart = relativePeak * shoulderStart;
  if (colorMax <= compressionStart)
    return color;
  float compressedMax = relativePeak;
  if (shoulderStart < 1.0) // Note: unused. We can probably delete this.
    compressedMax = Reinhard::ReinhardAdvanced(colorMax, compressionStart, FLT_MAX, relativePeak).x;
  return color * pow(compressedMax / colorMax, 1.0 / displayGamma); // The same scale, in the color's space
}

// BioShock 1 and BioShock 2
// "displayMap" maps the scene to the display (clipping or tonemapping, HDR boost, gamma ramp), "scaleUI" scales it for the UI brightness, so the two can run at different times.
float3 BioShockTonemap(float3 o0, bool forceVanillaSDR, bool linearInOut = false, float gamma = 2.2, bool displayMap = true, bool scaleUI = true)
{
// In vanilla this would have happened in the actual TM shader, and all later passes would clipped too (so multiple stacked layers of clipping), but this should be similar enough, even if slightly better
#if TONEMAP_TYPE == 0
  if (displayMap)
    o0.rgb = saturate(o0.rgb);
#endif

#if TONEMAP_TYPE >= 1 || UI_DRAW_TYPE == 2 || DEFAULT_GAMMA_RAMP_EMULATION_MODE > 0
  if (!linearInOut)
    o0.rgb = gamma_to_linear(o0.rgb, GCT_MIRROR, gamma);

#if ENABLE_HDR_BOOST && TONEMAP_TYPE >= 1 // The game doesn't have many bright highlights, the dynamic range is relatively low, this helps alleviate that
  if (displayMap && LumaSettings.DisplayMode == 1 && !forceVanillaSDR)
  {
    float normalizationPoint = 0.025; // Found empyrically
    float fakeHDRIntensity = 0.08;
    float saturationBoost = 0.25;
    o0.rgb = BT2020_To_BT709(FakeHDR(BT709_To_BT2020(o0.rgb), normalizationPoint, fakeHDRIntensity, saturationBoost, 0, CS_BT2020));
  }
#endif
  
#if DEFAULT_GAMMA_RAMP_EMULATION_MODE > 0 // TODO: apply this on UI too? Not a big deal...
  if (displayMap)
  {
  // Apply an approximation of the gamma ramp the game came with (the game defaulted to a secondary gamma of 1.2, making everything brighter). Theoretically this was applied on gamma space images, but the math result is the same is linear too.
#if DEFAULT_GAMMA_RAMP_EMULATION_MODE >= 2 // Vanilla like, per channel (decreases saturation given that it brightnes up values)
    o0.rgb = pow(abs(o0.rgb), 1.0 / 1.2) * Sign_Fast(o0.rgb);
#else // Do this by luminance to avoid crushing channels and shifting hues (desaturating)
    o0.rgb = RestoreLuminance(o0.rgb, pow(max(GetLuminance(o0.rgb), 0.0), 1.0 / 1.2));
#endif // DEFAULT_GAMMA_RAMP_EMULATION_MODE >= 2
  }
#endif // DEFAULT_GAMMA_RAMP_EMULATION_MODE > 0

#if TONEMAP_TYPE >= 1 // The game does quite a few passes between the actual "tonemap" shader and FXAA, so tonemap here to avoid going beyond the peak etc
  const float relativePeak = LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits; 
  if (displayMap)
  {
    // DICE doesn't look good in SDR so fall back on Reinhard
    if (forceVanillaSDR)
      o0.rgb = saturate(o0.rgb);
#if TONEMAP_TYPE == 1
    else if (LumaSettings.DisplayMode == 1) // TODO: unify SDR and HDR tonemappers?
    {
#if 1
      float3 sdrOutput = Reinhard::ReinhardAdvanced(o0.rgb, 0.5, FLT_MAX, relativePeak); // Fake SDR tonemap
#else
      float3 sdrOutput = saturate(o0.rgb);
#endif

      bool perChannel = true;
      DICESettings settings = DefaultDICESettings(perChannel ? DICE_TYPE_BY_CHANNEL_PQ : DICE_TYPE_BY_LUMINANCE_PQ_CORRECT_CHANNELS_BEYOND_PEAK_WHITE); // In BT.2020
      o0.rgb = DICETonemap(o0.rgb, relativePeak, settings);

#if 0 // Doesn't look good given SDR was raw clipped. Bad gradients. Even with the fake tonemap to SDR it's unnecessary.
      // Restore part of the SDR clipped hue, highlights can have weird colors otherwise
      float restoration = 1.0 - rcp(relativePeak);
      //restoration *= DVS1;
      if (restoration > 0.0)
      {
        // Fade both weights before Spectre skips hue and chroma restoration on grays, which would break gradients.
        const float sdrMax = max3(sdrOutput);
        const float sdrSaturation = (sdrMax - min3(sdrOutput)) / max(sdrMax, 1e-6);
        const float restorationWeight = smoothstep(0.005, 0.05, sdrSaturation);
        restoration *= restorationWeight;
        static const float hueRestore = 0.333; // Breaks highlights due to clipping
        static const float chromaRestore = 0.2;
        o0.rgb = Spectre::RestoreHueChromaLuminanceRGB(0, sdrOutput, o0.rgb, true, hueRestore * restoration, chromaRestore * restoration, 0.0);
      }
#endif
    }
    else
    {
      // Don't tonemap below 0.5 in SDR (as opposed to "MidGray", even if 0.5 is meaningless in linear), to preserve an identical look on shadow as vanilla (saturated), and to avoid desaturation on highlights (the game was raw clippied)
      float shoulderStart = 0.5;
      o0.rgb = Reinhard::ReinhardAdvanced(o0.rgb, shoulderStart, FLT_MAX, relativePeak);
    }
#endif
  }
#endif

#if UI_DRAW_TYPE == 2 // Scale by the inverse of the relative UI brightness so we can draw the UI at brightness 1x and then multiply it back to its intended range
  if (scaleUI)
    o0.rgb *= LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits;
#endif

  if (!linearInOut)
    o0.rgb = linear_to_gamma(o0.rgb, GCT_MIRROR, gamma);
#endif // TONEMAP_TYPE >= 1 || UI_DRAW_TYPE == 2 || DEFAULT_GAMMA_RAMP_EMULATION_MODE > 0

  return o0;
}