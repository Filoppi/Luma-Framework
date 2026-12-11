// Replacement for The Wolf Among Us Remastered final pass 0x60C4D3EE.
// The vanilla post chain is gamma space (UNORM swapchain, final pow exponent 1).
// In HDR (TONEMAP_TYPE 1) this pass only applies the vanilla grade without clamping and outputs gamma space values (above 1 kept);
// Luma's display composition (Luma_TWAU_DisplayComposition.hlsl) then linearizes, adds the highlights rolloff and encodes PQ.
// TONEMAP_TYPE 0 keeps the exact vanilla math.

#include "Includes/Common.hlsl"

cbuffer cb0 : register(b0)
{
  float4 cb0[24];
}

SamplerState s0 : register(s0);
Texture2D<float4> t0 : register(t0);

void main(
  float4 v0 : SV_Position0,
  float2 v1 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
#if TONEMAP_TYPE == 0
  float3 c = saturate(t0.Sample(s0, v1.xy).rgb * cb0[23].y + cb0[23].z);
  o0.rgb = exp2(log2(c) * cb0[23].w);
  o0.a = 1.0;
#else
  // No saturate here, HDR values above 1 must survive.
  float3 c = t0.Sample(s0, v1.xy).rgb * cb0[23].y + cb0[23].z;
  // Sign-preserving pow, same as vanilla exp2(log2(c) * w) for c >= 0.
  c = pow(abs(c), cb0[23].w) * sign(c);
  o0.rgb = c;
  o0.a = 1.0;
#endif
}
