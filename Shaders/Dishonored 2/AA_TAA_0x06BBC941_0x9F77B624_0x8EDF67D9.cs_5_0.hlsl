#include "../Includes/Common.hlsl"

#ifndef USE_ORIGINAL_TAA
#define USE_ORIGINAL_TAA 0 // 0: Garamond, 1: original TAA
#endif

// Original TAA in Dishonored 2: _06BBC941 (RGB history), _8EDF67D9 (YCoCg history). Death of the Outsider: _9F77B624 (RGB history).
struct postfx_luminance_autoexposure_t
{
   float EngineLuminanceFactor;   // Offset:    0
   float LuminanceFactor;         // Offset:    4
   float MinLuminanceLDR;         // Offset:    8
   float MaxLuminanceLDR;         // Offset:   12
   float MiddleGreyLuminanceLDR;  // Offset:   16
   float EV;                      // Offset:   20
   float Fstop;                   // Offset:   24
   uint PeakHistogramValue;       // Offset:   28
};

cbuffer PerInstanceCB : register(b2)
{
   // xy ?, zw size
   float4 cb_positiontoviewtexture : packoffset(c0);
   // xy size, zw inverse size
   float4 cb_taatexsize : packoffset(c1);
   // xy dithering randomization value, zw size
   float4 cb_taaditherandviewportsize : packoffset(c2);
   float4 cb_postfx_tonemapping_tonemappingparms : packoffset(c3);
   float4 cb_postfx_tonemapping_tonemappingcoeffsinverse1 : packoffset(c4);
   float4 cb_postfx_tonemapping_tonemappingcoeffsinverse0 : packoffset(c5);
   float4 cb_postfx_tonemapping_tonemappingcoeffs1 : packoffset(c6);
   float4 cb_postfx_tonemapping_tonemappingcoeffs0 : packoffset(c7);
   uint2 cb_postfx_luminance_exposureindex : packoffset(c8);
   float2 cb_prevresolutionscale : packoffset(c8.z);
#if _8EDF67D9
   float cb_env_tonemapping_white_level : packoffset(c9);
   float cb_taaamount : packoffset(c9.y);
   float cb_postfx_luminance_customevbias : packoffset(c9.z);
#else
   float cb_env_autoexp_adapt_max_luminance : packoffset(c9);
   float cb_view_white_level : packoffset(c9.y);
   float cb_taaamount : packoffset(c9.z);
   float cb_postfx_luminance_customevbias : packoffset(c9.w);
#endif
}

#if !_8EDF67D9
// Dishonored 2 used this name for this variable, which was renamed to a better name for DOTO
static const float cb_env_tonemapping_white_level = cb_env_autoexp_adapt_max_luminance;
#endif

cbuffer PerViewCB : register(b1)
{
   float4 cb_alwaystweak : packoffset(c0);
   float4 cb_viewrandom : packoffset(c1);
   float4x4 cb_viewprojectionmatrix : packoffset(c2);
   float4x4 cb_viewmatrix : packoffset(c6);
   // xy apparently zero and zw appearently one? seemengly unrelated from jitters
   float4 cb_subpixeloffset : packoffset(c10);
   float4x4 cb_projectionmatrix : packoffset(c11);
   float4x4 cb_previousviewprojectionmatrix : packoffset(c15);
   float4x4 cb_previousviewmatrix : packoffset(c19);
   float4x4 cb_previousprojectionmatrix : packoffset(c23);
   float4 cb_mousecursorposition : packoffset(c27);
   float4 cb_mousebuttonsdown : packoffset(c28);
   // Jitters in UV space. xy current frame, zw previous frame.
   float4 cb_jittervectors : packoffset(c29);
   float4x4 cb_inverseviewprojectionmatrix : packoffset(c30);
   float4x4 cb_inverseviewmatrix : packoffset(c34);
   float4x4 cb_inverseprojectionmatrix : packoffset(c38);
   // xy are the rendering resolution
   float4 cb_globalviewinfos : packoffset(c42);
   float3 cb_wscamforwarddir : packoffset(c43);
   uint cb_alwaysone : packoffset(c43.w);
   float3 cb_wscamupdir : packoffset(c44);
   // This seems to be true at all times for TAA
   uint cb_usecompressedhdrbuffers : packoffset(c44.w);
   float3 cb_wscampos : packoffset(c45);
   float cb_time : packoffset(c45.w);
   float3 cb_wscamleftdir : packoffset(c46);
   float cb_systime : packoffset(c46.w);
   float2 cb_jitterrelativetopreviousframe : packoffset(c47);
   float2 cb_worldtime : packoffset(c47.z);
   float2 cb_shadowmapatlasslicedimensions : packoffset(c48);
   float2 cb_resolutionscale : packoffset(c48.z);
   float2 cb_parallelshadowmapslicedimensions : packoffset(c49);
   float cb_framenumber : packoffset(c49.z);
   uint cb_alwayszero : packoffset(c49.w);
}

