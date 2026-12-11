// Replacement for The Wolf Among Us Remastered video draw 0x55CEADDC (the Extras behind-the-scenes videos).
// Vanilla: o0.rgb = video.rgb * cb0[7].y, o0.a = video.a.
// Luma: the video frame is a float target now, which the video processor fills with linear light: re-encode it to gamma and clip like
// vanilla's 8 bit target so the video looks exactly like a normal SDR video (no HDR expansion; it shows at UI paper white like the menus).

#include "Includes/Common.hlsl"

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
  float4 video = t0.Sample(s0, v0.xy);
#if TONEMAP_TYPE == 0
  o0.rgb = video.rgb * cb0[7].y;
  o0.w = video.w;
#else
  // The upgraded float video target makes the D3D11 video processor output linear light (its default for float targets) instead of the gamma
  // its vanilla 8 bit target got: re-encode to gamma, then clip like that 8 bit target did.
  // The video processor linearizes with the BT.709 transfer function, so invert exactly that (BT.709 OETF) to get the original 8 bit values back.
  float3 l = max(video.rgb, 0.0);
  float3 c = saturate(l < 0.018 ? (4.5 * l) : (1.099 * pow(l, 0.45) - 0.099));
  o0.rgb = c * cb0[7].y;
  o0.w = video.w;
#endif
}
