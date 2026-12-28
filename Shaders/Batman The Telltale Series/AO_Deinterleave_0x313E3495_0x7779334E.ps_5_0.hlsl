// Batman The Telltale Series - game AO, deinterleave 0x313E3495 (4 layers, full float4) / 0x7779334E (4 layers, 2 channels).
// Faithful translations of the dumps (verified per hash with RENDER_SCALE_PATCH 0). Each output pixel p reads 4 texels of the linear depth at 4 * p + a layer offset.
// Render scale (RENDER_SCALE_PATCH 1): the pass draws in the top left, so p comes from the scaled viewport coordinate (the source texels are then already inside the
// source's sub-rect), and every read is clamped to it (see "Includes/RenderScaleAO.hlsl").

#include "Includes/Common.hlsl"
#include "Includes/RenderScaleAO.hlsl"

cbuffer cb0 : register(b0)
{
  float4 cb0[11];
}

SamplerState s0 : register(s0);
Texture2D<float4> t0 : register(t0);

#if _313E3495
void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0,
  out float4 o1 : SV_Target1,
  out float4 o2 : SV_Target2,
  out float4 o3 : SV_Target3)
{
  float4 r0, r1;
  r0.xyzw = RS_SC4(v0.xyxy) * cb0[4].zwzw;
  r0.xyzw = floor(r0.xyzw);
  r1.xyzw = r0.zwzw * 4.0 + cb0[9].xyzw;
  r0.xyzw = r0.xyzw * 4.0 + cb0[10].xyzw;
  r0.xyzw = r0.xyzw + 0.5;
  r0.xyzw = r0.xyzw * cb0[3].xyxy;
  r0.xyzw = r0.xyzw * cb0[2].xyxy;
  r1.xyzw = r1.xyzw + 0.5;
  r1.xyzw = r1.xyzw * cb0[3].xyxy;
  r1.xyzw = r1.xyzw * cb0[2].xyxy;
  r1.x = t0.Sample(s0, RS_CL(r1.xy)).x;
  r1.y = t0.Sample(s0, RS_CL(r1.zw)).x;
  o1.xyzw = r1.yyyy;
  o0.xyzw = r1.xxxx;
  r0.x = t0.Sample(s0, RS_CL(r0.xy)).x;
  r0.y = t0.Sample(s0, RS_CL(r0.zw)).x;
  o3.xyzw = r0.yyyy;
  o2.xyzw = r0.xxxx;
}
#elif _7779334E
void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float2 o0 : SV_Target0,
  out float2 o1 : SV_Target1,
  out float2 o2 : SV_Target2,
  out float2 o3 : SV_Target3)
{
  float4 r0, r1;
  r0.xyzw = RS_SC4(v0.xyxy) * cb0[4].zwzw;
  r0.xyzw = floor(r0.xyzw);
  r1.xyzw = r0.zwzw * 4.0 + cb0[9].xyzw;
  r0.xyzw = r0.xyzw * 4.0 + cb0[10].xyzw;
  r0.xyzw = r0.xyzw + 0.5;
  r0.xyzw = r0.xyzw * cb0[3].xyxy;
  r0.xyzw = r0.xyzw * cb0[2].xyxy;
  r1.xyzw = r1.xyzw + 0.5;
  r1.xyzw = r1.xyzw * cb0[3].xyxy;
  r1.xyzw = r1.xyzw * cb0[2].xyxy;
  r1.xy = t0.Sample(s0, RS_CL(r1.xy)).xy;
  r1.zw = t0.Sample(s0, RS_CL(r1.zw)).xy;
  o1.xy = r1.zw;
  o0.xy = r1.xy;
  r0.xy = t0.Sample(s0, RS_CL(r0.xy)).xy;
  r0.zw = t0.Sample(s0, RS_CL(r0.zw)).xy;
  o3.xy = r0.zw;
  o2.xy = r0.xy;
}
#endif