SamplerState smp_linearclamp_s : register(s0);
// The history of TAA (the accumulation of the previous frames). Either R11G11B10F or R16G16B16A16F (same format as rw_taahistory_write)
Texture2D<float3> ro_taahistory_read : register(t0);
// MVs on x and y, default initialized values on z and w
Texture2D<float4> ro_motionvectors : register(t1);
// Jittered color buffer (pre-TAA)
Texture2D<float4> ro_viewcolormap : register(t2);
StructuredBuffer<postfx_luminance_autoexposure_t> ro_postfx_luminance_buffautoexposure : register(t3);
// The output history of our TAA. Either R11G11B10F or R16G16B16A16F
RWTexture2D<float3> rw_taahistory_write : register(u0);
// De-jittered color output. Either R11G11B10F or R16G16B16A16F
RWTexture2D<float3> rw_taaresult : register(u1);

#if !USE_ORIGINAL_TAA // Garamond

#ifndef VIEWPORT_SIZE
#define VIEWPORT_SIZE cb_taatexsize.xy
#endif

#ifndef INV_VIEWPORT_SIZE
#define INV_VIEWPORT_SIZE cb_taatexsize.zw
#endif

#ifndef MIN_ALPHA
#define MIN_ALPHA 0.04
#endif

// Replicate what the game's native TAA is doing
// pre and post tonemap.
//

float3 pre_tonemap(float3 color, const float exposure, const float factor)
{
    // Re-apply the original TAA tonemap
    //color = cb_usecompressedhdrbuffers != 0 ? color * factor : color;
    //color = max(0.0, color);
    //color = min(cb_env_tonemapping_white_level, color);
    //return color * exposure;
    return color;
}

float3 post_tonemap(float3 color, const float exposure, const float factor)
{
    //color *= rcp(exposure);
    //color = cb_usecompressedhdrbuffers != 0 ? color * rcp(factor) : color;
    return color;
}

// Keep the same Y for the tonemap and history clipping so clipping chroma can't change the inverse tonemap denominator.
float3 tonemap_to_ycocg(float3 color)
{
    const float y = GetLuminance(color);
    const float co = dot(color, float3(0.5, 0.0, -0.5));
    const float cg = dot(color, float3(-0.25, 0.5, -0.25));
    return float3(y, co, cg) * rcp(max(1e-6, 1.0 + y));
}

float3 inv_tonemap_from_ycocg(float3 color)
{
    // Co = (R - B) / 2, Cg = (G - (R + B) / 2) / 2. Recover (R + B) / 2 from Rec.709 Y.
    const float rb = dot(color, float3(1.0, Rec709_Luminance.b - Rec709_Luminance.r, -2.0 * Rec709_Luminance.g));
    const float3 rgb = float3(rb + color.y, rb + 2.0 * color.z, rb - color.y);
    return rgb * rcp(max(1e-6, 1.0 - color.x));
}

float3 sample_catmull_rom_aprox(Texture2D<float3> tex, SamplerState smp, float2 uv)
{
    const float2 f = frac(uv * VIEWPORT_SIZE - 0.5);
    const float2 tc = uv - f * INV_VIEWPORT_SIZE;
    const float2 f2 = f * f;
    const float2 f3 = f2 * f;

    // Catmull-Rom weights.
    const float2 w0 = f2 - 0.5 * (f3 + f);
    const float2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    const float2 w3 = 0.5 * (f3 - f2);
    const float2 w2 = 1.0 - w0 - w1 - w3;
    const float2 w12 = w1 + w2;

    // Texel coords.
    // Only the previous frame's viewport contains valid history when resolution scaling is active.
    const float2 max_uv = cb_prevresolutionscale - 0.5 * cb_positiontoviewtexture.zw;
    const float2 tc0 = clamp((tc - INV_VIEWPORT_SIZE) * cb_prevresolutionscale, 0.0, max_uv);
    const float2 tc3 = clamp((tc + 2.0 * INV_VIEWPORT_SIZE) * cb_prevresolutionscale, 0.0, max_uv);
    const float2 tc12 = clamp((tc + w2 / w12 * INV_VIEWPORT_SIZE) * cb_prevresolutionscale, 0.0, max_uv);

    // Combined weights.
    const float w12w0 = w12.x * w0.y;
    const float w0w12 = w0.x * w12.y;
    const float w12w12 = w12.x * w12.y;
    const float w3w12 = w3.x * w12.y;
    const float w12w3 = w12.x * w3.y;

    float3 c = tex.SampleLevel(smp, float2(tc12.x, tc0.y), 0.0).xyz * w12w0;
    c += tex.SampleLevel(smp, float2(tc0.x, tc12.y), 0.0).xyz * w0w12;
    c += tex.SampleLevel(smp, tc12, 0.0).xyz * w12w12;
    c += tex.SampleLevel(smp, float2(tc3.x, tc12.y), 0.0).xyz * w3w12;
    c += tex.SampleLevel(smp, float2(tc12.x, tc3.y), 0.0).xyz * w12w3;

    // Normalize.
    c *= rcp(w12w0 + w0w12 + w12w12 + w3w12 + w12w3);

    return c;
}

