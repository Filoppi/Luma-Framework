// Luma: BioShock 1 and 2 Remastered. Reuse the depth and camera constants bound for fog.
#include "Includes/Common.hlsl"

#if XE_GTAO_APPLY_PS
Texture2D<float2> visibility : register(t0);

float4 apply_ps(float4 position : SV_Position) : SV_Target
{
   // Luma: Multiply the lit scene by visibility. The blend state preserves scene alpha.
   float ao = visibility.Load(int3(position.xy, 0)).x;
   return lerp(1.0, ao, saturate(LumaSettings.GameSettings.XeGTAOIntensity)).xxxx;
}
#else
cbuffer Fog : register(b0)
{
#if GAME_BIOSHOCK == 1
   // Luma: The original column-major float4x3 is transposed here to match BS2.
   row_major float3x4 screenDataToCamera : packoffset(c3);
   float2 wToZScaleAndBias : packoffset(c7);
#elif GAME_BIOSHOCK == 2
   row_major float3x4 screenDataToCamera : packoffset(c4);
   float3 wToZScaleAndBias : packoffset(c8);
#endif
}

float XeGTAO_ScreenSpaceToViewSpaceDepth(float depth)
{
#if GAME_BIOSHOCK == 2
   // Luma: Match the extra depth scale in the BS2 fog shader.
   if (depth < 0.01)
      depth *= wToZScaleAndBias.z;
#endif
   // Luma: Keep the far plane finite even with an infinite projection.
   return clamp(abs(wToZScaleAndBias.y) / max(abs(depth - wToZScaleAndBias.x), 1e-8), 1e-4, 1e6);
}

// Luma: Fog reconstructs the camera position from (u * Z, v * Z, Z, 1).
// The lengths of the first two columns give the actual view extent at unit depth, including ultrawide.
static const float2 viewExtent = float2(length(screenDataToCamera._m00_m10_m20), -length(screenDataToCamera._m01_m11_m21));
#define NDC_TO_VIEW_MUL viewExtent
#define NDC_TO_VIEW_ADD (-0.5 * viewExtent)
#define XE_GTAO_GENERATE_NORMALS 1
#define XE_GTAO_USE_MAX_DEPTH_MIPS 0 // Luma: Keep the same depth filter when comparing GTAO and VBAO.
#define XE_GTAO_NORMALIZE_VISIBILITY 1
#define XE_GTAO_PIXEL_SIZE_FROM_SOURCE 1
#define FinalValuePowerRT 1.0
#define RadiusOverrideRT LumaSettings.GameSettings.XeGTAORadius
#define NoiseIndexRT 0.0
#define DebugViewRT 0.0
#define XE_GTAO_ADJUST_SCREENSPACE_RADIUS(radius) radius = min(radius, 0.25 / VIEWPORT_PIXEL_SIZE.y);
// Luma: Fade out subpixel occluders and leave the far plane untouched.
#define XE_GTAO_ADJUST_VISIBILITY(visibility, viewspaceZ) visibility = lerp(1.0, visibility, saturate(screenspaceRadius - 1.0));
#define XE_GTAO_FINAL_OUTPUT_TYPE unorm float2
#define XE_GTAO_ENCODE_FINAL(v) float2(v, 0.0)
#include "../Includes/XeGTAO.hlsl"
#endif
