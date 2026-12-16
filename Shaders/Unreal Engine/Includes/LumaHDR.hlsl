#ifndef LUMA_HDR_HLSL
#define LUMA_HDR_HLSL

// Copyright (c) 2026 Gamma Studios. All rights reserved. Developed by Filippo Tarpini.
// Licensed under the Luma license (see "LICENSE.md" in the repository root), not under the Unreal Engine EULA.
// Commercial use is not permitted without a paid license from Gamma Studios, agreed in writing before the use.
// This file isn't derived from Unreal Engine source code, so it's not "Modified Code" under the Unreal Engine EULA,
// and that agreement grants no rights to it, to Epic Games or to any other licensee, even when Unreal Engine derived shaders call into it.
// The license covers code derived from it too, including rewrites, translations and reimplementations made by hand or with AI tools.

#include "../../Includes/Reinhard.hlsl"
#include "../../Includes/Spectre.hlsl"

namespace LumaHDR
{
// Restores part of the SDR curve's hue and chroma on its HDR extension (both in ACES AP1), more the higher the peak is.
float3 F1(float3 x, float3 y, float w, float a, float b)
{
   float k = 1.0 - saturate(1.0 / w);
   float3 z = Spectre::RestoreHueChromaLuminanceLMS(Spectre::AP1D60ToLMS(x), Spectre::AP1D60ToLMS(y), true, a * k, b * k, 0.0);
   return Spectre::LMSToAP1D60(z);
}

float3 ApplyHDRSaturation(float3 color, float amount, float3 luminanceVec)
{
   return lerp(dot(color, luminanceVec), color, amount);
}

float3 F0(float3 x, float3 y, float3 q, float p, float d, float w, float k)
{
   float r = (q.y - q.x) / (2.0 * d);
   float3 z = Reinhard::ReinhardAdvanced(x * r + (q.z - r * p), p, FLT_MAX, w, 1.0 / (1.0 + k)); // TODO: SDR? protect 0?
   return Spectre::Select(z < q.z, y, z);
}

float3 F2(float3 x, float p, float w, float3 l)
{
   float m = max(max3(x), p);
   float3 c = x * (Reinhard::ReinhardAdvanced(m, p, w, 1.0, 2.0).x / m);
   return saturate(CorrectOutOfRangeColor(c, l, true, false));
}

float3 F4(float3 x, float3 o, float3 a, float p, bool g, bool f, float t)
{
   float3 w = abs(o);
   float3 r = max(select(o < 0.0, max(min(w * 10.0, p), w * 2.0), min(w, t)), 1e-6);
   float3 q = saturate(a) * sqr(1.0 - saturate(x / r));
   if (!f)
      q = select(o > 0.0, 0.0, q);
   if (!g)
      q = select(o < 0.0, 0.0, q);
   return x + o * (1.0 - q);
}

float3 F3(float3 x, float3 y, float3 z, float3 b, float k, float3x3 m = BT709_TO_AP1_D65_MAT, float3x3 n = AP1_D65_TO_BT709_MAT, float3 l = AP1_D65_Luminance)
{
   x = mul(m, x);
   y = mul(m, y);
   z = mul(m, z);
   b = mul(m, b);
   float d = max(max3(y), 1e-6);
   float3 u = max(z - b, 0.0);
   float r = max3(u) / d, s = max(max3(x), 0.0) / d;
   float3 v = select(y > 0.0, min(u / y, r), r.xxx);
   float3 j = max(u - max(y, 0.0) * r, 0.0);
   float3 h = MultiplyExtendedGamutColor(x, v, true, true, l) - MultiplyExtendedGamutColor(y, v, true, true, l);
   float3 c = z + h + j * (s - 1.0);
   if (k != 0.0)
   {
      float3 e = min(max(b, 0.0), max(c, 0.0));
      c = F4(c - e, e, k, MidGray, false, true, 1.0 / 100.0);
   }
   return mul(n, c);
}

// Extends a curve that is linear ("slope" and "offset") from "inputPivot", up to which the tonemapped color is left untouched, compressing it to the peak.
// For curves that aren't linear, pass their tangent at the pivot. If the tonemapped color is gamma encoded, pass its gamma, the extension is computed in linear and encoded with it.
float3 ExtendLinearShoulderHDR(float3 color, float3 tonemappedColor, float slope, float offset, float inputPivot, float peak, float highlightsSoftening, float encodingGamma = 1.0)
{
   if (slope <= 0.0)
      return tonemappedColor;

   const float outputPivot = inputPivot * slope + offset;
   if (outputPivot >= peak)
      return tonemappedColor;

   const float3 tangent = color * slope + offset;
   // Softer shoulder, to keep highlights from getting overly bright when the contrast (slope) is high (neutral at 0)
   float3 hdr = Reinhard::ReinhardAdvanced(tangent, outputPivot, FLT_MAX, peak, 1.0 / (1.0 + highlightsSoftening));
   if (encodingGamma != 1.0)
      hdr = linear_to_gamma(hdr, GCT_POSITIVE, encodingGamma);
   return lerp(tonemappedColor, hdr, step(inputPivot, color));
}
} // namespace LumaHDR

#endif