float3 clip_to_aabb(float3 color, float3 minc, float3 maxc)
{
    const float3 center = (minc + maxc) * 0.5;
    const float3 extent = (maxc - minc) * 0.5 + 1e-3;
    const float3 offset = color - center;
    const float3 units = abs(offset * rcp(extent));
    const float max_unit = max(max(units.x, units.y), max(units.z, 1.0));
    return center + offset * rcp(max_unit);
}

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    // Neighborhood offsets.
    const int2 offsets[8] = {
        int2(-1, -1),
        int2(0, -1),
        int2(1, -1),
        int2(-1, 0),
        int2(1, 0),
        int2(-1, 1),
        int2(0, 1),
        int2(1, 1)
    };

    const float2 uv = (dtid.xy + 0.5) * INV_VIEWPORT_SIZE;

    // From the game's native TAA.
    const float r0z = ro_postfx_luminance_buffautoexposure[cb_postfx_luminance_exposureindex.y].EngineLuminanceFactor;
    float r0w = exp2(-cb_postfx_luminance_customevbias);
    r0w = r0z * r0w; // Exposure?
#if _8EDF67D9
    const float r1w = 1.0; // This variant has no view white level in b2.
#else
    const float r1w = cb_view_white_level * r0z; // Compression factor?
#endif

    float3 color = ro_viewcolormap.Load(int3(dtid.xy, 0)).xyz;
    color.xyz = pre_tonemap(color.xyz, r0w, r1w);
    color.xyz = tonemap_to_ycocg(color.xyz);

    // Find the longest motion vector and
    // calculate variance box in 3x3 neighborhood.
    //

    // The longest motion vector.
    float2 longest_mv = ro_motionvectors.Load(int3(dtid.xy, 0)).xy;

    // Variance box.
    float3 m1 = color.xyz;
    float3 m2 = color.xyz * color.xyz;
    float3 minn = color.xyz;
    float3 maxn = color.xyz;

    [unroll]
    for (int i = 0; i < 8; ++i) {
        // The longest motion vector.
        const float2 mv = ro_motionvectors.Load(int3(dtid.xy + offsets[i], 0)).xy;
        longest_mv = dot(mv, mv) > dot(longest_mv, longest_mv) ? mv : longest_mv;

        // Variance box.
        float3 c = ro_viewcolormap.Load(int3(dtid.xy + offsets[i], 0)).xyz;
        c = pre_tonemap(c, r0w, r1w);
        c = tonemap_to_ycocg(c);
        m1 += c;
        m2 += c * c;
        minn = min(minn, c);
        maxn = max(maxn, c);
    }

    // Variance box.
    m1 /= 9.0;
    m2 /= 9.0;
    const float3 sigma = sqrt(max(0.0, m2 - m1 * m1));
    const float velocity = length(longest_mv * VIEWPORT_SIZE);
    const float gamma = lerp(1.5, 0.75, saturate(velocity / 20.0));
    const float3 minc = m1 - gamma * sigma;
    const float3 maxc = m1 + gamma * sigma;

    //

    // Sample history.
    // Reproject into the previous viewport before computing the filter weights.
    const float2 motion_scale = cb_taaditherandviewportsize.zw * INV_VIEWPORT_SIZE;
    const float2 prev_uv = (uv - longest_mv * motion_scale) * (cb_prevresolutionscale / cb_resolutionscale);
    float3 history = sample_catmull_rom_aprox(ro_taahistory_read, smp_linearclamp_s, prev_uv);
    history = tonemap_to_ycocg(history);

    // Clip history.
    history = clamp(history, minn, maxn);
    history = clip_to_aabb(history, minc, maxc);

    // Calculate the alpha (final blend).
    float alpha = lerp(MIN_ALPHA, 0.2, saturate(velocity / 30.0));
    alpha = max(alpha, saturate(0.01 * history.x * rcp(abs(color.x - history.x))));

    // The final color.
    color.xyz = lerp(history, color.xyz, alpha);

    color.xyz = inv_tonemap_from_ycocg(color.xyz);
    rw_taahistory_write[dtid.xy] = color;
    color.xyz = post_tonemap(color.xyz, r0w, r1w);
    rw_taaresult[dtid.xy] = color;
}

