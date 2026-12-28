// Batman The Telltale Series - game AO depth aware blur: 0xAEC16EDD (horizontal, 7 taps) / 0x599DE4AE (vertical, 7 taps, last pass of the chain, writes 1 - AO)
// and the season 2 variants 0xA98BCDD8 (horizontal, 5 taps) / 0x1CB820FD (vertical, 5 taps). The taps are along x (the H ones) or y (the V ones), as the disassembly shows.
// Faithful translations of the dumps (verified per hash with RENDER_SCALE_PATCH 0). The packed depth (xy) and AO (w) are read, the weights fall off with the depth difference.
// Render scale (RENDER_SCALE_PATCH 1): the pass draws in the top left; u0 is the texture UV in the sub-rect, the tap offsets (cb0 texel steps) stay in texels of the target,
// and every read is clamped to the sub-rect (see "Includes/RenderScaleAO.hlsl"). The vertical pass is drawn 1 texel larger (guard) so the bilinear reads of the lit shaders at the
// sub-rect's right / bottom edge find defined values.

#include "Includes/Common.hlsl"
#include "Includes/RenderScaleAO.hlsl"

cbuffer cb0 : register(b0)
{
  float4 cb0[14];
}

SamplerState s0 : register(s0);
Texture2D<float4> t0 : register(t0);

