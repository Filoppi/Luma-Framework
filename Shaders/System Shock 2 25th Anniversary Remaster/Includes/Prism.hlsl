// Copyright (c) 2026 OopyDoopy
// SPDX-License-Identifier: MIT
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#ifndef SS2_PRISM_HLSL
#define SS2_PRISM_HLSL

// Prism tone mapping (OopyDoopy, MIT), ported from the RenoDX Dead Rising mod: BT.709 in, BT.709 out, scene referred.
// Vendored and owned by this mod: trimmed to what the mod's fixed configuration reaches (pow contrast, Reinhard C-infinity shoulder, gamut clip
// modes, see the one "CreateResolved()" call in "HDR.hlsl"). The anchored contrast, the anchored C-infinity shoulder and the non clip gamut
// compression of the original were removed as unreachable; their Config fields and enum values stay so the signature matches the original.
// Includes "Neutwo" (Carlos Lopez, MIT). The RenoDX helpers it used are replaced by the local ones below and Luma's "Color.hlsl".
#include "../../Includes/Color.hlsl"
#include "../../Includes/Math.hlsl"

namespace Prism
{
// Naka-Rushton/Reinhard style x * peak / sqrt(x^2 + peak^2) (Neutwo, Carlos Lopez, MIT)
float Neutwo(float x, float peak) {
  const float p = peak;
  return p * x * rsqrt(mad(x, x, p * p));
}

float3 CopySign(float3 value, float3 sign_source) {
  return float3(sign_source.x < 0.f ? -abs(value.x) : abs(value.x),
                sign_source.y < 0.f ? -abs(value.y) : abs(value.y),
                sign_source.z < 0.f ? -abs(value.z) : abs(value.z));
}

float3 ZeroNaN(float3 value) {
  return float3(isnan(value.x) ? 0.f : value.x,
                isnan(value.y) ? 0.f : value.y,
                isnan(value.z) ? 0.f : value.z);
}

static const float3x3 BT709_TO_DISPLAYP3_MAT = float3x3(
  0.822462f, 0.177538f, 0.f,
  0.033194f, 0.966806f, 0.f,
  0.017083f, 0.072397f, 0.910520f);
static const float3x3 DISPLAYP3_TO_BT709_MAT = float3x3(
  1.224940f, -0.224940f, 0.f,
  -0.042057f, 1.042057f, 0.f,
  -0.019638f, -0.078636f, 1.098274f);


static const int CONTRAST_FUNCTION_ANCHORED = 0;
static const int CONTRAST_FUNCTION_POW = 1;
static const int SHOULDER_CINFINITY_ROLLOFF = 0; // Not used by the mod (only the Reinhard shoulder is kept)
static const int SHOULDER_CINFINITY_REINHARD = 1;
static const int GAMUT_COMPRESSION_BT709 = 0;
static const int GAMUT_COMPRESSION_P3 = 1;
static const int GAMUT_COMPRESSION_BT2020 = 2;
static const int GAMUT_CLIP_BT709 = 3;
static const int GAMUT_CLIP_P3 = 4;
static const int GAMUT_CLIP_BT2020 = 5;

bool IsGamutClipMode(int mode) {
  return mode >= GAMUT_CLIP_BT709 && mode <= GAMUT_CLIP_BT2020;
}

float3 BT709ToCompressionTarget(float3 color, int mode);

// Override the complete formation data together when using custom primaries.
// Prism Default primaries: BT.2020, D65, good for BT.709-rendered games.
#define PRISM_DEFAULT_INSET float3x3( \
  0.579479914f, 0.374371692f, 0.046148397f, \
  0.080419268f, 0.831769730f, 0.087811001f, \
  0.036042467f, 0.131647981f, 0.832309538f)
#define PRISM_DEFAULT_OUTSET float3x3( \
  1.841297735f, -0.826391411f, -0.014906333f, \
  -0.172487462f, 1.300086474f, -0.127599012f, \
  -0.052453185f, -0.169850960f, 1.222304163f)