#else // USE_ORIGINAL_TAA

#define DISPATCH_BLOCK 16

#define DISABLE_TAA 0
// This fixes highlights being clipped in a couple places, and possibly avoids HDR colors from being clipped, and blacks from being raised
#define DISABLE_CLAMP (!_8EDF67D9)
// This is "optional" as the output looks similar with and without it, but it should help improve the quality of TAA,
// the only reason they tonemapped was to theoretically store in UNORM textures (which only take a 0-1 SDR range),
// but then they actually stored TAA in float textures, and undid the tonemapping when reading them back,
// so it would have just lowered the quality of it really (I don't think they did this to normalize the history by the exposure of the previous frames, as that's not part of TM).
// Somehow this causes raised blacks when on...
#define DISABLE_TONEMAP 0
#define ALLOW_HDR_DITHER (!_8EDF67D9)
// This fixes the red/blue/green random colors that generate in bloom
#define DISABLE_DITHER (!_8EDF67D9)

// One texel of padding on each side of the 16x16 group.
groupshared float4 tileColorAndSpeedSq[DISPATCH_BLOCK + 2][DISPATCH_BLOCK + 2];
groupshared float2 tileMotion[DISPATCH_BLOCK + 2][DISPATCH_BLOCK + 2];

float3 linearize(float3 value)
{
#if 0 // Disabled //TODO
   return value;
#elif !DISABLE_CLAMP
   return sqr(value);
#else // Made safe
   return sqr(abs(value)) * sign(value);
   //return sqr(value);
#endif
}

