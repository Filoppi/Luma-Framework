// Replacement for The Wolf Among Us Remastered tonemap 0x588F0A7D.
// The vanilla curve is ratio preserving, so no hue restore is needed here.
// The per channel highlights rolloff in the final pass reproduces the vanilla clip look.

#include "Includes/Common.hlsl"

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
  float3 r = t0.Sample(s0, v0.xy).rgb;
  float l = dot(r, float3(0.3, 0.59, 0.11));
  float inv = 1.0 / (l + cb0[4].w);
  r = (r * cb0[4].x + cb0[4].y) * inv;
#if TONEMAP_TYPE == 0
  o0.rgb = r;
  o0.w = sqrt(dot(r, float3(0.3, 0.59, 0.11)));
#else
  // Vanilla's 8-bit target clamped blacks. Values above 1 are HDR, keep them.
  o0.rgb = max(r, 0.0);
#if UI_DRAW_TYPE == 2
  // The UI is drawn raw on top of this output, so 1.0 here must be UI paper white.
  // Pre-scale the scene by Game/UI paper white in linear (same transfer the final pass linearizes with),
  // the final pass multiplies back to nits.
#if GAMMA_CORRECTION_TYPE == 0
  o0.rgb = gamma_sRGB_to_linear(o0.rgb, GCT_MIRROR);
  o0.rgb *= GamePaperWhiteNits / UIPaperWhiteNits;
  o0.rgb = linear_to_sRGB_gamma(o0.rgb, GCT_MIRROR);
#else
  o0.rgb = gamma_to_linear(o0.rgb, GCT_MIRROR);
  o0.rgb *= GamePaperWhiteNits / UIPaperWhiteNits;
  o0.rgb = linear_to_gamma(o0.rgb, GCT_MIRROR);
#endif
#endif
  // Matches vanilla UNORM alpha.
  o0.w = saturate(sqrt(max(dot(r, float3(0.3, 0.59, 0.11)), 0.0)));
#endif
}
