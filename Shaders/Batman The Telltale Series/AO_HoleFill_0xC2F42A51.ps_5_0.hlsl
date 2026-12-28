// Batman The Telltale Series - game AO hole fill 0xC2F42A51.
// Faithful translation of the dump (verified with RENDER_SCALE_PATCH 0). Picks, for each output pixel, a texel of the tiled AO atlas (pixel = floor(v0 * size), the tile from its fraction).
// Render scale (RENDER_SCALE_PATCH 1): the pass draws in the top left and scales the pixel indices to the sub-rect (the atlas itself is not sub-rect clamped).

#include "Includes/Common.hlsl"
#include "Includes/RenderScaleAO.hlsl"

cbuffer cb0 : register(b0)
{
  float4 cb0[5];
}

SamplerState s0 : register(s0);
Texture2D<float4> t0 : register(t0);

void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float4 r0;
  r0.xy = RS_SC2(v0.xy) * cb0[3].zw;
  r0.xy = floor(r0.xy);
  r0.xy = r0.xy * 0.25;
  r0.xy = fmod(r0.xy, 1.0);
  r0.xy = r0.xy * cb0[4].zw;
  r0.zw = RS_SC2(v0.xy) * cb0[4].zw;
  r0.zw = floor(r0.zw);
  r0.xy = r0.xy * 4.0 + r0.zw;
  r0.xy = r0.xy + 0.5;
  r0.xy = r0.xy * cb0[3].xy;
  o0.xyzw = t0.SampleLevel(s0, r0.xy, 0, int2(0, 0)).xyzw;
}
