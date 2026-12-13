// Replacement for The Wolf Among Us Remastered tonemap 0x588F0A7D.
// The vanilla curve is ratio preserving, so no hue restore is needed here.
// The per channel highlights rolloff in the final pass reproduces the vanilla clip look.
// TONEMAP_TYPE != 0, SDR (DisplayMode != 1): the original's 8 bit target clipped every channel at SDR white. By default this is kept (saturate),
// with the optional "SDRTonemap" setting the clip is replaced by a soft per channel rolloff to SDR white (the SS2 SDRTonemap curve, identity up to 0.8).
// The rolloff runs in linear with the same transfer as the UI pre-scale below.

#include "Includes/Common.hlsl"
#include "../Includes/CInfinityRolloff.hlsl"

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
  if (LumaSettings.DisplayMode != 1) // SDR
  {
    if (LumaSettings.GameSettings.SDRTonemap > 0.0)
    {
#if GAMMA_CORRECTION_TYPE == 0
      float3 linearColor = gamma_sRGB_to_linear(o0.rgb, GCT_MIRROR);
      linearColor = Tonemap::CInfinityRollOff::Apply(linearColor, (float3)1.0, (float3)0.8, 1.0);
      o0.rgb = linear_to_sRGB_gamma(linearColor, GCT_MIRROR);
#else
      float3 linearColor = gamma_to_linear(o0.rgb, GCT_MIRROR);
      linearColor = Tonemap::CInfinityRollOff::Apply(linearColor, (float3)1.0, (float3)0.8, 1.0);
      o0.rgb = linear_to_gamma(linearColor, GCT_MIRROR);
#endif
    }
    else
    {
      o0.rgb = saturate(o0.rgb); // The original's 8 bit clip
    }
  }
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