float3 vanillaTonemap_Inverse(float3 inputColor, bool inverse = false)
{
#if 1 // OG inv TM
   inverse = true;
   // Some threshold to skip tonemapping, or treat highlights differently.
   // Unless this threshold is 0, the tonemapper output won't be contiguous,
   // unless both "cb_postfx_tonemapping_tonemappingcoeffs0" and "cb_postfx_tonemapping_tonemappingcoeffs1" were equal,
   // or were specifically calculated to match at the threshold point (which is probably what's happening).
   bool3 tonemapThreshold = inputColor < (inverse ? cb_postfx_tonemapping_tonemappingparms.y : cb_postfx_tonemapping_tonemappingparms.x);

   // This isn't the actual inverse tonemap formula, it's just called inverse anyway for some reason
   float4 tonemappingCoeffs0 = inverse ? cb_postfx_tonemapping_tonemappingcoeffsinverse0 : cb_postfx_tonemapping_tonemappingcoeffs0;
   float4 tonemappingCoeffs1 = inverse ? cb_postfx_tonemapping_tonemappingcoeffsinverse1 : cb_postfx_tonemapping_tonemappingcoeffs1;

   float3 outputColor;
   float4 tonemappingCoeffs;
   // This is an "advanced" version of Reinhard with levels and other kind of curves/scaling (it seemengly supports negative input values properly).
   // Unless the coefficients have very specific values, this will not compress to exactly 0-1, and could end up clipping.
   // The tonemap coefficients are probably something like this:
   // x: exposure/brightness scaling (dividend). Likely close or identical to "y". Neutral value at 1.
   // y: exposure/brightness scaling (divisor). Likely close or identical to "x". Neutral value at 1.
   // z: additive brightness levelling. This can be used to raise or crush (clip) blacks. Neutral value at 0. This should generally be lower than "w".
   // w: neutral Reinhard value at 1. It's likely that it often revolves around that value.
   tonemappingCoeffs = tonemapThreshold.r ? tonemappingCoeffs0.xyzw : tonemappingCoeffs1.xyzw;
   outputColor.r = ((tonemappingCoeffs.x * inputColor.r) + tonemappingCoeffs.z) / ((tonemappingCoeffs.y * inputColor.r) + tonemappingCoeffs.w);

   tonemappingCoeffs = tonemapThreshold.g ? tonemappingCoeffs0.xyzw : tonemappingCoeffs1.xyzw;
   outputColor.g = ((tonemappingCoeffs.x * inputColor.g) + tonemappingCoeffs.z) / ((tonemappingCoeffs.y * inputColor.g) + tonemappingCoeffs.w);

   tonemappingCoeffs = tonemapThreshold.b ? tonemappingCoeffs0.xyzw : tonemappingCoeffs1.xyzw;
   outputColor.b = ((tonemappingCoeffs.x * inputColor.b) + tonemappingCoeffs.z) / ((tonemappingCoeffs.y * inputColor.b) + tonemappingCoeffs.w);

   return outputColor;
#else
   float4 tonemappingCoeffs0 = inverse ? cb_postfx_tonemapping_tonemappingcoeffsinverse0 : cb_postfx_tonemapping_tonemappingcoeffs0;
   float4 tonemappingCoeffs1 = inverse ? cb_postfx_tonemapping_tonemappingcoeffsinverse1 : cb_postfx_tonemapping_tonemappingcoeffs1;

   float3 outputColor0 = (tonemappingCoeffs0.z - (tonemappingCoeffs0.w * inputColor.rgb)) / ((tonemappingCoeffs0.y * inputColor.rgb) - tonemappingCoeffs0.x);
   float3 outputColor1 = (tonemappingCoeffs1.z - (tonemappingCoeffs1.w * inputColor.rgb)) / ((tonemappingCoeffs1.y * inputColor.rgb) - tonemappingCoeffs1.x);

   //TODO: add threshold? Or actually, pick based on the distance from validity...
   bool3 valid0 = outputColor0 < (inverse ? cb_postfx_tonemapping_tonemappingparms.y : cb_postfx_tonemapping_tonemappingparms.x);
   bool3 valid1 = outputColor1 >= (inverse ? cb_postfx_tonemapping_tonemappingparms.y : cb_postfx_tonemapping_tonemappingparms.x);

   float3 outputColor = 0.0;
   if (valid0.r && valid1.r)
      outputColor.r = max(outputColor0.r, outputColor1.r);
   else if (valid0.r)
      outputColor.r = outputColor0.r;
   else if (valid1.r)
      outputColor.r = outputColor1.r;
   if (valid0.g && valid1.g)
      outputColor.g = max(outputColor0.g, outputColor1.g);
   else if (valid0.g)
      outputColor.g = outputColor0.g;
   else if (valid1.g)
      outputColor.g = outputColor1.g;
   if (valid0.b && valid1.b)
      outputColor.b = max(outputColor0.b, outputColor1.b);
   else if (valid0.b)
      outputColor.b = outputColor0.b;
   else if (valid1.b)
      outputColor.b = outputColor1.b;
   return outputColor;
#endif
}

