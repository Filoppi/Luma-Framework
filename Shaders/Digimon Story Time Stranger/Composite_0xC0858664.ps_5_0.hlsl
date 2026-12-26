// Final composite replacement (HDR10 PQ / scRGB / SDR output).
//
// The engine's own pass receives gamma 2.2 encoded scene colour (0x13D78644 encodes the linear
// scene with pow(x, 1/2.2) before TAA/UI) and writes it straight into the back buffer. Earlier
// versions of this shader treated the input as linear, which lifted shadows ~10x and compressed
// highlights. Now the input is decoded back to linear light first (including >1.0 highlights),
// picture parameters run in linear light, and the result is encoded for the active output:
//   * HDR10 PQ: linear BT.709 -> BT.2020, scaled by paper white, pushed through ST.2084 into
//     the R10G10B10A2_UNORM / G2084_NONE_P2020 back buffer.
//   * scRGB: linear nits / 80 into the FP16 scRGB back buffer.
//   * SDR: re-encoded gamma 2.2 into the G22_NONE_P709 back buffer.
//
// Luma's display composition is deliberately kept off (it crashes this game, see main.cpp).
//
// Where the settings come from: reading them out of the Luma settings cbuffer (b13) did not
// work here, that buffer reads as zero at this draw (verified with a corner probe, 2026-11-06),
// which silently took the SDR branch and produced a washed out image. The addon now binds a
// 2x1 RGBA32F at t1 for the duration of this draw, and the cbuffer is kept as a fallback.
//
// Picture parameters (contrast / gamma) deliberately act on linear scene colour before the
// paper white scale: contrast then pivots around the engine's own 0.18 mid grey instead of
// some arbitrary point up in the HDR range, and gamma 1.0 / contrast 1.0 are exact no-ops.

// The engine's own constant buffer, as dumped from the running game.
cbuffer EngineParams : register(b0)
{
    float Exposure;
    float Gamma;    // unused: it only parameterised the gamma curve we removed
    float Contrast; // unused: same
};

Texture2D<float4> tColor : register(t0);
SamplerState sColor : register(s0);

// 2x1 RGBA32F bound by the addon right before this draw.
// Pixel 0:
//   x = DisplayMode (0 SDR, 1 HDR, 2 SDR on HDR)
//   y = paper white nits
//   z = peak white nits
//   w = magic marker, so unrelated state left in t1 cannot be mistaken for this
// Pixel 1:
//   x = contrast (1 = off)
//   y = gamma (1 = off)
//   z = highlight curve index (0 = none, see ApplyHighlightCurve)
//   w = magic marker again, checked independently
Texture2D<float4> tDisplay : register(t1);

// Luma global settings, fallback only. Only the header matters here.
#ifndef LUMA_SETTINGS_CB_INDEX
#define LUMA_SETTINGS_CB_INDEX b13
#endif
cbuffer LumaSettings : register(LUMA_SETTINGS_CB_INDEX)
{
    struct
    {
        float2 SwapchainSize;
        float2 SwapchainInvSize;
        float2 RenderSize;
        float2 RenderInvSize;
        // 0 = SDR, 1 = HDR, 2 = SDR on HDR
        uint   DisplayMode;
        float  PeakWhiteNits;
        float  GamePaperWhiteNits;
        float  UIPaperWhiteNits;
    } LumaSettings : packoffset(c0);
};

// scRGB: 1.0 == 80 nits, and Luma exposes the paper white relative to the same reference.
static const float SRGB_WHITE_NITS = 80.0;
static const float DEFAULT_PAPER_WHITE_NITS = 203.0;
static const float DEFAULT_PEAK_WHITE_NITS = 1000.0;
static const float DISPLAY_MAGIC = 12345.0;
static const float DISPLAY_MAGIC_LINEAR = 12346.0;

// ---------------------------------------------------------------------------
// Highlight curves (HDR only).
//
// Every curve is evaluated in linear scene light, where 1.0 is SDR white, and is then
// normalised so that it passes exactly through 18% grey. That keeps the calibrated mid tones
// identical when switching curves: what changes is only how the range above them is bent.
// The peak white slider is the "white point" of the range: white_point = peak / paper, so a
// display calibrated to 400 nits with paper white 365 only compresses a little, while 1000
// nits leaves a lot of headroom for the curve to roll off into.
// ---------------------------------------------------------------------------

