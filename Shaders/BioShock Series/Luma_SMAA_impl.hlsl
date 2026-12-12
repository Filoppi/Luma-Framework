// SMAA implementation
// See Demo for the reference https://github.com/iryoku/smaa

#include "Includes/Common.hlsl"

cbuffer SMAAMetrics : register(b1)
{
   float4 sceneMetrics;
}

#define SMAA_RT_METRICS sceneMetrics
// Only edge thresholds use signed gamma. Neighborhood blending reads and writes the linear scene.
#define SMAA_COLOR_EDGE_SAMPLE(tex, uv) linear_to_gamma(SMAASamplePoint(tex, uv).rgb, GCT_MIRROR)
#define SMAA_PRESET_ULTRA
#define SMAA_PREDICATION       1
#define SMAA_PREDICATION_RELATIVE_DEPTH(z) (1.0 - (z)) // Luma: Forward Z, far plane at approximately infinity.
#define SMAAGather(tex, coord) tex.Gather(LinearSampler, coord, 0)
#include "../Includes/SMAA_Passes.hlsl"