// This doesn't seem to make much sense given that TAA was running before tonemapping and storing its history on a linear (R11G11B10F) texture.
// My guess is that they first wrote TAA on a R8G8B8A8 UNORM texture, and hence applied gamma and tonemap to it, and then converted to storing it in linear space and forgot about it.
// The "inverse" parameter is to use the approximate inverse tonemapper TAA came with, but our implementation is more accurate.
float3 vanillaTonemap(float3 inputColor, bool inverse = false)
{
#if 0 // TAA doesn't need tonemapping to work properly, in fact, it's probably worse (and more expensive) to run it (actually this breaks the output)
   return inputColor;
#endif
#if DISABLE_TONEMAP
   if (inverse)
   {
    return inputColor * (vanillaTonemap_Inverse(MidGray) / MidGray);
   }
   else
   {
    return inputColor * (MidGray / vanillaTonemap_Inverse(MidGray));
   }
#endif
#if _9F77B624 && !DISABLE_CLAMP // LUMA: removed unnecessary clamp that clips colors (this was only done in DOTO)
   if (inverse)
   {
      inputColor = min(inputColor, 1.0);
   }
#endif
   // Some threshold to skip tonemapping, or treat highlights differently.
   // Unless this threshold is 0, the tonemapper output won't be contiguous,
   // unless both "cb_postfx_tonemapping_tonemappingcoeffs0" and "cb_postfx_tonemapping_tonemappingcoeffs1" were equal,
   // or were specifically calculated to match at the threshold point (which is probably what's happening).
   bool3 tonemapThreshold = inputColor < (inverse ? cb_postfx_tonemapping_tonemappingparms.y : cb_postfx_tonemapping_tonemappingparms.x);

   // This isn't the actual inverse tonemap formula, it's just called inverse anyway for some reason
   float4 tonemappingCoeffs0 = inverse ? cb_postfx_tonemapping_tonemappingcoeffsinverse0 : cb_postfx_tonemapping_tonemappingcoeffs0;
   float4 tonemappingCoeffs1 = inverse ? cb_postfx_tonemapping_tonemappingcoeffsinverse1 : cb_postfx_tonemapping_tonemappingcoeffs1;

   float3 outputColor;
   float4 tonemappingCoeffs;
   // This is an "advanced" version of Reinhard with levels and other kind of curves/scaling (it seemengly supports negative input values properly).
   // Unless the coefficients have very specific values, this will not compress to exactly 0-1, and could end up clipping.
   // The tonemap coefficients are probably something like this:
   // x: exposure/brightness scaling (dividend). Likely close or identical to "y". Neutral value at 1.
   // y: exposure/brightness scaling (divisor). Likely close or identical to "x". Neutral value at 1.
   // z: additive brightness levelling. This can be used to raise or crush (clip) blacks. Neutral value at 0. This should generally be lower than "w".
   // w: neutral Reinhard value at 1. It's likely that it often revolves around that value.
   tonemappingCoeffs = tonemapThreshold.r ? tonemappingCoeffs0.xyzw : tonemappingCoeffs1.xyzw;
   outputColor.r = ((tonemappingCoeffs.x * inputColor.r) + tonemappingCoeffs.z) / ((tonemappingCoeffs.y * inputColor.r) + tonemappingCoeffs.w);

   tonemappingCoeffs = tonemapThreshold.g ? tonemappingCoeffs0.xyzw : tonemappingCoeffs1.xyzw;
   outputColor.g = ((tonemappingCoeffs.x * inputColor.g) + tonemappingCoeffs.z) / ((tonemappingCoeffs.y * inputColor.g) + tonemappingCoeffs.w);

   tonemappingCoeffs = tonemapThreshold.b ? tonemappingCoeffs0.xyzw : tonemappingCoeffs1.xyzw;
   outputColor.b = ((tonemappingCoeffs.x * inputColor.b) + tonemappingCoeffs.z) / ((tonemappingCoeffs.y * inputColor.b) + tonemappingCoeffs.w);

   return outputColor;
}

#if _8EDF67D9
// This is a lower quality TAA version, with less luminance stuff, no "cb_usecompressedhdrbuffers" and less samples from the previous frame
// Both variants actually use nine history taps. This one stores YCoCg and measures luminance directly in Y.
float3 EncodeHistory(float3 color)
{
   float co = color.r - color.b;
   float t = co * 0.5 + color.b;
   float cg = color.g - t;
   return float3(cg * 0.5 + t, co, cg);
}

float3 DecodeHistory(float3 color)
{
   float t = color.x - color.z * 0.5;
   float b = t - color.y * 0.5;
   return float3(color.y + b, color.z + t, b);
}

float HistoryLuminance(float3 color)
{
   return color.x; // YCoCg luminance
}
#else
float HistoryLuminance(float3 color)
{
   return GetLuminance(color);
}
#endif

