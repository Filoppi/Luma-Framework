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
#else // Luma: Original Oklab lightness correction. Looks best.
  // Restore the fogged lightness with distance while keeping the fog's hue and chroma.
  float3 backgroundOklab = Oklab::linear_srgb_to_oklab(background);
  const float3 foggedOklab = Oklab::linear_srgb_to_oklab(fogged);
  backgroundOklab.x = lerp(backgroundOklab.x, foggedOklab.x, pow(saturate(depth), 33.333));
  const float3 corrected = RestoreHueAndChrominance(Oklab::oklab_to_linear_srgb(backgroundOklab), fogged, 1.0, 1.0); // TODO: gamut map back to BT.2020
  return lerp(fogged, corrected, LumaSettings.GameSettings.FogCorrectionIntensity);
#endif
}