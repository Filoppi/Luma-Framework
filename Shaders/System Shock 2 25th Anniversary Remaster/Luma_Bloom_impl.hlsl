// System Shock 2: 25th Anniversary Remaster - Luma Bloom (core "DrawBloom" pyramid). Input: the final composite's scene, decoded to linear and
// Karis averaged ("Luma_SS2_BloomSource"). The default threshold 0.45 is the game's Dark bloom threshold (0.7, gamma space) in linear.

// clang-format off
#include "Includes/Common.hlsl" // Game-local: pulls GameCBuffers (LumaSettings, bound by main.cpp before "DrawBloom", which owns b11)
// clang-format on

#include "../Includes/CInfinityRolloff.hlsl"

// Bloom from what the player will see: roll the input off to the display peak first (the final composite's curve, by max channel).
// Unbounded sources (object lighting overflowing to 30x paper white) otherwise made a halo brighter than paper white hugging their silhouette.
// In SDR, the display clips at 1, so does the input (like vanilla's 8 bit buffers).
float3 SS2BloomInput(float3 color)
{
	color = max(color, 0.0);
	if (LumaSettings.DisplayMode != 1) // With the SDR Tonemap option, its per channel rolloff ("SDRTonemap()" in HDR.hlsl, mirrored)
		return LumaSettings.GameSettings.SDRTonemap > 0.0 ? Tonemap::CInfinityRollOff::Apply(color, (float3)1.0, (float3)0.8, 1.0) : min(color, 1.0);
	const float peak = max(LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits, 1.001);
	return Tonemap::CInfinityRollOff::MaxChannel(color, peak, 1.0, max(LumaSettings.GameSettings.ShoulderStrength, 0.01));
}

#define LUMA_BLOOM_THRESHOLD_FUNCTION(color) luma_bloom_threshold(SS2BloomInput(color))

#define LUMA_BLOOM_THRESHOLD_SOFT_THRESHOLD max(0.01, LumaSettings.GameSettings.LumaBloomThreshold)
#define LUMA_BLOOM_THRESHOLD_KNEE_HEIGHT (LUMA_BLOOM_THRESHOLD_SOFT_THRESHOLD * 0.2) // Must stay below the threshold at any slider value

#include "../Includes/Bloom.hlsl"
