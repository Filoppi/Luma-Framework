#include "Common.hlsl"
#include "../../Includes/ColorGradingLUT.hlsl"
#include "../../Includes/Oklab.hlsl"

// fog.rgb is the unpremultiplied fog color, fog.a is its opacity after the intensity adjustment.
float3 CorrectFog(float3 background, float3 fogged, float4 fog, float depth)
{
#if 0 // Luma: Remap positive fog offsets as contrast, like UE's color fades.
  const float correction = LumaSettings.GameSettings.FogCorrectionIntensity * (1.0 - saturate(fog.a));
  return RemapColorOffsetAsContrast(background, fogged - background, correction, MidGray, false, true);
#elif 0 // Luma: Reduce the fog's excess luminance without changing its RGB ratios.
  const float backgroundY = GetLuminance(background);
  const float fogY = GetLuminance(fog.rgb);
  const float excess = saturate(1.0 - backgroundY / max(fogY, 1e-6));
  const float correction = LumaSettings.GameSettings.FogCorrectionIntensity * (1.0 - saturate(fog.a));
  return fogged - fog.rgb * (fog.a * correction * excess);
#elif 1 // Luma: Original Oklab lightness correction. Looks best.
  // Restore the fogged lightness with distance while keeping the fog's hue and chroma.
  float3 backgroundOklab = Oklab::linear_srgb_to_oklab(background);
  const float3 foggedOklab = Oklab::linear_srgb_to_oklab(fogged);
  backgroundOklab.x = lerp(backgroundOklab.x, foggedOklab.x, pow(saturate(depth), 33.333));
  float3 corrected = RestoreHueAndChrominance(Oklab::oklab_to_linear_bt2020(backgroundOklab), BT709_To_BT2020(fogged), 1.0, 1.0, 0.0, FLT_MAX, 0.0, CS_BT2020);
  corrected = BT2020_To_BT709(CorrectOutOfRangeColor(corrected, true, false, 1.0, 1.0, 0.0, CS_BT2020)); // Gamut map to BT.2020 (even if it's stored as scRGB)
  return lerp(fogged, corrected, LumaSettings.GameSettings.FogCorrectionIntensity);
#else // Alternative older version, it's not as accurate to the vanilla fog not as good looking as the oklab version
  float3 correctedColor = RestoreLuminance(fogged.rgb, background.rgb, true);
  float correctionRatio = 1.0 - saturate(GetLuminance(correctedColor) / GetLuminance(fogged.rgb));
  // Re-tint the fog by adding the additive color again, and the restoring the luminance again (there might be a way to do it with simpler math but whatever)
  correctedColor = RestoreLuminance(correctedColor + (fog.rgb * fog.a * pow(correctionRatio, 0.333) * 3.333), correctedColor, true);
  correctedColor = lerp(fogged.rgb, correctedColor, LumaSettings.GameSettings.FogCorrectionIntensity);
  fogged.rgb = lerp(correctedColor, fogged.rgb, pow(depth, 66.666)); // Heuristically found value (hopefully the depth far plane is consistent through the game)
  //fogged.rgb = lerp(GetLuminance(fogged.rgb), fogged.rgb, 1.0 + (1.0 - pow(depth, 33.333)));
  return fogged;
#endif
}