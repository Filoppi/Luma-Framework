// Batman The Telltale Series - emissive boost for glowing materials.
// Scales scene color by LumaSettings.GameSettings.EmissiveBoost where the game's per material bloom glow mask is high (neon).
// Uniform scale, so hue is preserved. Returns color unchanged in SDR or when EmissiveBoost <= 1.

#ifndef BATMAN_EMISSIVE_BOOST_HLSL
#define BATMAN_EMISSIVE_BOOST_HLSL

#ifndef EMISSIVE_MASK_START
#define EMISSIVE_MASK_START 0.15
#endif
#ifndef EMISSIVE_MASK_END
#define EMISSIVE_MASK_END 0.5
#endif
#ifndef EMISSIVE_LUMA_START
#define EMISSIVE_LUMA_START 0.1
#endif
#ifndef EMISSIVE_LUMA_END
#define EMISSIVE_LUMA_END 0.5
#endif
// Dynamic boost: the boost is exactly EmissiveBoost at the reference neon brightness (1.5, the Auto mode's reference) and scales by (ref / brightness)^power,
// so dim emissives get more and bright ones less. Output stays monotonic in brightness (out ~ brightness^(1 - power)), so no emissive overtakes a brighter one.
#ifndef EMISSIVE_DYNAMIC_REFERENCE
#define EMISSIVE_DYNAMIC_REFERENCE 1.5
#endif
#ifndef EMISSIVE_DYNAMIC_POWER
#define EMISSIVE_DYNAMIC_POWER 0.2
#endif

float3 ApplyEmissiveBoost(float3 color, float mask)
{
  if (LumaSettings.DisplayMode != 1 || LumaSettings.GameSettings.EmissiveBoost <= 1.0)
  {
    return color;
  }
  float maxChannel = max(color.x, max(color.y, color.z));
  float w = smoothstep(EMISSIVE_MASK_START, EMISSIVE_MASK_END, mask) * smoothstep(EMISSIVE_LUMA_START, EMISSIVE_LUMA_END, maxChannel);
  float boost = max(LumaSettings.GameSettings.EmissiveBoost * pow(EMISSIVE_DYNAMIC_REFERENCE / max(maxChannel, EMISSIVE_LUMA_START), EMISSIVE_DYNAMIC_POWER), 1.0);
  return color * (1.0 + (boost - 1.0) * w);
}

#endif // BATMAN_EMISSIVE_BOOST_HLSL
