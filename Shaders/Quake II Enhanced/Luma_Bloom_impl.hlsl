// clang-format off
#include "Includes/Common.hlsl"
// clang-format on

#include "Includes/SDRTonemap.hlsl"

float3 Q2BloomInput(float3 color)
{
	color = max(color, 0.0);
	if (LumaSettings.DisplayMode != 1)
		return SDRTonemapActive() ? SDRTonemap(color) : min(color, 1.0);
	return color;
}

#define LUMA_BLOOM_THRESHOLD_FUNCTION(color) luma_bloom_threshold(Q2BloomInput(color))
#define LUMA_BLOOM_THRESHOLD_SOFT_THRESHOLD max(0.01, LumaSettings.GameSettings.LumaBloomThreshold)
#define LUMA_BLOOM_THRESHOLD_KNEE_HEIGHT (LUMA_BLOOM_THRESHOLD_SOFT_THRESHOLD * 0.2)

#include "../Includes/Bloom.hlsl"
