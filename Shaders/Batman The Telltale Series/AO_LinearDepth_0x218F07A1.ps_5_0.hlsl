// Batman The Telltale Series - game AO, linear depth 0x218F07A1.
// Faithful translation of the dump (verified with RENDER_SCALE_PATCH 0). Takes the scene depth to a linear depth (scale / (depth - bias)).
// Render scale (RENDER_SCALE_PATCH 1): the scene depth only fills the top left of its target, so it is sampled with scaled, clamped UVs (see "Includes/RenderScaleAO.hlsl").

#include "Includes/Common.hlsl"
#include "Includes/RenderScaleAO.hlsl"

cbuffer cb0 : register(b0)
{
  float4 cb0[8];
}

SamplerState s0 : register(s0);
Texture2D<float4> t0 : register(t0);

void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float4 r0;
  r0.x = t0.Sample(s0, RS_UV(v0.xy)).x;
  r0.x = r0.x + -cb0[7].x;
  o0.xyzw = cb0[7].yyyy / r0.xxxx;
}
