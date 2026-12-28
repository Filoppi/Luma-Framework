// Replacement for The Walking Dead Definitive Series final pass 0x60C4D3EE.
// The game lights in linear and writes the swapchain through an sRGB view, so the post chain is linear (POST_PROCESS_SPACE_TYPE 1).
// In HDR (TONEMAP_TYPE 1, DisplayMode 1) this pass only applies the vanilla grade without clamping and outputs linear values (above 1 kept);
// Luma's display composition (Luma_TWD_DisplayComposition.hlsl) then adds the highlights rolloff and encodes PQ.
// In SDR (TONEMAP_TYPE 1, DisplayMode != 1) it uses exactly the vanilla math of TONEMAP_TYPE 0, the in-game brightness slider included, as the original,
// except with SDR Tonemap on: the saturate becomes a per channel C-infinity rolloff to SDR white (identity up to 0.8).
// TONEMAP_TYPE 0 keeps the exact vanilla math.

#include "Includes/Common.hlsl"
#include "../Includes/CInfinityRolloff.hlsl"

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
  if (LumaSettings.DisplayMode != 1) // SDR: the vanilla math (the in-game brightness slider applies, as in the original)
  {
    float3 c = t0.Sample(s0, v1.xy).rgb * cb0[23].y + cb0[23].z;
    if (LumaSettings.GameSettings.SDRTonemap > 0.0)
      c = Tonemap::CInfinityRollOff::Apply(max(c, 0.0), (float3)1.0, (float3)0.8, 1.0);
    else
      c = saturate(c);
    o0.rgb = exp2(log2(c) * cb0[23].w);
  }
  else // HDR: the in-game brightness slider (cb0[23].yzw: scale, offset, gamma) is ignored: Luma's paper white replaces it, and its gamma pow would also bend the HDR range.
  {
    // No saturate here, HDR values above 1 must survive.
    o0.rgb = t0.Sample(s0, v1.xy).rgb;
  }
  o0.a = 1.0;
#endif
}
