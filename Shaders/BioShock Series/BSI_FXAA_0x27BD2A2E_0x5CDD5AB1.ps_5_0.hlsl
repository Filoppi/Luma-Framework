#include "Includes/Tonemap.hlsl"

cbuffer _Globals : register(b0)
{
  float2 fxaaQualityRcpFrame : packoffset(c0);
  float4 fxaaConsoleRcpFrameOpt : packoffset(c1);
  float4 fxaaConsoleRcpFrameOpt2 : packoffset(c2);
  float4 fxaaConsole360RcpFrameOpt2 : packoffset(c3);
  float fxaaQualitySubpix : packoffset(c4);
  float fxaaQualityEdgeThreshold : packoffset(c4.y);
  float fxaaQualityEdgeThresholdMin : packoffset(c4.z);
  float fxaaConsoleEdgeSharpness : packoffset(c4.w);
  float fxaaConsoleEdgeThreshold : packoffset(c5);
  float fxaaConsoleEdgeThresholdMin : packoffset(c5.y);
  float4 fxaaConsole360ConstDir : packoffset(c6);
}

SamplerState SceneTextureSampler_s : register(s0);
Texture2D<float4> SceneTextureTexture : register(t0);

#define cmp

// 0x27BD2A2E is FXAA 3.11 Quality preset 23, with its parameters from the cbuffer.
// 0x5CDD5AB1 is FXAA 3.11 Quality preset 39 (more edge search steps), with hardcoded parameters.
#if _5CDD5AB1 // This might be higher quality
#define FXAA_SUBPIX 0.75
#define FXAA_EDGE_THRESHOLD 0.165999994
#define FXAA_EDGE_THRESHOLD_MIN 0.0833000019
#else
#define FXAA_SUBPIX fxaaQualitySubpix
#define FXAA_EDGE_THRESHOLD fxaaQualityEdgeThreshold
#define FXAA_EDGE_THRESHOLD_MIN fxaaQualityEdgeThresholdMin
#endif