// Formation RGB to XYZ, corresponding to the default inset and outset.
#define PRISM_DEFAULT_INSET_TO_XYZ float3x3( \
  0.688188637f, 0.093439513f, 0.168827776f, \
  0.264387373f, 0.741796144f, -0.006183517f, \
  -0.034824251f, -0.022460100f, 1.146342119f)

// Prism High Integration primaries: BT.2020, D65, ideal for extremely wide colors.
#define PRISM_HIGH_INTEGRATION_INSET float3x3( \
  0.549737516f, 0.371638297f, 0.078624190f, \
  0.139220197f, 0.719788111f, 0.140991690f, \
  0.089362351f, 0.175562933f, 0.735074705f)
#define PRISM_HIGH_INTEGRATION_OUTSET float3x3( \
  2.094701286f, -1.077278804f, -0.017422490f, \
  -0.372709243f, 1.649163258f, -0.276454015f, \
  -0.165634190f, -0.262917185f, 1.428551392f)
#define PRISM_HIGH_INTEGRATION_INSET_TO_XYZ float3x3( \
  0.700666760f, 0.098003586f, 0.151785581f, \
  0.166907707f, 0.931377814f, -0.098285521f, \
  -0.161373328f, -0.074164267f, 1.324595363f)

// Prism Low Integration primaries: BT.709, D65, with the authored inset and inverse.
#define PRISM_LOW_INTEGRATION_INSET float3x3( \
  0.867543565f, 0.121725161f, 0.010731281f, \
  0.036333326f, 0.900352695f, 0.063313977f, \
  0.017961372f, 0.064719802f, 0.917318811f)
#define PRISM_LOW_INTEGRATION_OUTSET float3x3( \
  1.159292753f, -0.156534887f, -0.002757875f, \
  -0.045411797f, 1.122345615f, -0.076933818f, \
  -0.019495344f, -0.076120105f, 1.095615466f)
#define PRISM_LOW_INTEGRATION_INSET_TO_XYZ float3x3( \
  0.458324583f, 0.323041452f, 0.169089893f, \
  0.212626350f, 0.763885721f, 0.023487929f, \
  -0.001533722f, 0.058397184f, 1.032194306f)

struct Config {
  // Display and tonal reference values.
  float tone_map_peak;
  float3 anchor_in;
  float3 anchor_out;

  // Resolved formation data: outset is the inverse of inset.
  float3x3 inset_matrix;
  float3x3 outset_matrix;

  // Precomputed by the primary authoring tool or supplied by the integration.
  float3 y_weights;

  // Tone-map shoulder configuration.
  float cinfinite_rolloff_compression_strength;
  int contrast_function;

  // Grading controls.
  float highlight_intensity;
  float shadow_brightness;
  float contrast;
  float saturation;
  float highlight_saturation;
  float blowout;
  float deep_shadow;
  float highlight_definition;
  float shadow_softness;

  int gamut_compression_mode;
  float tone_map_white_clip;
  int shoulder_mode;
  bool gamut_expansion_guard;
};

namespace config {

// Supply all formation arguments together to override Prism Default primaries.
Config CreateResolved(
    float tone_map_peak,
    float3 anchor_in = 0.18f,
    float3 anchor_out = 0.18f,
    float3x3 inset_matrix = PRISM_DEFAULT_INSET,
    float3x3 outset_matrix = PRISM_DEFAULT_OUTSET,
    float3x3 inset_to_xyz = PRISM_DEFAULT_INSET_TO_XYZ,
    float cinfinite_rolloff_compression_strength = 1.5f,
    int contrast_function = CONTRAST_FUNCTION_POW,
    float highlight_intensity = 1.f,
    float shadow_brightness = 1.f,
    float contrast = 1.f,
    float saturation = 1.f,
    float highlight_saturation = 1.f,
    float blowout = 0.f,
    float deep_shadow = 0.f,
    float highlight_definition = 1.f,
    float shadow_softness = 1.f,
    float tone_map_white_clip = 100.f,
    int shoulder_mode = SHOULDER_CINFINITY_REINHARD,
    // Clip to BT.709 for SDR or Display P3 for HDR (default).
    int gamut_compression_mode = GAMUT_CLIP_P3,
    bool gamut_expansion_guard = true) {
  const Config config = {
      tone_map_peak,
      anchor_in,
      anchor_out,
      inset_matrix,
      outset_matrix,
      inset_to_xyz[1],
      cinfinite_rolloff_compression_strength,
      contrast_function,
      highlight_intensity,
      shadow_brightness,
      contrast,
      saturation,
      highlight_saturation,
      blowout,
      deep_shadow,
      highlight_definition,
      shadow_softness,
      gamut_compression_mode,
      tone_map_white_clip,
      shoulder_mode,
      gamut_expansion_guard
  };
  return config;
}

}  // namespace config

