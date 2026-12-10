#ifndef SS2_DEV_FLAGS_HLSL
#define SS2_DEV_FLAGS_HLSL

// "LumaSettings.GameSettings.DevBypassFlags" bits (development A/B only, always 0 in release builds)
// Bits 0 and 3 unused
#define SS2_BYPASS_HIGHLIGHT_ROLLOFF (1u << 1)
#define SS2_BYPASS_BLOOM_CLAMP (1u << 2)
#define SS2_BYPASS_SMAA_HDR (1u << 4)
#define SS2_DEBUG_SHOW_BOOSTS (1u << 5) // Not a bypass: tints the scene by the boost mask
#define SS2_BYPASS_BLOOM_UNBOOSTED_SOURCE (1u << 6) // Read by main.cpp: Luma Bloom sees the boosts above SDR white again
#define SS2_BYPASS_HIGHLIGHT_BOOSTS_PEAK_SCALING (1u << 7) // Read by main.cpp: the highlight boosts are the sliders' values on every display again
#define SS2_BYPASS_LAMP_CORE_SHAPING (1u << 8) // The lamp highlights rise by the texel's own brightness only again (flat white cores stay flat)
#define SS2_BYPASS_LAMP_CORE_TINT (1u << 9) // The lamp highlights keep the color of their own texel as they rise (no tint from their surroundings)
#define SS2_BYPASS_LAMP_LINEAR_ADD (1u << 10) // The boosted lamp light is added to the lit part in gamma space again (overshoots the sliders)
#define SS2_BYPASS_MB_HUE_CORRECTION (1u << 11) // Hue and saturation correction in Oklab towards the hard clipped color again
#define SS2_BYPASS_HDR10_DITHERING (1u << 12) // No 10 bit dithering of the HDR10 output

bool IsBypassed(uint flag)
{
#if DEVELOPMENT
	return (LumaSettings.GameSettings.DevBypassFlags & flag) != 0;
#else
	return false;
#endif
}

#endif // SS2_DEV_FLAGS_HLSL