static float3 CurveACES(float3 x)
{
    // Stephen Hill's fitted ACES (RRT + ODT), the version everyone means by "ACES".
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

static float3 CurveHable(float3 x)
{
    // Uncharted 2 / Hable, unnormalised: the caller divides by the 18% grey value too.
    const float A = 0.15, B = 0.50, C = 0.10, D = 0.20, E = 0.02, F = 0.30;
    return ((x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F)) - E / F;
}

static float CurveUchimuraChannel(float x, float P, float a, float m, float l, float c, float b)
{
    const float l0 = ((P - m) * l) / a;
    const float S0 = m + l0;
    const float S1 = m + a * l0;
    const float C2 = (a * P) / (P - S1);
    const float CP = -C2 / P;

    const float w0 = 1.0 - smoothstep(0.0, m, x); // toe
    const float w2 = step(m + l0, x);             // shoulder
    const float w1 = 1.0 - w0 - w2;               // linear middle

    const float T = m * pow(max(x / m, 1e-5), c) + b;
    const float L = m + a * (x - m);
    const float S = P - (P - S1) * exp(CP * (x - S0));

    return T * w0 + L * w1 + S * w2;
}

static float3 CurveUchimura(float3 x, float white_point)
{
    // GT Tonemap (Uchimura), the piecewise toe / linear / shoulder version. P is where the
    // shoulder saturates, so feeding it the white point lets the curve use the whole HDR range
    // instead of capping everything at paper white.
    const float P = max(white_point, 1.05);
    return float3(CurveUchimuraChannel(x.r, P, 1.0, 0.22, 0.4, 1.33, 0.0),
                  CurveUchimuraChannel(x.g, P, 1.0, 0.22, 0.4, 1.33, 0.0),
                  CurveUchimuraChannel(x.b, P, 1.0, 0.22, 0.4, 1.33, 0.0));
}

static float3 CurveRaw(uint mode, float3 x, float white_point)
{
    if (mode == 1)
    {
        // Extended Reinhard, white point = peak: values at the peak map to 1.0, everything
        // above rolls off towards it instead of clipping.
        const float w2 = max(white_point, 1.01) * max(white_point, 1.01);
        return x * (1.0 + x / w2) / (1.0 + x);
    }
    if (mode == 2)
        return CurveACES(x);
    if (mode == 3)
        return CurveHable(x);
    if (mode == 4)
        return CurveUchimura(x, white_point);
    return x;
}

static float3 ApplyHighlightCurve(uint mode, float3 colour, float white_point)
{
    const float3 pivot = 0.18;
    const float3 k = CurveRaw(mode, pivot, white_point);
    return CurveRaw(mode, max(colour, 0.0), white_point) / max(k, 1e-5) * pivot;
}

static float3 Rec709ToRec2020(float3 c)
{
    // ITU-R BT.2087-0 linear BT.709 -> linear BT.2020 (rows sum to 1).
    return float3(
        dot(c, float3(0.6274039, 0.3292830, 0.0433131)),
        dot(c, float3(0.0690973, 0.9195404, 0.0113623)),
        dot(c, float3(0.0163914, 0.0880133, 0.8955953)));
}

static float3 LinearToPQ(float3 linear_norm)
{
    // SMPTE ST.2084 inverse EOTF: linear normalized to 10000 nits -> PQ code value.
    const float m1 = 2610.0 / 16384.0;
    const float m2 = 2523.0 / 4096.0 * 128.0;
    const float c1 = 3424.0 / 4096.0;
    const float c2 = 2413.0 / 4096.0 * 32.0;
    const float c3 = 2392.0 / 4096.0 * 32.0;
    const float3 y = pow(max(linear_norm, 0.0), m1);
    const float3 n = (c1 + c2 * y) / (1.0 + c3 * y);
    return pow(n, m2);
}

struct PSIn
{
    float2 uv : TEXCOORD0;
};

float4 main(PSIn input) : SV_Target0
{
    float4 display = tDisplay.Load(int3(0, 0, 0));
    float4 picture = tDisplay.Load(int3(1, 0, 0));
    const bool has_display = abs(display.w - DISPLAY_MAGIC) < 0.5;
    const bool input_already_linear = has_display && abs(picture.w - DISPLAY_MAGIC_LINEAR) < 0.5;
    const bool has_picture = has_display && (abs(picture.w - DISPLAY_MAGIC) < 0.5 || input_already_linear);

    // Assume HDR when nothing tells us otherwise: paper white scaling is the whole point here.
    uint display_mode = 1;
    float paper_white = DEFAULT_PAPER_WHITE_NITS;

    if (has_display)
    {
        display_mode = (uint)display.x;
        if (display.y > 1.0)
            paper_white = display.y;
    }
    else if (LumaSettings.GamePaperWhiteNits > 1.0)
    {
        // Luma's DisplayMode is 0 SDR, 1 HDR, 2 SDRInHDR: only SDR maps to our 0, HDR to HDR10.
        display_mode = (LumaSettings.DisplayMode == 0u) ? 0u : 1u;
        paper_white = LumaSettings.GamePaperWhiteNits;
    }

    // Picture parameters, identity when the addon did not send them.
    float contrast = (has_picture && picture.x > 0.0) ? picture.x : 1.0;
    float gamma_value = (has_picture && picture.y > 0.0) ? picture.y : 1.0;
    uint highlight_curve = (has_picture && picture.z > 0.0) ? (uint)(picture.z + 0.5) : 0u;
    float peak_white = (has_display && display.z > 1.0) ? display.z : DEFAULT_PEAK_WHITE_NITS;

    // The upstream pass (0x13D78644) encodes the linear scene colour with gamma 2.2 before
    // TAA/UI; decode back to linear light to preserve >1.0 HDR highlights.
    float3 colour = max(tColor.Sample(sColor, input.uv).rgb, 0.0);
    if (!input_already_linear)
        colour = pow(colour, 2.2);

    // The engine applied the in game brightness as a plain multiplier at the very end; keep
    // that behaviour so the game's own brightness slider still works.
    colour *= max(Exposure, 0.0);

    // Contrast and gamma, in linear scene light and before the paper white scale. Negative
    // values would come out NaN through pow() (linear scene colour can dip slightly below zero
    // on saturated primaries), so clamp first; 0 maps to 0 either way.
    colour = max(colour, 0.0);
    if (abs(contrast - 1.0) > 1e-4)
        colour = pow(colour / 0.18, contrast) * 0.18;
    if (abs(gamma_value - 1.0) > 1e-4)
        colour = pow(colour, 1.0 / gamma_value);

    if (display_mode == 0u)
    {
        // SDR: encode back to gamma 2.2 for the G22_NONE_P709 back buffer.
        return float4(pow(saturate(colour), 1.0 / 2.2), 1.0);
    }

    // HDR: optional highlight curve, then the paper white scale. The curve runs in paper units
    // (1.0 = SDR white, which becomes the paper white below), so "white_point" is how much
    // range above SDR white the display can actually show.
    if (highlight_curve != 0u && paper_white > 1.0 && peak_white > 1.0)
    {
        const float white_point = clamp(peak_white / paper_white, 1.05, 20.0);
        colour = ApplyHighlightCurve(highlight_curve, colour, white_point);
        // Nothing may exceed what the display can show: the white point is the ceiling.
        colour = min(colour, white_point);
    }

    // Absolute linear light in nits; peak white is a real ceiling.
    float3 nits = colour * paper_white;
    if (peak_white > 1.0)
        nits = min(nits, peak_white);

    if (display_mode == 2u)
    {
        // scRGB fallback: linear BT.709 light, 1.0 == 80 nits.
        return float4(nits / SRGB_WHITE_NITS, 1.0);
    }

    // HDR10 PQ: linear BT.709 -> linear BT.2020, then ST.2084 (10000 nit peak).
    float3 rec2020 = max(Rec709ToRec2020(nits), 0.0);
    return float4(saturate(LinearToPQ(rec2020 / 10000.0)), 1.0);
}