float ComputeCInfinityTransition(float position) {
  position = saturate(position);
  return 1.f / (1.f + exp2((1.f - 2.f * position) / (position * (1.f - position))));
}

float3 ComputeCInfinityTransition(float3 position) {
  position = saturate(position);
  return 1.f / (1.f + exp2((1.f - 2.f * position) / (position * (1.f - position))));
}

// XYZ Y of a color already expressed in the configured inset Prism basis.
float XYZY(float3 color, Config config) {
  return dot(color, config.y_weights);
}

// The authored white maps to equal formation RGB. Scale it to the requested Y.
float3 YNeutral(float y, Config config) {
  const float neutral = y / dot(config.y_weights, 1.f.xxx);
  return neutral.xxx;
}

// Scales the residual orthogonal to the XYZ Y functional.
// dot(result, y_weights) == dot(color, y_weights), apart from FP error.
float3 ApplyYChromaScale(float3 color, float chroma_scale, Config config) {
  const float y = XYZY(color, config);
  const float3 neutral = YNeutral(y, config);
  const float3 direction = color - neutral;
  // Outside the hull retain original chroma rather than abruptly applying
  // the full increase at the boundary.
  if (chroma_scale > 1.f && all(neutral >= 0.f.xxx)) {
    float boundary = 1e30f;
    [unroll] for (int i = 0; i < 3; ++i) {
      if (direction[i] < 0.f) boundary = min(boundary, neutral[i] / -direction[i]);
    }
    if (boundary < 1e29f) {
      const float headroom = max(boundary - 1.f, 0.f);
      chroma_scale = 1.f + (headroom > 0.f ? Neutwo(chroma_scale - 1.f, headroom) : 0.f);
    }
  }
  if (chroma_scale > 1.f && IsGamutClipMode(config.gamut_compression_mode)) {
    const float peak = max(config.tone_map_peak, 1e-6f);
    const float3 origin = BT709ToCompressionTarget(mul(config.outset_matrix, neutral), config.gamut_compression_mode);
    const float3 delta = BT709ToCompressionTarget(mul(config.outset_matrix, direction), config.gamut_compression_mode);
    if (all(origin >= 0.f)) {
      float boundary = 1e30f;
      [unroll] for (int i = 0; i < 3; ++i) {
        if (delta[i] < 0.f) boundary = min(boundary, origin[i] / -delta[i]);
        else if (delta[i] > 0.f) boundary = min(boundary, max(peak - origin[i], 0.f) / delta[i]);
      }
      chroma_scale = min(chroma_scale, max(1.f, boundary));
    }
  }
  return mad(direction, chroma_scale, neutral);
}