#if _AEC16EDD // H, 7 taps
void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float2 u0 = RS_SC2(v0.xy);
  float4 r0, r1, r2, r3;
  r0.yw = float2(-0.0, 0.0);
  r1.x = cb0[6].z + -1.0;
  r0.x = -r1.x;
  r0.xy = r0.xy + u0.xy;
  r1.yzw = t0.SampleLevel(s0, RS_CL(r0.xy), 0, int2(0, 0)).xyw;
  r0.x = r1.z * 0.003922 + r1.y;
  r2.xyz = t0.SampleLevel(s0, RS_CL(u0.xy), 0, int2(0, 0)).xyw;
  r0.y = r2.y * 0.003922 + r2.x;
  r0.x = -r0.y + r0.x;
  r0.x = r0.x * cb0[8].z;
  r0.x = r0.x * cb0[13].w;
  r0.x = -r0.x * r0.x + -0.125;
  r0.x = exp2(r0.x);
  r1.y = r0.x * r1.w + r2.z;
  r0.x = r0.x + 1.0;
  o0.xy = r2.xy;
  r0.z = r1.x * -2.0;
  r0.zw = r0.zw + u0.xy;
  r2.xyz = t0.SampleLevel(s0, RS_CL(r0.zw), 0, int2(0, 0)).xyw;
  r0.z = r2.y * 0.003922 + r2.x;
  r0.z = -r0.y + r0.z;
  r0.z = r0.z * cb0[8].z;
  r0.z = r0.z * cb0[13].w;
  r0.z = -r0.z * r0.z + -0.5;
  r0.z = exp2(r0.z);
  r0.w = r0.z * r2.z + r1.y;
  r0.x = r0.z + r0.x;
  r2.yw = 0.0;
  r2.xz = r1.xx * float2(-3.5, 2.0);
  r2.xyzw = r2.xyzw + u0.xyxy;
  r1.yzw = t0.SampleLevel(s0, RS_CL(r2.xy), 0, int2(0, 0)).xyw;
  r2.xyz = t0.SampleLevel(s0, RS_CL(r2.zw), 0, int2(0, 0)).xyw;
  r0.z = r1.z * 0.003922 + r1.y;
  r0.z = -r0.y + r0.z;
  r0.z = r0.z * cb0[8].z;
  r0.z = r0.z * cb0[13].w;
  r0.z = -r0.z * r0.z + -1.125;
  r0.z = exp2(r0.z);
  r0.w = r0.z * r1.w + r0.w;
  r0.x = r0.z + r0.x;
  r3.x = r1.x + u0.x;
  r1.x = r1.x * 3.5;
  r3.y = u0.y;
  r3.xyz = t0.SampleLevel(s0, RS_CL(r3.xy), 0, int2(0, 0)).xyw;
  r0.z = r3.y * 0.003922 + r3.x;
  r0.z = -r0.y + r0.z;
  r0.z = r0.z * cb0[8].z;
  r0.z = r0.z * cb0[13].w;
  r0.z = -r0.z * r0.z + -0.125;
  r0.z = exp2(r0.z);
  r0.w = r0.z * r3.z + r0.w;
  r0.x = r0.z + r0.x;
  r0.z = r2.y * 0.003922 + r2.x;
  r0.z = -r0.y + r0.z;
  r0.z = r0.z * cb0[8].z;
  r0.z = r0.z * cb0[13].w;
  r0.z = -r0.z * r0.z + -0.5;
  r0.z = exp2(r0.z);
  r0.w = r0.z * r2.z + r0.w;
  r0.x = r0.z + r0.x;
  r1.y = 0.0;
  r1.xy = r1.xy + u0.xy;
  r1.xyz = t0.SampleLevel(s0, RS_CL(r1.xy), 0, int2(0, 0)).xyw;
  r0.z = r1.y * 0.003922 + r1.x;
  r0.y = -r0.y + r0.z;
  r0.y = r0.y * cb0[8].z;
  r0.y = r0.y * cb0[13].w;
  r0.y = -r0.y * r0.y + -1.125;
  r0.y = exp2(r0.y);
  r0.z = r0.y * r1.z + r0.w;
  r0.x = r0.y + r0.x;
  o0.w = r0.z / r0.x;
  o0.z = 1.0;
}
#elif _599DE4AE // V, 7 taps
void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float2 u0 = RS_SC2(v0.xy);
  float4 r0, r1, r2, r3;
  r0.xz = float2(-0.0, 0.0);
  r1.x = cb0[7].w + -1.0;
  r0.y = -r1.x;
  r0.xy = r0.xy + u0.xy;
  r1.yzw = t0.SampleLevel(s0, RS_CL(r0.xy), 0, int2(0, 0)).xyw;
  r0.x = r1.z * 0.003922 + r1.y;
  r2.xyz = t0.SampleLevel(s0, RS_CL(u0.xy), 0, int2(0, 0)).xyw;
  r0.y = r2.y * 0.003922 + r2.x;
  r0.x = -r0.y + r0.x;
  r0.x = r0.x * cb0[8].z;
  r0.x = r0.x * cb0[13].w;
  r0.x = -r0.x * r0.x + -0.125;
  r0.x = exp2(r0.x);
  r1.y = r0.x * r1.w + r2.z;
  r0.x = r0.x + 1.0;
  o0.xy = r2.xy;
  r0.w = r1.x * -2.0;
  r0.zw = r0.zw + u0.xy;
  r2.xyz = t0.SampleLevel(s0, RS_CL(r0.zw), 0, int2(0, 0)).xyw;
  r0.z = r2.y * 0.003922 + r2.x;
  r0.z = -r0.y + r0.z;
  r0.z = r0.z * cb0[8].z;
  r0.z = r0.z * cb0[13].w;
  r0.z = -r0.z * r0.z + -0.5;
  r0.z = exp2(r0.z);
  r0.w = r0.z * r2.z + r1.y;
  r0.x = r0.z + r0.x;
  r2.xz = 0.0;
  r2.yw = r1.xx * float2(-3.5, 2.0);
  r2.xyzw = r2.xyzw + u0.xyxy;
  r1.yzw = t0.SampleLevel(s0, RS_CL(r2.xy), 0, int2(0, 0)).xyw;
  r2.xyz = t0.SampleLevel(s0, RS_CL(r2.zw), 0, int2(0, 0)).xyw;
  r0.z = r1.z * 0.003922 + r1.y;
  r0.z = -r0.y + r0.z;
  r0.z = r0.z * cb0[8].z;
  r0.z = r0.z * cb0[13].w;
  r0.z = -r0.z * r0.z + -1.125;
  r0.z = exp2(r0.z);
  r0.w = r0.z * r1.w + r0.w;
  r0.x = r0.z + r0.x;
  r3.y = r1.x + u0.y;
  r1.y = r1.x * 3.5;
  r3.x = u0.x;
  r3.xyz = t0.SampleLevel(s0, RS_CL(r3.xy), 0, int2(0, 0)).xyw;
  r0.z = r3.y * 0.003922 + r3.x;
  r0.z = -r0.y + r0.z;
  r0.z = r0.z * cb0[8].z;
  r0.z = r0.z * cb0[13].w;
  r0.z = -r0.z * r0.z + -0.125;
  r0.z = exp2(r0.z);
  r0.w = r0.z * r3.z + r0.w;
  r0.x = r0.z + r0.x;
  r0.z = r2.y * 0.003922 + r2.x;
  r0.z = -r0.y + r0.z;
  r0.z = r0.z * cb0[8].z;
  r0.z = r0.z * cb0[13].w;
  r0.z = -r0.z * r0.z + -0.5;
  r0.z = exp2(r0.z);
  r0.w = r0.z * r2.z + r0.w;
  r0.x = r0.z + r0.x;
  r1.x = 0.0;
  r1.xy = r1.xy + u0.xy;
  r1.xyz = t0.SampleLevel(s0, RS_CL(r1.xy), 0, int2(0, 0)).xyw;
  r0.z = r1.y * 0.003922 + r1.x;
  r0.y = -r0.y + r0.z;
  r0.y = r0.y * cb0[8].z;
  r0.y = r0.y * cb0[13].w;
  r0.y = -r0.y * r0.y + -1.125;
  r0.y = exp2(r0.y);
  r0.z = r0.y * r1.z + r0.w;
  r0.x = r0.y + r0.x;
  r0.x = r0.z / r0.x;
  o0.w = -r0.x + 1.0;
  o0.z = 1.0;
}
#elif _A98BCDD8 // H, 5 taps (season 2)
void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float2 u0 = RS_SC2(v0.xy);
  float4 r0, r1, r2;
  r0.yw = float2(-0.0, 0.0);
  r1.x = cb0[6].z + -1.0;
  r0.x = -r1.x;
  r0.xy = r0.xy + u0.xy;
  r1.yzw = t0.SampleLevel(s0, RS_CL(r0.xy), 0, int2(0, 0)).xyw;
  r0.x = r1.z * 0.003922 + r1.y;
  r2.xyz = t0.SampleLevel(s0, RS_CL(u0.xy), 0, int2(0, 0)).xyw;
  r0.y = r2.y * 0.003922 + r2.x;
  r0.x = -r0.y + r0.x;
  r0.x = r0.x * cb0[8].z;
  r0.x = r0.x * cb0[13].w;
  r0.x = -r0.x * r0.x + -0.222222;
  r0.x = exp2(r0.x);
  r1.y = r0.x * r1.w + r2.z;
  r0.x = r0.x + 1.0;
  o0.xy = r2.xy;
  r0.z = r1.x * -2.5;
  r0.zw = r0.zw + u0.xy;
  r2.xyz = t0.SampleLevel(s0, RS_CL(r0.zw), 0, int2(0, 0)).xyw;
  r0.z = r2.y * 0.003922 + r2.x;
  r0.z = -r0.y + r0.z;
  r0.z = r0.z * cb0[8].z;
  r0.z = r0.z * cb0[13].w;
  r0.z = -r0.z * r0.z + -0.888889;
  r0.z = exp2(r0.z);
  r0.w = r0.z * r2.z + r1.y;
  r0.x = r0.z + r0.x;
  r2.x = r1.x + u0.x;
  r1.x = r1.x * 2.5;
  r2.y = u0.y;
  r2.xyz = t0.SampleLevel(s0, RS_CL(r2.xy), 0, int2(0, 0)).xyw;
  r0.z = r2.y * 0.003922 + r2.x;
  r0.z = -r0.y + r0.z;
  r0.z = r0.z * cb0[8].z;
  r0.z = r0.z * cb0[13].w;
  r0.z = -r0.z * r0.z + -0.222222;
  r0.z = exp2(r0.z);
  r0.w = r0.z * r2.z + r0.w;
  r0.x = r0.z + r0.x;
  r1.y = 0.0;
  r1.xy = r1.xy + u0.xy;
  r1.xyz = t0.SampleLevel(s0, RS_CL(r1.xy), 0, int2(0, 0)).xyw;
  r0.z = r1.y * 0.003922 + r1.x;
  r0.y = -r0.y + r0.z;
  r0.y = r0.y * cb0[8].z;
  r0.y = r0.y * cb0[13].w;
  r0.y = -r0.y * r0.y + -0.888889;
  r0.y = exp2(r0.y);
  r0.z = r0.y * r1.z + r0.w;
  r0.x = r0.y + r0.x;
  o0.w = r0.z / r0.x;
  o0.z = 1.0;
}
#elif _1CB820FD // V, 5 taps (season 2)
void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float2 u0 = RS_SC2(v0.xy);
  float4 r0, r1, r2;
  r0.xz = float2(-0.0, 0.0);
  r1.x = cb0[7].w + -1.0;
  r0.y = -r1.x;
  r0.xy = r0.xy + u0.xy;
  r1.yzw = t0.SampleLevel(s0, RS_CL(r0.xy), 0, int2(0, 0)).xyw;
  r0.x = r1.z * 0.003922 + r1.y;
  r2.xyz = t0.SampleLevel(s0, RS_CL(u0.xy), 0, int2(0, 0)).xyw;
  r0.y = r2.y * 0.003922 + r2.x;
  r0.x = -r0.y + r0.x;
  r0.x = r0.x * cb0[8].z;
  r0.x = r0.x * cb0[13].w;
  r0.x = -r0.x * r0.x + -0.222222;
  r0.x = exp2(r0.x);
  r1.y = r0.x * r1.w + r2.z;
  r0.x = r0.x + 1.0;
  o0.xy = r2.xy;
  r0.w = r1.x * -2.5;
  r0.zw = r0.zw + u0.xy;
  r2.xyz = t0.SampleLevel(s0, RS_CL(r0.zw), 0, int2(0, 0)).xyw;
  r0.z = r2.y * 0.003922 + r2.x;
  r0.z = -r0.y + r0.z;
  r0.z = r0.z * cb0[8].z;
  r0.z = r0.z * cb0[13].w;
  r0.z = -r0.z * r0.z + -0.888889;
  r0.z = exp2(r0.z);
  r0.w = r0.z * r2.z + r1.y;
  r0.x = r0.z + r0.x;
  r2.y = r1.x + u0.y;
  r1.y = r1.x * 2.5;
  r2.x = u0.x;
  r2.xyz = t0.SampleLevel(s0, RS_CL(r2.xy), 0, int2(0, 0)).xyw;
  r0.z = r2.y * 0.003922 + r2.x;
  r0.z = -r0.y + r0.z;
  r0.z = r0.z * cb0[8].z;
  r0.z = r0.z * cb0[13].w;
  r0.z = -r0.z * r0.z + -0.222222;
  r0.z = exp2(r0.z);
  r0.w = r0.z * r2.z + r0.w;
  r0.x = r0.z + r0.x;
  r1.x = 0.0;
  r1.xy = r1.xy + u0.xy;
  r1.xyz = t0.SampleLevel(s0, RS_CL(r1.xy), 0, int2(0, 0)).xyw;
  r0.z = r1.y * 0.003922 + r1.x;
  r0.y = -r0.y + r0.z;
  r0.y = r0.y * cb0[8].z;
  r0.y = r0.y * cb0[13].w;
  r0.y = -r0.y * r0.y + -0.888889;
  r0.y = exp2(r0.y);
  r0.z = r0.y * r1.z + r0.w;
  r0.x = r0.y + r0.x;
  r0.x = r0.z / r0.x;
  o0.w = -r0.x + 1.0;
  o0.z = 1.0;
}
#endif