// Runs before tonemapping
[numthreads(DISPATCH_BLOCK, DISPATCH_BLOCK, 1)]
void main(uint3 vThreadID : SV_DispatchThreadID, uint3 vGroupID : SV_GroupID, uint3 vThreadIDInGroup : SV_GroupThreadID)
{
#if DISABLE_TAA // Disable TAA
   const uint2 vPixelPosUInt = vGroupID.xy * uint2(DISPATCH_BLOCK, DISPATCH_BLOCK) + vThreadIDInGroup.xy; // Equal to "vThreadID.xy"
   GroupMemoryBarrierWithGroupSync();
   rw_taaresult[vThreadID.xy] = ro_viewcolormap.SampleLevel(smp_linearclamp_s, ((vThreadID.xy + 0.5) * cb_taatexsize.zw) - (cb_jittervectors.xy * float2(1, -1)), 0).rgb; // "fast" dejitter
#else
   // The first 252 threads fill 14 rows, then the first 72 fill the last four.
   const uint lane = vThreadIDInGroup.y * DISPATCH_BLOCK + vThreadIDInGroup.x;
   const uint row = uint((lane + 0.5) * (1.0 / 18.0));
   const uint2 tile = uint2(lane - row * 18, row);
   const int2 groupTopLeftPixelCoords = int2(vThreadID.xy - vThreadIDInGroup.xy) - 1;
   float exposure = ro_postfx_luminance_buffautoexposure[cb_postfx_luminance_exposureindex.y].EngineLuminanceFactor; //TODO: rename. This isn't exposure?
   float biased_exposure = exposure * exp2(-cb_postfx_luminance_customevbias);
#if _8EDF67D9
   const float compression = 1.0;
#else
   const float compression = cb_usecompressedhdrbuffers ? cb_view_white_level * exposure : 1.0;
#endif

   [unroll]
   for (uint offset = 0; offset <= 14; offset += 14)
   {
      uint y = tile.y + offset;
      if (y >= (offset == 0 ? 14 : 18))
         continue;

      int2 pixelCoords = groupTopLeftPixelCoords + int2(tile.x, y);
      float3 sourceColor = ro_viewcolormap.Load(int3(pixelCoords, 0)).xyz * compression;
#if !DISABLE_CLAMP // Disable vanilla clamping (without disabling this, HDR is clamped)
      sourceColor = max(0.0, sourceColor); // Clamp colors below 0
      sourceColor = min(cb_env_tonemapping_white_level, sourceColor); // Clip colors beyond 1 (or whatever the white level was) (hopefully this isn't used to do fades to black)
#endif
      // It's unclear why they'd apply exposure twice (at least in case "cb_usecompressedhdrbuffers" was true)
      sourceColor *= biased_exposure;

      float3 tonemappedColor = vanillaTonemap(sourceColor);

#if _8EDF67D9
      tonemappedColor = EncodeHistory(tonemappedColor);
#endif
      float2 motionVectors = ro_motionvectors.Load(int3(pixelCoords, 0)).xy;
      float motionVectorsSquaredLength = dot(motionVectors.xy, motionVectors.xy); // Sum of x and y squares (needs sqrt to find the length)
      tileColorAndSpeedSq[y][tile.x] = float4(tonemappedColor, motionVectorsSquaredLength);
      tileMotion[y][tile.x] = motionVectors;
   }

   GroupMemoryBarrierWithGroupSync();

   // Actually do TAA

   float2 pixelCoords = (int2)vThreadID.xy + 0.5; // Center around the texel uv

   // Dithering (or film grain)
#if ALLOW_HDR_DITHER // Double the size of film grain
   float2 ditherPixelCoords = (((uint2)vThreadID.xy / 2) * 2) + 0.5;
#else
   float2 ditherPixelCoords = pixelCoords;
#endif
   // The hash operates on the bits of the dot product and builds a float in [1, 2).
   uint ditherI = asuint(dot(ditherPixelCoords.yx + cb_taaditherandviewportsize.yx, float2(214013.15625, 2531011.75)));
   ditherI = ((ditherI * ditherI * 0x00003d73) + 0x000c0ae5) * ditherI;
   ditherI >>= 9;
   ditherI = ditherI + 0x3f800000;
   float dither = (2.0 - asfloat(ditherI)) * 0.6 - 0.3;

   // Read back the colors in chunks
   float3 tonemappedColorSumGamma = 0;
   float3 tonemappedColorSumLinear = 0;
   float3 tonemappedCenterColor = 0;
   float maxSpeedSq = -1;
   uint2 motionPos = 0;
   [unroll]
   for (uint y = 0; y < 3; ++y)
   {
      [unroll]
      for (uint x = 0; x < 3; ++x)
      {
         const uint2 pos = vThreadIDInGroup.xy + uint2(x, y);
         const float4 sampleData = tileColorAndSpeedSq[pos.y][pos.x];
         if (x == 1 && y == 1)
            tonemappedCenterColor = sampleData.xyz;
         tonemappedColorSumGamma += sampleData.xyz;
         tonemappedColorSumLinear += linearize(sampleData.xyz); // Linearize (not needed with LUMA? Actually was it needed at all in DH2 given render here was still linear?)
         if (sampleData.w > maxSpeedSq)
         {
            maxSpeedSq = sampleData.w;
            motionPos = pos;
         }
      }
   }

   const uint samples_num = 9;
   // Nine bilinear taps for the original Catmull-Rom history filter.
   float2 motionVectors = tileMotion[motionPos.y][motionPos.x];
   float2 jitteredPixelCoords = pixelCoords - motionVectors * cb_taaditherandviewportsize.zw;
   float2 prevPixel = jitteredPixelCoords * (cb_prevresolutionscale / cb_resolutionscale);
   float2 base = floor(prevPixel - 0.5) + 0.5;
   float2 f = prevPixel - base;
   float2 f2 = f * f;
   float2 f3 = f2 * f;
   float2 w0 = f2 - 0.5 * (f3 + f);
   float2 w1 = 1.0 + (1.5 * f3 - 2.5 * f2);
   float2 w3 = 0.5 * (f3 - f2);
   float2 w2 = 1.0 - w0 - w1 - w3;
   float2 w12 = w1 + w2;
   const float2 weights[3] = { w0, w12, w3 };
   const float2 coords[3] = { base - 1.0, base + w2 / w12, base + 2.0 };
   const float2 maxUV = cb_prevresolutionscale - 0.5 * cb_positiontoviewtexture.zw;

   float historyTotalColorLuminance = 0;
   float historyColorMinLuminance = 1.00000003e+032;
   float historyColorMaxLuminance = -1.00000003e+032;
   float3 historyColorTMSum = 0;
   [unroll]
   for (uint y = 0; y < 3; ++y)
   {
      [unroll]
      for (uint x = 0; x < 3; ++x)
      {
         float2 historyUV = float2(coords[x].x, coords[y].y) * cb_taatexsize.zw;
         historyUV = clamp(cb_prevresolutionscale * historyUV, 0.0, maxUV);
         float3 historyColorTM = ro_taahistory_read.SampleLevel(smp_linearclamp_s, historyUV, 0).xyz * compression;
         historyColorTMSum += historyColorTM * (weights[x].x * weights[y].y);
         float historyColorLuminance = HistoryLuminance(historyColorTM);
         historyTotalColorLuminance += historyColorLuminance;
         historyColorMinLuminance = min(historyColorMinLuminance, historyColorLuminance);
         historyColorMaxLuminance = max(historyColorMaxLuminance, historyColorLuminance);
      }
   }

   // Lower film grain (up to zero) as we get closer to white
#if ALLOW_HDR_DITHER
   dither = (dither * clamp(abs(1.0 - HistoryLuminance(tonemappedCenterColor)), 0.1, 1.0)) + 1.0; // LUMA: allow a bit of film grain even on white and beyond!
#else
   dither = (dither * (1.0 - HistoryLuminance(tonemappedCenterColor))) + 1.0; // Original version made HDR "compatible"
#endif
#if DISABLE_DITHER
    dither = 1.0;
#endif

   // Scale the sums of samples we summed up to normalize it
   float3 tonemappedColorAverageGamma = tonemappedColorSumGamma / samples_num;
   float3 tonemappedColorAverageLinear = tonemappedColorSumLinear / samples_num;
   float3 linearMinusGamma = tonemappedColorAverageLinear - linearize(tonemappedColorAverageGamma);
#if !DISABLE_CLAMP // Disable clamping and gammification
   linearMinusGamma = max(0.0, linearMinusGamma);
   linearMinusGamma = sqrt(linearMinusGamma);
#else
   linearMinusGamma = sqrt(abs(linearMinusGamma)) * sign(linearMinusGamma); // Made safe for negative values
#endif

#if _8EDF67D9
   // Dither only the center luminance, after computing the neighborhood moments.
   tonemappedCenterColor.x *= dither;
#else
   tonemappedCenterColor *= dither;
#endif
   float3 someTMColor1 = min(tonemappedCenterColor, tonemappedColorAverageGamma - linearMinusGamma);
   float3 someTMColor2 = max(tonemappedCenterColor, tonemappedColorAverageGamma + linearMinusGamma);
   const float minLuminance = 0.1f;
   float colorLuminanceDiff = max(minLuminance, historyColorMaxLuminance - historyColorMinLuminance);
   float colorSomeLuminance = max(minLuminance, HistoryLuminance(tonemappedColorAverageGamma));
   float historyLuminance = max(minLuminance, historyTotalColorLuminance / samples_num);
   float luminanceRange = max(minLuminance, HistoryLuminance(someTMColor2) - HistoryLuminance(someTMColor1));
   float taaHistoryAmount = (historyLuminance * luminanceRange) / (colorLuminanceDiff * colorSomeLuminance);
   taaHistoryAmount = saturate(-1.f + taaHistoryAmount);
   taaHistoryAmount = (taaHistoryAmount * 2.f - 3.f) * sqr(taaHistoryAmount) + 1.f;
   float inverseTaaHistoryAmount = cb_taaamount * taaHistoryAmount + (1.f / 100.f);
   float3 semiFinalTAAColor = lerp(clamp(historyColorTMSum, someTMColor1, someTMColor2), tonemappedCenterColor, inverseTaaHistoryAmount);
   rw_taahistory_write[vThreadID.xy] = semiFinalTAAColor / compression;
#if _8EDF67D9
   semiFinalTAAColor = DecodeHistory(semiFinalTAAColor);
#endif
   rw_taaresult[vThreadID.xy] = (vanillaTonemap(semiFinalTAAColor, true) / biased_exposure) / compression;
#endif
}

#endif // !USE_ORIGINAL_TAA