// Monotonic and C-infinity continuous anchored tonal grading.
//
// IMPORTANT:
// This function operates in the inset Prism basis.
float3 ApplyAnchoredTonalGrading(
    float3 color,
    float3 anchor_in = 0.18f,
    float3 anchor_out = 0.18f,
    float contrast = 1.f,
    float flare = 0.f,
    float highlight_contrast = 1.f,
    float shadow_contrast = 1.f,
    float highlights = 1.f,
    float shadows = 1.f) {
  [branch]
  if (contrast == 1.f
      && flare == 0.f
      && highlight_contrast == 1.f
      && shadow_contrast == 1.f
      && highlights == 1.f
      && shadows == 1.f
      && all(anchor_in == anchor_out)) {
    return color;
  }

  float3 ax = abs(color);
  float3 normalized = ax / anchor_in;
  float3 contrasted_normalized;

  // Pow contrast (the mod's only contrast function)
  float3 exponent = max(contrast, 0.f);
  [branch]
  if (flare > 0.f) {
    float3 shadow_distance = saturate(1.f - normalized);
    float3 flat_shadow_weight = exp2(-normalized / shadow_distance);
    exponent *= mad(flat_shadow_weight, flare / (normalized + flare), 1.f);
  }
  contrasted_normalized = pow(max(normalized, 1e-30f), exponent);

  // Broad highlight contrast.
  [branch]
  if (highlight_contrast != 1.f) {
    float3 highlight_distance = max(contrasted_normalized - 1.f, 0.f);
    float3 highlight_distance_squared = highlight_distance * highlight_distance;
    float3 flat_highlight_distance =
        (1.f + highlight_distance_squared)
        * exp2(-1.f / highlight_distance_squared);

    contrasted_normalized +=
        highlight_distance
        * (pow(1.f + flat_highlight_distance, 0.5f * (highlight_contrast - 1.f)) - 1.f);
  }

  // Broad shadow contrast.
  [branch]
  if (shadow_contrast != 1.f) {
    float3 shadow_distance = saturate(1.f - contrasted_normalized);
    float3 shadow_distance_squared = shadow_distance * shadow_distance;
    float3 flat_shadow_distance =
        shadow_distance_squared
        * shadow_distance
        * exp2(1.f - 1.f / shadow_distance_squared);

    contrasted_normalized *=
        pow(1.f + flat_shadow_distance, shadow_contrast - 1.f);
  }

  // Mirror offsets about the anchor:
  // start at one stop and reach full strength at eight stops.
  [branch]
  if (highlights != 1.f || shadows != 1.f) {
    float3 tonal_stops = log2(contrasted_normalized);
    float3 tonal_displacement = 0.f;

    [branch]
    if (highlights != 1.f) {
      float highlight_adjustment = highlights - 1.f;
      float highlight_displacement =
          highlight_adjustment * mad(1.5f, abs(highlight_adjustment), 0.5f);
      float3 highlight_weight =
          ComputeCInfinityTransition((tonal_stops - 1.f) / 7.f);
      tonal_displacement =
          mad(highlight_displacement, highlight_weight, tonal_displacement);
    }

    [branch]
    if (shadows != 1.f) {
      float shadow_adjustment = shadows - 1.f;
      float shadow_displacement =
          shadow_adjustment * mad(1.5f, abs(shadow_adjustment), 0.5f);
      float3 shadow_weight =
          ComputeCInfinityTransition((-1.f - tonal_stops) / 7.f);
      tonal_displacement =
          mad(shadow_displacement, shadow_weight, tonal_displacement);
    }

    contrasted_normalized *= exp2(tonal_displacement);
  }

  return CopySign(contrasted_normalized * anchor_out, color);
}

// Reinhard core, smoothly joined to identity and a finite white-clip plateau.
float ApplyReinhardCInfinityShoulder(float color, float peak, float anchor, float white_clip) {
  const float magnitude = abs(color);
  peak = max(peak, anchor + 1e-6f);
  const float clip = max(white_clip, peak + max(peak * 1e-6f, 1e-6f));
  if (magnitude <= anchor) return color;
  if (magnitude >= clip) return sign(color) * peak;
  const float range = peak - anchor, length = clip - anchor, distance = magnitude - anchor;
  const float t = distance / length;
  const float q = log(2.f) * (2.f * t - 1.f) / (t * (1.f - t));
  const float log_warp = log(distance / range) + max(q, 0.f) + log(1.f + exp(-abs(q)));
  const float log_base = max(log_warp, 0.f) + log(1.f + exp(-abs(log_warp)));
  const float reinhard = range * (1.f - exp(-log_base));
  const float start_position = distance / min(range / 16.f, length * .25f);
  const float start = start_position >= 1.f ? 1.f : ComputeCInfinityTransition(start_position);
  return sign(color) * (anchor + lerp(distance, reinhard, start));
}
float3 ApplyReinhardCInfinityShoulder(float3 color, float peak, float3 anchor, float white_clip) {
  return float3(ApplyReinhardCInfinityShoulder(color.x, peak, anchor.x, white_clip),
                ApplyReinhardCInfinityShoulder(color.y, peak, anchor.y, white_clip),
                ApplyReinhardCInfinityShoulder(color.z, peak, anchor.z, white_clip));
}

