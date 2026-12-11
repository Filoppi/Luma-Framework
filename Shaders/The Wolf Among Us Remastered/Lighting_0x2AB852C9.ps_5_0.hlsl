// The Wolf Among Us Remastered - lighting 0x2AB852C9.
// Faithful translation of the dump. Only the t0/t1 reads at v0.xy are remapped to the top-left render rect
// (RenderScale), clamped to its max UV. TWAU_VANILLA_UV gives the exact vanilla UVs.

#include "Includes/Common.hlsl"

cbuffer cb0 : register(b0)
{
  float4 cb0[27];
}

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);
SamplerComparisonState s3 : register(s3);
Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t2 : register(t2);
Texture2D<float4> t3 : register(t3);

void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : TEXCOORD1,
  float4 v2 : SV_Position0,
  out float4 o0 : SV_Target0)
{
#ifndef TWAU_VANILLA_UV
  float2 lightUV = min(v0.xy * float2(LumaSettings.GameSettings.RenderScaleX, LumaSettings.GameSettings.RenderScaleY), float2(LumaSettings.GameSettings.RenderUVMaxX, LumaSettings.GameSettings.RenderUVMaxY));
#else
  float2 lightUV = v0.xy;
#endif

  // Noise (t2 at v0 * 20), unchanged.
  float4 n = t2.Sample(s2, v0.xy * float2(20.0, 20.0));
  n = n * 2.0 - 1.0;

  // Two shadow offset sets from cb0[25] and cb0[26], same arithmetic as the dump.
  float4 p25 = float4(n.z * cb0[25].y, n.w * cb0[25].y, n.z * cb0[25].w, n.w * cb0[25].w);
  float2 offA = float2(cb0[25].z * n.x + p25.z, cb0[25].z * n.y + p25.w);
  float2 offB = float2(cb0[25].x * n.x + p25.x, cb0[25].x * n.y + p25.y);

  float4 p26 = float4(n.z * cb0[26].y, n.w * cb0[26].y, n.z * cb0[26].w, n.w * cb0[26].w);
  float2 offC = float2(cb0[26].z * n.x + p26.z, cb0[26].z * n.y + p26.w);
  float2 offD = float2(cb0[26].x * n.x + p26.x, cb0[26].x * n.y + p26.y);

  float4 t1s = t1.Sample(s1, lightUV);
  float3 r3 = t1s.w * v1.xyz + cb0[7].xyz;
  float r3z = min(r3.z, 0.999);

  float2 frac4 = frac(t1s.w * float2(1.0, 255.0));

  float sh0 = t3.SampleCmpLevelZero(s3, offB + r3.xy, r3z);
  float sh1 = t3.SampleCmpLevelZero(s3, offA + r3.xy, r3z);
  float sh2 = t3.SampleCmpLevelZero(s3, offD + r3.xy, r3z);
  float sh3 = t3.SampleCmpLevelZero(s3, offC + r3.xy, r3z);
  float4 occ = float4(1.0 - sh0, 1.0 - sh1, 1.0 - sh2, 1.0 - sh3);

  float3 albedo = t0.Sample(s0, lightUV).xyz;
  float2 q = albedo.xy * 4.0 - 2.0;
  float qq = dot(q, q);
  float s = sqrt(max(1.0 - qq * 0.25, 0.0));
  float2 nxy = s * q;
  float nz = 1.0 - qq * 0.5;

  float ndl = dot(float3(nxy, nz), cb0[0].xyz);
  o0.z = nxy.x;

  float lit = saturate(albedo.z + ndl);
  float mask = (0.0 < lit) ? 0.25 : 0.0;
  o0.w = dot(occ, float4(mask, mask, mask, mask));
  o0.x = frac4.x - frac4.y * 0.003922;
  o0.y = frac4.y;
}
