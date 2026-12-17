#include "../includes/Common.hlsl"
#include "../Includes/ColorGradingLUT.hlsl"

Texture2D<float4> t0 : register(t0);

SamplerState s0_s : register(s0);

cbuffer cb2 : register(b2)
{
  float4 cb2[2];
}

cbuffer cb1 : register(b1)
{
  float4 cb1[120];
}

cbuffer cb0 : register(b0)
{
  float4 cb0[10];
}

// Fixes the game looking super blurry, at the cost of losing some of its identity
#ifndef RUINER_FIX_SHARPENING
#define RUINER_FIX_SHARPENING 0
#endif

// What this sharpening pass does:
// - A pixel brighter than its surroundings gets brighter.
// - A pixel darker than its surroundings gets darker.
// - Flat areas remain unchanged.
// - The same scalar is added to all channels, so sharpening can affect saturation.
// - cb2[1].rgb is an additional color offset independent of sharpening.
void main(
  linear noperspective float4 v0 : SV_Position0,
  out float4 o0 : SV_Target0)
{
#if 0 // Passthrough
  o0 = t0.Load(v0.xyz);
  return;
#endif

#if ENABLE_LUMA
#if RUINER_FIX_SHARPENING
  // Sample one pixel away in both directions. The fixed UV offset made the horizontal halo wider on ultrawide.
  const float2 offset = cb1[119].zw;
#else
  // Keep the original 16:9 sharpening radius at any resolution, matching the 16:9 look. This makes the output very blurry.
  const float invAspectRatio = cb1[119].z / cb1[119].w;
  const float2 offset = 0.001 * float2(NativeAspectRatio * invAspectRatio, 1.0);
#endif
#else // !ENABLE_LUMA
  const float2 offset = 0.001;
#endif // ENABLE_LUMA

  float4 r0,r1,r2;
  r0.xyzw = v0.xyxy * cb1[119].zwzw + float4(0.0, offset.y, 0.0, -offset.y);
  r0.xyzw = max(cb0[9].xyxy, r0.xyzw);
  r0.xyzw = min(cb0[9].zwzw, r0.xyzw);
  r1.xyz = t0.Sample(s0_s, r0.xy).xyz;
  r0.xyz = t0.Sample(s0_s, r0.zw).xyz;
  r0.xyz = r1.xyz + r0.xyz;
  r1.xyzw = v0.xyxy * cb1[119].zwzw + float4(offset.x, 0.0, -offset.x, 0.0);
  r1.xyzw = max(cb0[9].xyxy, r1.xyzw);
  r1.xyzw = min(cb0[9].zwzw, r1.xyzw);
  r2.xyz = t0.Sample(s0_s, r1.xy).xyz;
  r1.xyz = t0.Sample(s0_s, r1.zw).xyz;
  r1.xyz = r2.xyz + r1.xyz;
  r0.xyz = r1.xyz + r0.xyz;
  r1.xy = cb1[119].zw * v0.xy;
  r1.xy = max(cb0[9].xy, r1.xy);
  r1.xy = min(cb0[9].zw, r1.xy);
  r1.xyz = t0.Sample(s0_s, r1.xy).xyz;
  r0.xyz = -r0.xyz * float3(0.25,0.25,0.25) + r1.xyz;
#if ENABLE_LUMA // Note: we could just run "GAMUT_MAPPING_TYPE" to deal with this but it wouldn't look as good!
  float detail = GetLuminance(r0.xyz); // Luma: fixed BT.601 luminance // Note: this is still calculated in gamma space, but whatever
  const float3 color = r1.xyz + cb2[1].xyz;
  const float3 sharpenedColor = color + detail;

  const bool hdr = LumaSettings.DisplayMode == 1;
  const float relativePeak = hdr ? PeakWhiteNits / GamePaperWhiteNits : 1.0;

  // Match display composition. By default only the 0-1 range uses gamma 2.2, everything else uses mirrored sRGB. We need this to match the peak brightness.
  const uint displayEncoding = GAMMA_CORRECTION_TYPE == 1 ? LUT_EXTRAPOLATION_TRANSFER_FUNCTION_GAMMA_2_2 : LUT_EXTRAPOLATION_TRANSFER_FUNCTION_SRGB;
  const uint extendedEncoding = GAMMA_CORRECTION_RANGE_TYPE == 1 ? VANILLA_ENCODING_TYPE : displayEncoding;
  float3 original = ColorGradingLUTTransferFunctionOutCorrected(color, extendedEncoding, displayEncoding);
  float3 sharpened = ColorGradingLUTTransferFunctionOutCorrected(sharpenedColor, extendedEncoding, displayEncoding);

  if (hdr)
  {
    original = BT709_To_BT2020(original);
    sharpened = BT709_To_BT2020(sharpened);
  }

  // Limit the sharpening in linear space, preserving its RGB direction.
  const float3 delta = sharpened - original;
  const float3 headroom = max(0.0, delta > 0.0 ? relativePeak - original : original);
  const float3 scale = delta == 0.0 ? 1.0 : headroom * rsqrt(max(headroom * headroom + delta * delta, FLT_MIN));

  // The input can already be out of range, especially after adding the game's color offset.
  sharpened = clamp(original + delta * min3(scale), 0.0, relativePeak);

  if (hdr)
  {
    // Storing the gamma encoded BT.709 channels in FP16 can push saturated colors back outside BT.2020.
    // Leave two FP16 steps of the RGB range at the boundaries, so greys and black are unaffected.
    const float margin = (max3(sharpened) - min3(sharpened)) * (2.0 / 1024.0);
    sharpened = clamp(sharpened, margin, relativePeak - margin);
    sharpened = BT2020_To_BT709(sharpened);
  }

  o0.xyz = ColorGradingLUTTransferFunctionInCorrected(sharpened, displayEncoding, extendedEncoding);
#else // !ENABLE_LUMA
  r0.x = dot(r0.xyz, float3(0.3, 0.59, 0.11));
  r0.xyz = r1.xyz + r0.x;
  r0.xyz = cb2[1].xyz + r0.xyz;
  r0.xyz = max(float3(0.0,0.0,0.0), r0.xyz);
  o0.xyz = r0.xyz;
#endif // ENABLE_LUMA
  o0.w = 1.0;
}