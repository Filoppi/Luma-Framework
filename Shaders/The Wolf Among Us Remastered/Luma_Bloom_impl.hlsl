// The Wolf Among Us Remastered - Luma HDR bloom pyramid (core DrawBloom, via Source/Core "Bloom VS/Prefilter/Downsample/Upsample" registration).
// Input = the scene texture, GAMMA space (the post chain is gamma space), fp16 buffers.
// The threshold is Bloom.hlsl's default luma_bloom_threshold (soft threshold 1.0, knee 0.1, sharpness 3.0).
// Mass Effect's BloomThreshold setting does not exist in this game's GameCBuffers, so no per-game threshold is read here.

// clang-format off
#include "Includes/Common.hlsl" // game-local: pulls GameCBuffers (LumaSettings) before the shared includes
// clang-format on

#define LUMA_BLOOM_THRESHOLD_SOFT_THRESHOLD 1.0
#define LUMA_BLOOM_THRESHOLD_KNEE_HEIGHT 0.1
#define LUMA_BLOOM_THRESHOLD_KNEE_SHARPNESS 3.0

#include "../Includes/Bloom.hlsl"