void main(
#if _5CDD5AB1
  float4 v0 : SV_POSITION0,
  float4 v1 : TEXCOORD0,
  float4 v2 : TEXCOORD1,
#else
  float4 v0 : TEXCOORD0,
  float2 v1 : TEXCOORD1,
#endif
  out float4 o0 : SV_Target0)
{
  bool FXAAEnabled = false;
#if ALLOW_FXAA // Disable AA (it's already exposed in the game settings)
  FXAAEnabled = !LumaSettings.GameSettings.SMAAEnabled;
#endif

  if (!FXAAEnabled)
  {
    o0.rgba = SceneTextureTexture.SampleLevel(SceneTextureSampler_s, v1.xy, 0).rgba; // Note: we could use .Load() for faster response and higher quality?
  }
  else
  {
    float4 r0,r1,r2,r3,r4,r5;
    r0.xyzw = SceneTextureTexture.SampleLevel(SceneTextureSampler_s, v1.xy, 0).xyzw;
    r1.xyz = SceneTextureTexture.GatherAlpha(SceneTextureSampler_s, v1.xy).xyz;
    r2.xyz = SceneTextureTexture.GatherAlpha(SceneTextureSampler_s, v1.xy, int2(-1, -1)).xzw;
    r1.w = max(r1.x, r0.w);
    r2.w = min(r1.x, r0.w);
    r1.w = max(r1.z, r1.w);
    r2.w = min(r2.w, r1.z);
    r3.x = max(r2.y, r2.x);
    r3.y = min(r2.y, r2.x);
    r1.w = max(r3.x, r1.w);
    r2.w = min(r3.y, r2.w);
    r3.x = FXAA_EDGE_THRESHOLD * r1.w;
    r1.w = -r2.w + r1.w;
    r2.w = max(FXAA_EDGE_THRESHOLD_MIN, r3.x);
    r2.w = cmp(r1.w >= r2.w);
    if (r2.w != 0) {
      r2.w = SceneTextureTexture.SampleLevel(SceneTextureSampler_s, v1.xy, 0, int2(1, -1)).w; // Luminance
      r3.x = SceneTextureTexture.SampleLevel(SceneTextureSampler_s, v1.xy, 0, int2(-1, 1)).w;
      r3.yz = r2.yx + r1.xz;
      r1.w = 1 / r1.w;
      r3.w = r3.y + r3.z;
      r3.yz = r0.ww * float2(-2,-2) + r3.yz;
      r4.x = r2.w + r1.y;
      r2.w = r2.z + r2.w;
      r4.y = r1.z * -2 + r4.x;
      r2.w = r2.y * -2 + r2.w;
      r2.z = r3.x + r2.z;
      r1.y = r3.x + r1.y;
      r3.x = abs(r3.y) * 2 + abs(r4.y);
      r2.w = abs(r3.z) * 2 + abs(r2.w);
      r3.y = r2.x * -2 + r2.z;
      r1.y = r1.x * -2 + r1.y;
      r3.x = abs(r3.y) + r3.x;
      r1.y = abs(r1.y) + r2.w;
      r2.z = r2.z + r4.x;
      r1.y = cmp(r3.x >= r1.y);
      r2.z = r3.w * 2 + r2.z;
      r2.x = r1.y ? r2.y : r2.x;
      r1.x = r1.y ? r1.x : r1.z;
      r1.z = r1.y ? fxaaQualityRcpFrame.y : fxaaQualityRcpFrame.x;
      r2.y = r2.z * 0.0833333358 + -r0.w;
      r2.z = r2.x + -r0.w;
      r2.w = r1.x + -r0.w;
      r2.x = r2.x + r0.w;
      r1.x = r1.x + r0.w;
      r3.x = cmp(abs(r2.z) >= abs(r2.w));
      r2.z = max(abs(r2.z), abs(r2.w));
      r1.z = r3.x ? -r1.z : r1.z;
      r1.w = saturate(abs(r2.y) * r1.w);
      r2.y = asfloat(asint(r1.y) & asint(fxaaQualityRcpFrame.x));
      r2.w = r1.y ? 0 : fxaaQualityRcpFrame.y;
      r3.yz = r1.zz * float2(0.5,0.5) + v1.xy;
      r3.y = r1.y ? v1.x : r3.y;
      r3.z = r1.y ? r3.z : v1.y;
      r4.xy = r3.yz + -r2.yw;
      r5.xy = r3.yz + r2.yw;
      r3.y = r1.w * -2 + 3;
      r3.z = SceneTextureTexture.SampleLevel(SceneTextureSampler_s, r4.xy, 0).w;
      r1.w = r1.w * r1.w;
      r3.w = SceneTextureTexture.SampleLevel(SceneTextureSampler_s, r5.xy, 0).w;
      r1.x = r3.x ? r2.x : r1.x;
      r2.x = 0.25 * r2.z;
      r0.w = -r1.x * 0.5 + r0.w;
      r1.w = r3.y * r1.w;
      r0.w = cmp(r0.w < 0);
      r3.x = -r1.x * 0.5 + r3.z;
      r3.y = -r1.x * 0.5 + r3.w;
      r3.zw = cmp(abs(r3.xy) >= r2.xx);
      // Edge end search steps, after the first one of 1 texel
  #if _5CDD5AB1
      static const uint searchSteps = 11;
      static const float searchStepSizes[searchSteps] = { 1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0 };
  #else
      static const uint searchSteps = 5;
      static const float searchStepSizes[searchSteps] = { 1.5, 2.0, 2.0, 2.0, 8.0 };
  #endif
      r4.yzw = float3(r5.x, r4.y, r5.y); // Negative end in xz, positive end in yw
      [unroll]
      for (uint i = 0; i < searchSteps; i++)
      {
        r4.xz = r3.z ? r4.xz : (-r2.yw * searchStepSizes[i] + r4.xz);
        r4.yw = r3.w ? r4.yw : (r2.yw * searchStepSizes[i] + r4.yw);
        if (i < searchSteps - 1 && (r3.z == 0 || r3.w == 0)) {
          if (r3.z == 0) {
            r3.x = SceneTextureTexture.SampleLevel(SceneTextureSampler_s, r4.xz, 0).w;
          }
          if (r3.w == 0) {
            r3.y = SceneTextureTexture.SampleLevel(SceneTextureSampler_s, r4.yw, 0).w;
          }
          r3.x = r3.z ? r3.x : (-r1.x * 0.5 + r3.x);
          r3.y = r3.w ? r3.y : (-r1.x * 0.5 + r3.y);
          r3.zw = cmp(abs(r3.xy) >= r2.xx);
        }
      }
      r1.x = v1.x + -r4.x;
      r2.y = v1.y + -r4.z;
      r1.x = r1.y ? r1.x : r2.y;
      r2.xy = -v1.xy + r4.yw;
      r2.x = r1.y ? r2.x : r2.y;
      r2.yz = cmp(r3.xy < float2(0,0));
      r2.w = r2.x + r1.x;
      r2.yz = cmp(asint(r2.yz) != asint(r0.ww));
      r0.w = 1 / r2.w;
      r2.w = cmp(r1.x < r2.x);
      r1.x = min(r2.x, r1.x);
      r2.x = r2.w ? r2.y : r2.z;
      r1.w = r1.w * r1.w;
      r0.w = r1.x * -r0.w + 0.5;
      r1.x = FXAA_SUBPIX * r1.w;
      r0.w = asfloat(asint(r0.w) & asint(r2.x));
      r0.w = max(r0.w, r1.x);
      r1.xz = r0.ww * r1.zz + v1.xy;
      r2.x = r1.y ? v1.x : r1.x;
      r2.y = r1.y ? r1.z : v1.y;
      r0.xyz = SceneTextureTexture.SampleLevel(SceneTextureSampler_s, r2.xy, 0).xyz;
    }
    o0.xyzw = r0.xyzw;
  }

  // Note: theoretically we'd tonemap here given there's a few passes that run between tonemap/grade/encode and FXAA, however it doesn't really matter, we already tonemapped before and here we can compress to display peak properly.
#if TONEMAP_TYPE == 1
  float relativePeak = LumaSettings.PeakWhiteNits / LumaSettings.GamePaperWhiteNits;
#if UI_DRAW_TYPE == 2 // The tonemap pass scaled the scene for the UI brightness
  if (!LumaSettings.GameSettings.FXAAActive)
    relativePeak *= LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits;
#endif
  o0.rgb = CompressToPeakByMaxChannel(o0.rgb, relativePeak, 1.0, DefaultGamma);
#endif // TONEMAP_TYPE == 1

#if UI_DRAW_TYPE == 2 // Scale by the inverse of the relative UI brightness so we can draw the UI at brightness 1x and then multiply it back to its intended range
  if (LumaSettings.GameSettings.FXAAActive)
    o0.rgb *= pow(LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits, 1.0 / DefaultGamma);
#endif

  o0.rgb = ApplyFP16StoreRoundingCorrection(o0.rgb);
}