// System Shock 2: 25th Anniversary Remaster - Luma Bloom (core "DrawBloom" pyramid). Input: the final composite's scene, decoded to linear and
// Karis averaged ("Luma_SS2_BloomSource"). The default threshold 0.45 is the game's Dark bloom threshold (0.7, gamma space) in linear.

// clang-format off
#include "Includes/Common.hlsl" // Game-local: pulls GameCBuffers (LumaSettings, bound by main.cpp before "DrawBloom", which owns b11)
// clang-format on

#include "Includes/SDRTonemap.hlsl" // "SDRTonemapActive()" and "SDRTonemap()", shared with the final composite

// Bloom input: scene referred in HDR (Prism maps the final composite to the display). In SDR, the display clips at 1, so does the input (like vanilla's 8 bit buffers).
float3 SS2BloomInput(float3 color)
{
	color = max(color, 0.0);
	if (LumaSettings.DisplayMode != 1) // With the SDR Tonemap option, its per channel rolloff
		return SDRTonemapActive() ? SDRTonemap(color) : min(color, 1.0);
	return color;
}

#define LUMA_BLOOM_THRESHOLD_FUNCTION(color) luma_bloom_threshold(SS2BloomInput(color))

#define LUMA_BLOOM_THRESHOLD_SOFT_THRESHOLD max(0.01, LumaSettings.GameSettings.LumaBloomThreshold)
#define LUMA_BLOOM_THRESHOLD_KNEE_HEIGHT (LUMA_BLOOM_THRESHOLD_SOFT_THRESHOLD * 0.2) // Must stay below the threshold at any slider value

#include "../Includes/Bloom.hlsl"
