#include "Includes/Common.hlsl"
#include "Includes/Tonemap.hlsl"

cbuffer _Globals : register(b0)
{
  float2 resolution : packoffset(c0);
  float2 invResolution : packoffset(c0.z);
}

SamplerState s_framebuffer_s : register(s0);
Texture2D<float4> s_framebuffer : register(t0);

void main(
  float4 v0 : SV_Position0,
  float2 v1 : TEXCOORD0,
  float2 w1 : TEXCOORD1,
  float2 v2 : TEXCOORD2,
  float2 w2 : TEXCOORD3,
  float2 v3 : TEXCOORD4,
  out float4 o0 : SV_Target0)
{
  o0.w = 0;

  bool FXAAEnabled = false;
#if ALLOW_FXAA // Disable AA (it's already exposed in the game settings)
  FXAAEnabled = !LumaSettings.GameSettings.SMAAEnabled;
#endif

  if (!FXAAEnabled)
  {
    // FXAA is applied in the game's tonemap shader, so we don't need to do anything here
    o0.rgb = s_framebuffer.Load(v0.xyz).rgb;
  }
  else
  {
    float4 r0,r1,r2,r3,r4,r5;
    r0.xyzw = resolution.xyxy * v1.xyxy;
    r1.xyzw = s_framebuffer.Sample(s_framebuffer_s, v1.xy).xyzw;
    r2.xyzw = s_framebuffer.Sample(s_framebuffer_s, w1.xy).xyzw;
    r3.xyzw = s_framebuffer.Sample(s_framebuffer_s, v2.xy).xyzw;
    r4.xyzw = s_framebuffer.Sample(s_framebuffer_s, w2.xy).xyzw;
    r5.xyzw = s_framebuffer.Sample(s_framebuffer_s, v3.xy).xyzw;
    // Luma: fixed BT.601 luminance coeffs, and the fact that they were calculated in gamma space
    r1.x = linear_to_gamma1(max(GetLuminance(gamma_to_linear(r1.xyz, GCT_MIRROR)), 0.0));
    r1.y = linear_to_gamma1(max(GetLuminance(gamma_to_linear(r2.xyz, GCT_MIRROR)), 0.0));
    r1.z = linear_to_gamma1(max(GetLuminance(gamma_to_linear(r3.xyz, GCT_MIRROR)), 0.0));
    r1.w = linear_to_gamma1(max(GetLuminance(gamma_to_linear(r4.xyz, GCT_MIRROR)), 0.0));
    r2.x = linear_to_gamma1(max(GetLuminance(gamma_to_linear(r5.xyz, GCT_MIRROR)), 0.0));
    r2.y = min(r1.y, r1.z);
    r2.z = min(r2.x, r1.w);
    r2.y = min(r2.y, r2.z);
    r2.y = min(r2.y, r1.x);
    r2.z = max(r1.y, r1.z);
    r2.w = max(r2.x, r1.w);
    r2.z = max(r2.z, r2.w);
    r2.z = max(r2.z, r1.x);
    r2.w = r1.y + r1.z;
    r3.x = r2.x + r1.w;
    r3.x = -r3.x + r2.w;
    r4.xz = -r3.xx;
    r1.y = r1.y + r1.w;
    r1.z = r2.x + r1.z;
    r4.yw = r1.yy + -r1.zz;
    r1.y = r2.w + r1.w;
    r1.y = r1.y + r2.x;
    r1.y = 0.03125 * r1.y;
    r1.y = max(0.0078125, r1.y);
    r1.z = min(abs(r4.w), abs(r3.x));
    r1.y = r1.z + r1.y;
    r1.y = 1 / r1.y;
    r3.xyzw = r4.xyzw * r1.yyyy;
    r3.xyzw = max(float4(-8,-8,-8,-8), r3.xyzw);
    r3.xyzw = min(float4(8,8,8,8), r3.xyzw);
    r3.xyzw = invResolution.xyxy * r3.xyzw;
    r0.xyzw = invResolution.xyxy * r0.xyzw;
    r4.xyzw = r3.zwzw * float4(-0.166666672,-0.166666672,0.166666672,0.166666672) + r0.zwzw;
    r5.xyzw = s_framebuffer.Sample(s_framebuffer_s, r4.xy).xyzw;
    r4.xyzw = s_framebuffer.Sample(s_framebuffer_s, r4.zw).xyzw;
    r1.yzw = r5.xyz + r4.xyz;
    r0.xyzw = r3.xyzw * float4(-0.5,-0.5,0.5,0.5) + r0.xyzw;
    r3.xyzw = s_framebuffer.Sample(s_framebuffer_s, r0.xy).xyzw;
    r0.xyzw = s_framebuffer.Sample(s_framebuffer_s, r0.zw).xyzw;
    r0.xyz = r3.xyz + r0.xyz;
    r0.xyz = 0.25 * r0.xyz;
    r0.xyz = r1.yzw * 0.25 + r0.xyz;
#if ENABLE_LUMA // Fix bad luminance calc
    r0.w = linear_to_gamma1(max(GetLuminance(gamma_to_linear(r0.xyz, GCT_MIRROR)), 0.0));
#else
    r0.w = dot(r0.xyz, r1.xxx);
#endif
    r1.x = (r0.w < r2.y);
    r0.w = (r2.z < r0.w);
    r0.w = asfloat(asint(r0.w) | asint(r1.x));
    if (r0.w != 0)
      o0.xyz = 0.5 * r1.yzw;
    else
      o0.xyz = r0.xyz;
  }

  // Always decode with 2.2, even if the tonemap pass encoded with 2.4 ("FIX_BLOOM_BLUR"), as 2.2 is what the image will be displayed with,
  // so we tonemap the same linear values the tonemap pass would have tonemapped if FXAA was off.
  float gamma = DefaultGamma;

#if GAME_BIOSHOCK == 2

#if TONEMAP_TYPE == 1
  // BioShock 2 maps to the display in its tonemap pass (before grading), so here the passes in between are only kept within the peak.
  // Nothing that runs in between tonemap and FXAA should have much affected the peak, or anyway suffered from running in a space that was scaled by the UI level.
  // Decode with 2.2, as that's what the image will be displayed with.
  float relativePeak = LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits;
#if UI_DRAW_TYPE == 2 // The tonemap pass scaled the scene for the UI brightness
  if (!LumaSettings.GameSettings.FXAAActive)
    relativePeak *= LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits;
#endif
  o0.rgb = CompressToPeakByMaxChannel(o0.rgb, relativePeak, 1.0, gamma);
#endif // TONEMAP_TYPE == 1
  
#if UI_DRAW_TYPE == 2 // Scale by the inverse of the relative UI brightness so we can draw the UI at brightness 1x and then multiply it back to its intended range
  if (LumaSettings.GameSettings.FXAAActive)
    o0.rgb *= pow(LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits, 1.0 / DefaultGamma);
#endif

#else // GAME_BIOSHOCK == 1

  // Check in case the variable was one frame late (avoids skipping TM or double TM in a frame)
  const bool forceVanillaSDR = LumaSettings.DisplayMode == 1 && ShouldForceSDR(v1.xy);
  if (LumaSettings.GameSettings.FXAAActive)
    o0.rgb = BioShockTonemap(o0.rgb, forceVanillaSDR, false, gamma);

#endif

  o0.rgb = ApplyFP16StoreRoundingCorrection(o0.rgb);
}