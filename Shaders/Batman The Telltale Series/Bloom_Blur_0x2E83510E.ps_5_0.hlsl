// Batman The Telltale Series - bloom blur 0x2E83510E (horizontal and vertical pass).
// Vanilla is a separable 5 tap blur with weights 1/16, 4/16, 6/16, 4/16, 1/16 (all 4 channels) and no cbuffer.
// The taps are the texcoords: v0.xy = -2 steps, v0.zw = -1 step, v1.xy = center, v1.zw = +1 step, v2.xy = +2 steps,
// where step = v1.zw - v1.xy is the per-tap offset (the direction comes from the vertex shader).
// TONEMAP_TYPE == 0 is the exact vanilla dump.
// TONEMAP_TYPE != 0 with BloomWideBlur == 0 runs the same vanilla code. BloomWideBlur == 1 runs a 9 tap gaussian (sigma = 2 steps)
// at -4..+4 steps along the same per-tap step, weights exp(-x*x/8) normalized to sum 1, all 4 channels (alpha stays 0.5).

#include "Includes/Common.hlsl"

SamplerState s0 : register(s0);
Texture2D<float4> t0 : register(t0);

// Vanilla 5 tap blur, same sample order and math as the dump.
float4 blur_vanilla(float2 tap_m1, float2 tap_m2, float2 tap_c, float2 tap_p1, float2 tap_p2)
{
  float4 r0 = t0.Sample(s0, tap_m1) * 0.25;
  float4 r1 = t0.Sample(s0, tap_m2);
  r0 = r1 * 0.0625 + r0;
  r1 = t0.Sample(s0, tap_c);
  r0 = r1 * 0.375 + r0;
  r1 = t0.Sample(s0, tap_p1);
  r0 = r1 * 0.25 + r0;
  r1 = t0.Sample(s0, tap_p2);
  return r1 * 0.0625 + r0;
}

void main(
  float2 v0 : TEXCOORD0,
  float2 v0zw : TEXCOORD1,
  float2 v1 : TEXCOORD2,
  float2 v1zw : TEXCOORD3,
  float2 v2 : TEXCOORD4,
  float4 v3 : SV_Position0,
  out float4 o0 : SV_Target0)
{
#if TONEMAP_TYPE == 0
  o0 = blur_vanilla(v0zw, v0, v1, v1zw, v2);
#else
  if (LumaSettings.GameSettings.BloomWideBlur == 0)
  {
    o0 = blur_vanilla(v0zw, v0, v1, v1zw, v2);
  }
  else
  {
    float2 step_uv = v1zw - v1;

    // exp(-x*x/8) for x = 1..4 (x = 0 is exp(0) = 1), normalized over the 9 taps.
    float g1 = exp(-1.0 / 8.0);
    float g2 = exp(-4.0 / 8.0);
    float g3 = exp(-9.0 / 8.0);
    float g4 = exp(-16.0 / 8.0);
    float inv_sum = rcp(1.0 + 2.0 * (g1 + g2 + g3 + g4));

    float4 acc = t0.Sample(s0, v1) * (1.0 * inv_sum);
    acc += t0.Sample(s0, v1 + step_uv * 1.0) * (g1 * inv_sum);
    acc += t0.Sample(s0, v1 - step_uv * 1.0) * (g1 * inv_sum);
    acc += t0.Sample(s0, v1 + step_uv * 2.0) * (g2 * inv_sum);
    acc += t0.Sample(s0, v1 - step_uv * 2.0) * (g2 * inv_sum);
    acc += t0.Sample(s0, v1 + step_uv * 3.0) * (g3 * inv_sum);
    acc += t0.Sample(s0, v1 - step_uv * 3.0) * (g3 * inv_sum);
    acc += t0.Sample(s0, v1 + step_uv * 4.0) * (g4 * inv_sum);
    acc += t0.Sample(s0, v1 - step_uv * 4.0) * (g4 * inv_sum);
    o0 = acc;
  }
#endif
}