// Post-shoulder chroma grading, driven by the original scene luminance.

float3 ApplyChromaScale(
    float3 color,
    float chroma_scale,
    Config config) {
  if (abs(chroma_scale - 1.f) <= 1e-5f) return color;

  return ApplyYChromaScale(color, chroma_scale, config);
}

// Compute highlight weight with smootherstep on anchor-relative XYZ luminance (Y).
// Start three quarters of a stop below the anchor; keep the full-strength point fixed.
float ComputePrismYHighlightRolloff(float3 color, Config config) {
  const float onset_offset = 0.75f;
  const float luminance = max(0.f, XYZY(color, config));
  const float anchor_luminance = max(XYZY(config.anchor_in, config), 0.000001f);
  const float relative_luminance = max(luminance / anchor_luminance, exp2(-onset_offset));
  const float position = saturate((log2(relative_luminance) + onset_offset) / (2.75f * log2(10.f) + onset_offset));
  return position * position * position
         * mad(position, mad(6.f, position, -15.f), 10.f);
}

float ComputeHighlightSaturationScale(float highlight_rolloff, Config config) {
  const float highlight_weight = highlight_rolloff * highlight_rolloff
                                 * mad(0.5f, highlight_rolloff, 0.5f);
  return mad(config.highlight_saturation - 1.f,
             highlight_weight * (2.f / 3.f),
             1.f);
}

float3 ApplyChromaGrading(float3 color, float highlight_rolloff, Config config) {
  const float strength = saturate(config.blowout * highlight_rolloff);
  const float availability = lerp(1.f, 1.f / (1.f + config.tone_map_peak / max(config.anchor_out.x, 1e-9f)), strength);
  const float amount = config.saturation * ComputeHighlightSaturationScale(highlight_rolloff, config) * availability;
  return ApplyChromaScale(color, amount, config);
}

// Smoothly limit gamut demand to one, avoiding cancellation near zero.
float GamutSmoothUnitLimit(float demand) {
  const float sharpness = 16.f;
  const float zero_offset = 1.f - log2(1.f + exp2(sharpness)) / sharpness;
  float near_zero = 0.f;
  if (!(demand >= 1e-3f)) {
    const float origin_slope = rcp(1.f + exp2(-sharpness));
    near_zero = demand * origin_slope
        * (1.f - 0.5f * sharpness * log(2.f) * (1.f - origin_slope) * demand)
        / (1.f - zero_offset);
    if (demand <= 1e-4f) return near_zero;
  }
  const float limited = 1.f
      - log2(1.f + exp2(sharpness * (1.f - demand))) / sharpness;
  const float mapped_demand = (limited - zero_offset) / (1.f - zero_offset);
  if (demand >= 1e-3f) return mapped_demand;
  const float transition_position = (demand - 1e-4f) / 9e-4f;
  const float transition = rcp(
      1.f + exp2((1.f - 2.f * transition_position)
                 / (transition_position * (1.f - transition_position))));
  return lerp(near_zero, mapped_demand, transition);
}

float3 BT709ToCompressionTarget(float3 color, int mode) {
  if (IsGamutClipMode(mode)) mode -= GAMUT_CLIP_BT709;
  if (mode == GAMUT_COMPRESSION_P3) return mul(BT709_TO_DISPLAYP3_MAT, color);
  if (mode == GAMUT_COMPRESSION_BT2020) return BT709_To_BT2020(color);
  return color;
}

float3 CompressionTargetToBT709(float3 color, int mode) {
  if (IsGamutClipMode(mode)) mode -= GAMUT_CLIP_BT709;
  if (mode == GAMUT_COMPRESSION_P3) return mul(DISPLAYP3_TO_BT709_MAT, color);
  if (mode == GAMUT_COMPRESSION_BT2020) return BT2020_To_BT709(color);
  return color;
}

float3 ApplyGamutExpansionGuard(float3 color, float3 graded_rgb, Config config);

