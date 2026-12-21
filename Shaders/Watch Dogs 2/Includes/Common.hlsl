// Always include this instead of the global "Common.hlsl" if you made any changes to the game shaders/cbuffers

// Define the game custom cbuffer structs
#include "GameCBuffers.hlsl"
// Global common
#include "../../Includes/Common.hlsl"
// Game specific settings
#include "Settings.hlsl"

static float WD2AcesHillPow = 0.822222173;

// Camera jitter is in render pixels with Y pointing up. UVs point down.
float2 GetSceneJitterPixels()
{
#if ENABLE_LUMA
  return LumaData.GameData.CurrJitters * float2(1.0, -1.0);
#else
  return 0.0;
#endif
}

float2 GetDownscaleJitterPixels()
{
#if LUMA_SUPER_RESOLUTION_PLACEMENT == 1
  // Both the current render-resolution resolve and an early upscale leave scene color stable.
  if (LumaSettings.SRType != 0)
    return 0.0;
#endif
  return GetSceneJitterPixels();
}
