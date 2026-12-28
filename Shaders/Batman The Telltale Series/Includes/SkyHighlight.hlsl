// Highlight expansion shared by the sky backdrop (Sky_0xB15DACF2) and the Season 2 moon (Moon_0xC3C635AA).
// Expands the brightest texels (max channel above SKY_EXPAND_KNEE) toward SkyHighlightBoost paper whites with a smooth, hue preserving curve.
// Needs Includes/Common.hlsl (LumaSettings, LumaData) included first.

#ifndef SKY_EXPAND_KNEE
#define SKY_EXPAND_KNEE 0.6
#endif
// Must stay <= EMISSIVE_MASK_START (0.15, Includes/EmissiveBoost.hlsl), otherwise the Emissive Boost boosts the moon a second time.
#ifndef SKY_GLOW_MASK
#define SKY_GLOW_MASK 0.15
#endif

// HDR only, scene draws only (SkyExpand: before the bloom prefilter, menu backdrops after it are left alone), and the setting must be active
bool SkyHighlightActive()
{
  return LumaSettings.DisplayMode == 1 && LumaData.GameData.SkyExpand > 0.5 && LumaSettings.GameSettings.SkyHighlightBoost > 1.0;
}

// Expands color in place, returns e (0..1, how far into the highlight range the pixel is) for the glow mask
float SkyHighlightExpand(inout float3 color)
{
  float peak = max(max(color.x, color.y), color.z);
  float e = saturate((peak - SKY_EXPAND_KNEE) / (1.0 - SKY_EXPAND_KNEE));
  float scale = 1.0 + (LumaSettings.GameSettings.SkyHighlightBoost - 1.0) * e * e;
  color *= scale;
  return e;
}