// Apply only tonal grading; chroma grading requires the shoulder result.
// Smoothly dampens per-channel tonal expansion toward luminance scaling
// (f(Y)/Y) in formation space when approaching the target gamut floor.
float3 ApplyGradingOnly(float3 color, Config config) {
  const float3 graded_rgb = ApplyAnchoredTonalGrading(
      color,
      config.anchor_in,
      config.anchor_out,
      config.contrast,
      config.deep_shadow,
      config.highlight_definition,
      config.shadow_softness,
      config.highlight_intensity,
      config.shadow_brightness);
  float3 result = graded_rgb;
  [branch] if (config.gamut_expansion_guard) result = ApplyGamutExpansionGuard(color, graded_rgb, config);
  return result;
}

float3 ApplyGamutExpansionGuard(float3 color, float3 graded_rgb, Config config) {
  const float y = XYZY(color, config);
  if (y <= 1e-9f) return graded_rgb;

  const float y_graded = ApplyAnchoredTonalGrading(
      y.xxx,
      config.anchor_in,
      config.anchor_out,
      config.contrast,
      config.deep_shadow,
      config.highlight_definition,
      config.shadow_softness,
      config.highlight_intensity,
      config.shadow_brightness).x;
  const float3 graded_lum = color * (y_graded / y);
  const float3 origin = BT709ToCompressionTarget(
      mul(config.outset_matrix, graded_lum), config.gamut_compression_mode);
  const float3 delta = BT709ToCompressionTarget(
      mul(config.outset_matrix, graded_rgb - graded_lum), config.gamut_compression_mode);

  float demand = 0.f;
  [unroll] for (int i = 0; i < 3; ++i) {
    if (delta[i] < 0.f) {
      if (origin[i] <= 0.f) return graded_lum;
      demand = max(demand, -delta[i] / origin[i]);
    }
  }
  if (demand <= 0.f) return graded_rgb;

  const float alpha = GamutSmoothUnitLimit(demand) / demand;
  return lerp(graded_lum, graded_rgb, alpha);
}

// Tonal grading, shoulder, then chroma, all in the formation basis.
float3 ApplyWithShoulder(float3 color, Config config) {
  // Neutral chroma grading (saturation 1, highlight saturation 1, no blowout): "ApplyChromaGrading()" computes an amount of exactly 1
  // (highlight scale mad(0, w, 1) = 1, availability lerp(1, x, 0) = 1) and "ApplyChromaScale()" returns the color untouched, whatever
  // the highlight rolloff is, so skip the rolloff and the chroma path (uniform branch, the config comes from the cbuffer).
  const bool chroma_neutral = config.saturation == 1.f && config.highlight_saturation == 1.f && config.blowout == 0.f;
  float highlight_rolloff = 0.f;
  [branch]
  if (!chroma_neutral) {
    highlight_rolloff = ComputePrismYHighlightRolloff(color, config);
  }
  color = ApplyGradingOnly(color, config);
  color = ApplyReinhardCInfinityShoulder(color, config.tone_map_peak, config.anchor_out,
    config.tone_map_white_clip);

  [branch]
  if (!chroma_neutral) {
    color = ApplyChromaGrading(color, highlight_rolloff, config);
  }
  return color;
}

float3 Apply(float3 color, Config config) {
  return ApplyWithShoulder(color, config);
}

// Public BT.709 -> formation -> grade -> tone map -> output BT.709 path.
//
// Matrices follow RenoDX's convention:
//   formation = mul(inset_matrix, bt709);
//   bt709     = mul(outset_matrix, formation);
//
// outset_matrix is the inverse of inset_matrix.
//
// Output gamut handling is a clip of the target gamut (Display P3 for the mod); the return value is linear BT.709.
float3 BT709(float3 bt709, Config config) {
  float3 color = mul(config.inset_matrix, bt709);
  color = ApplyWithShoulder(color, config);
  const float3 target = BT709ToCompressionTarget(mul(config.outset_matrix, color), config.gamut_compression_mode);
  const float3 output709 = CompressionTargetToBT709(clamp(target, 0.f, max(config.tone_map_peak, 1e-6f)), config.gamut_compression_mode);
  return ZeroNaN(output709);
}

}  // namespace Prism

#endif  // SS2_PRISM_HLSL
