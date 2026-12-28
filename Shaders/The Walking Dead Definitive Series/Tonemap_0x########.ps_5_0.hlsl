// 0x71E80209 = depth of field composite (A New Frontier) followed by the 0x0855D3C9 tonemap, cb0
// 0x1AF00D20 = 0x71E80209 plus an additive overlay (t0, e.g. light shafts from 0x847B3B52), resources shifted by one
// 0x2A9397C5 = 0x71E80209 with a per-channel curve, a per-channel clip (cb0[37].xyz, 0.45 in A New Frontier) and a gain/offset (cb0[4])
// 0x0A252228 = depth of field + 0xB4511668's gradient grade + scalar curve (Final Season), DOF/tonemap constants in cb1, grade in cb2
// The Walking Dead Definitive Series - grade and tonemap pass, 13 hashes:
//   0x70F2E90E = Definitive menu grade (grade in cb2, vignette from cb1[16] / cb1[39])
//   0xF0D113B3 = Season 1 menu grade (grade in cb1, no vignette; alpha = sqrt(luma) of the graded colour)
//   0xB4511668 = Season 1 gameplay tonemap: the 0x70F2E90E grade, then the white clamp (cb1[37].w), the per-channel two-segment rational curve (cb1[5], [6], [9]) and the vignette (cb1)
//   0x0855D3C9 = tonemap without a grade: scene, then the same clamp, curve and vignette, all in cb0
//   0xF3B2850E = tonemap without a grade: scene, then the vignette only (no white clamp, no curve), all in cb0
//   0x588F0A7D = Season 2 menu tonemap: luminance Reinhard (cb0[4]), no grade, no vignette
//   0x70170639 = tonemap without a grade: scene (t0), the 0xB4511668 clamp, curve and vignette (cb1), then a radial blend toward t1 (cb1[18], cb0[7].z)
//   0xE5BFCF53 = 0x0A252228 without the cb2 grade: DOF composite (cb1), the clamp, curve and vignette, then a radial blend toward t3
//   0xF29AB300 = 0xB4511668 plus a levels/gamma after the vignette (cb1[10]: saturate(c*x+y) then pow z)
// The vanilla math is a vertical colour gradient and a per-channel gamma-like curve on the luminance term, then a scene x 2 grade.
// The chain is linear space. TONEMAP_TYPE == 0 is the exact vanilla dump for every hash.
// TONEMAP_TYPE >= 1:
//   sdrColor = the vanilla result (white clamp included on the tonemap hashes). It drives alpha and the SDR output.
//   Curve hashes (0xB4511668 / 0x0855D3C9 / 0x71E80209 / 0x1AF00D20 / 0x2A9397C5 / 0x0A252228 / 0x70170639 / 0xE5BFCF53 / 0xF29AB300) in HDR: x = max(r0,0) / W, neutral = TwdCompressMaxChannel(x),
//     graded = TwdGrade(neutral * W), S = luma(TwdGrade(W)), UpgradeToneMap(x * S, neutral * S, graded), hue restored toward graded, then the vignette.
//     Below half the clip point the result equals vanilla exactly. Seasons 1/2 (0xB4511668 / 0x0855D3C9) keep their original path: no division by W, no S.
//   Other hashes in HDR: color = the tonemap without the white clamp (curve input max(c, 0)), with hue and chroma restored from sdrColor.
//   Grade hashes: sdrColor = color.

#include "Includes/Common.hlsl"
#include "../Includes/ColorGradingLUT.hlsl"
#include "../Includes/Tonemap.hlsl"

// Hashes without a grade read the scene straight from t0 and only use cb0.
#if _0855D3C9 || _F3B2850E || _588F0A7D || _71E80209 || _1AF00D20 || _2A9397C5 || _70170639 || _E5BFCF53
#define TWD_NO_GRADE 1
#endif

#if _588F0A7D
cbuffer cb0 : register(b0)
{
  float4 cb0[5];
}
#elif _71E80209 || _1AF00D20 || _2A9397C5
cbuffer cb0 : register(b0)
{
  float4 cb0[41];
}
#elif _70170639 || _E5BFCF53
cbuffer cb0 : register(b0)
{
  float4 cb0[8];
}
#elif TWD_NO_GRADE
cbuffer cb0 : register(b0)
{
  float4 cb0[40];
}
#else
cbuffer cb0 : register(b0)
{
  float4 cb0[11];
}
#endif

#if _70F2E90E || _B4511668 || _0A252228 || _F29AB300
#define GRADE_CB cb2
cbuffer cb1 : register(b1)
{
#if _0A252228
  float4 cb1[41];
#else
  float4 cb1[40];
#endif
}

cbuffer cb2 : register(b2)
{
  float4 cb2[8];
}
#elif _F0D113B3
#define GRADE_CB cb1
cbuffer cb1 : register(b1)
{
  float4 cb1[8];
}
#elif _70170639 || _E5BFCF53
// No grade, but cb1 holds the tonemap constants (0xE5BFCF53 also has its DOF constants there).
cbuffer cb1 : register(b1)
{
#if _E5BFCF53
  float4 cb1[41];
#else
  float4 cb1[40];
#endif
}
#elif TWD_NO_GRADE
// No grade constants: the tonemap reads cb0 only.
#else
#error "Tonemap_0x########.ps_5_0.hlsl: define _70F2E90E, _F0D113B3, _B4511668, _0855D3C9, _F3B2850E, _588F0A7D, _71E80209, _1AF00D20, _2A9397C5, _0A252228, _70170639, _E5BFCF53 or _F29AB300"
#endif

#if _B4511668 || _F29AB300 || _0A252228 || _70170639 || _E5BFCF53
#define TM_CB cb1
#elif TWD_NO_GRADE
#define TM_CB cb0
#endif

SamplerState s0 : register(s0);
Texture2D<float4> t0 : register(t0);
#if _71E80209 || _1AF00D20 || _2A9397C5 || _0A252228 || _E5BFCF53
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t2 : register(t2);
#elif _70170639
SamplerState s1 : register(s1);
Texture2D<float4> t1 : register(t1);
#endif
#if _E5BFCF53
SamplerState s3 : register(s3);
Texture2D<float4> t3 : register(t3);
// 0xE5BFCF53 radial blend source.
#define TWD_RADIAL_T t3
#define TWD_RADIAL_S s3
#elif _70170639
// 0x70170639 radial blend source.
#define TWD_RADIAL_T t1
#define TWD_RADIAL_S s1
#endif
#if _1AF00D20
SamplerState s3 : register(s3);
Texture2D<float4> t3 : register(t3);
// 0x1AF00D20 shifts the DOF resources by one: layer A = t2/s2, layer B = t1/s1, scene = t3/s3, overlay = t0/s0.
#define DOF_A t2
#define DOF_A_S s2
#define DOF_B t1
#define DOF_B_S s1
#define DOF_SCENE t3
#define DOF_SCENE_S s3
#elif _71E80209 || _2A9397C5 || _0A252228 || _E5BFCF53
#define DOF_A t1
#define DOF_A_S s1
#define DOF_B t0
#define DOF_B_S s0
#define DOF_SCENE t2
#define DOF_SCENE_S s2
#endif

// Per-channel two-segment rational curve. lo / up rows: 0 = numerator slope, 1 = numerator offset, 2 = denominator slope, 3 = denominator offset.
// Above the knee, seg = 1 and the up row is added to the lo row.
float3 TwdCurve3(float3 c, float3 knee, float4x3 lo, float4x3 up)
{
  float3 seg = step(knee, c);
  float3 num = c * (up[0] * seg + lo[0]) + (up[1] * seg + lo[1]);
  float3 den = max(c * (up[2] * seg + lo[2]) + (up[3] * seg + lo[3]), 0.0001);
  return num / den;
}

#if _B4511668 || _0855D3C9 || _71E80209 || _1AF00D20 || _2A9397C5 || _0A252228 || _F29AB300 || _70170639 || _E5BFCF53
// Scalar rows from a cb vector (the vanilla tonemap constants [5] / [6] broadcast to all channels).
float4x3 TwdBroadcastRows(float4 k)
{
  return float4x3(k.xxx, k.yyy, k.zzz, k.www);
}

// Curve of the current hash. 0x2A9397C5 has per-channel rows cb0[19..26] and knee cb0[27].xyz; the others use the scalar rows [5], [6] and knee [9].x.
float3 TwdCurveHash(float3 c)
{
#if _2A9397C5
  return TwdCurve3(c, cb0[27].xyz,
                   float4x3(cb0[19].xyz, cb0[20].xyz, cb0[21].xyz, cb0[22].xyz),
                   float4x3(cb0[23].xyz, cb0[24].xyz, cb0[25].xyz, cb0[26].xyz));
#else
  return TwdCurve3(c, TM_CB[9].xxx, TwdBroadcastRows(TM_CB[5]), TwdBroadcastRows(TM_CB[6]));
#endif
}

// White clamp of the current hash: cb1[37].w / cb0[37].w broadcast, or the per-channel cb0[37].xyz for 0x2A9397C5.
float3 TwdClipW()
{
#if _2A9397C5
  return cb0[37].xyz;
#else
  return TM_CB[37].www;
#endif
}

// Gain / offset after the curve: identity, or cb0[4] for 0x2A9397C5.
float3 TwdPost(float3 c)
{
#if _2A9397C5
  return c * cb0[4].w + cb0[4].xyz;
#else
  return c;
#endif
}

// Grade of the current hash without the white clamp: post(curve(c)).
float3 TwdGrade(float3 c)
{
  return TwdPost(TwdCurveHash(c));
}
#endif

// Max-channel compression into [0,1): identity up to 0.5, then m -> 0.5 + (m-0.5)/(1+(m-0.5)*2) (slope 1 at 0.5, asymptote 1).
float3 TwdCompressMaxChannel(float3 c)
{
  float m = max(max(c.r, c.g), c.b);
  if (m <= 0.5)
    return c;
  float mc = 0.5 + (m - 0.5) / (1.0 + (m - 0.5) * 2.0);
  return c * (mc / m);
}

#if _588F0A7D
// Season 2 menu tonemap (0x588F0A7D): (c * cb0[4].x + cb0[4].y) / (luma(c) + cb0[4].w).
float3 TwdReinhard(float3 c)
{
  float lum = dot(c, float3(0.3, 0.59, 0.11));
  float inv = 1.0 / (lum + cb0[4].w);
  return (c * cb0[4].x + cb0[4].y) * inv;
}
#endif

// Vanilla vignette and luminance-driven tint. k16 = [16], k39 = [39].
float3 TwdVignette(float3 c, float2 uv, float4 k16, float4 k39)
{
  float3 tint = k16.xyz * dot(c, float3(0.3, 0.59, 0.11)) - c;
  float2 q = uv * 2.0 - 1.0;
#if TONEMAP_TYPE >= 1
  float e = exp2(log2(max(dot(q, q) * 0.5, 1e-12)) * k39.z);
#else
  float e = exp2(log2(dot(q, q) * 0.5) * k39.z);
#endif
  e = min(e, 1.0);
  e = e * k39.y + k39.x;
  e = e * k16.w;
  return e * tint + c;
}

// Vignette of 0x70170639 / 0xE5BFCF53 (TM_CB = cb1). The radial blend factor f (cb1[18]) is computed in the dump's order, between the falloff's dp2 and its log.
#if _70170639 || _E5BFCF53
float3 TwdVignetteRadial(float3 c, float2 uv, out float f)
{
  float3 tint = TM_CB[16].xyz * dot(c, float3(0.3, 0.59, 0.11)) - c;
  float2 q = uv * 2.0 - 1.0;
  float d2 = dot(q, q);
  float h = d2 * 0.5;
  f = saturate((sqrt(d2) - TM_CB[18].x) * TM_CB[18].y) * TM_CB[18].z;
#if TONEMAP_TYPE >= 1
  float e = exp2(log2(max(h, 1e-12)) * TM_CB[39].z);
#else
  float e = exp2(log2(h) * TM_CB[39].z);
#endif
  e = min(e, 1.0);
  e = e * TM_CB[39].y + TM_CB[39].x;
  e = e * TM_CB[16].w;
  return e * tint + c;
}

// Radial blend toward t (sampled by the caller): f * (t * cb0[7].z - c) + c.
float3 TwdRadialBlend(float3 c, float f, float3 t)
{
  return f * (t * cb0[7].z - c) + c;
}
#endif

#if _F29AB300
// Levels after the vignette: saturate(c * cb1[10].x + cb1[10].y), then exp2(log2(x) * cb1[10].z).
float3 TwdLevels(float3 c)
{
  return exp2(log2(saturate(c * TM_CB[10].x + TM_CB[10].y)) * TM_CB[10].z);
}

// HDR levels: x = max(c * a + b, 0); x <= 1 ? x^g : 1 + g * (x - 1).
float3 TwdLevelsHDR(float3 c)
{
  float3 x = max(c * TM_CB[10].x + TM_CB[10].y, 0.0);
  float g = TM_CB[10].z;
  return x <= 1.0 ? exp2(log2(x) * g) : 1.0 + g * (x - 1.0);
}
#endif

#if _71E80209 || _1AF00D20 || _2A9397C5 || _0A252228 || _E5BFCF53
// DOF constants: cb0 for the ANF hashes, cb1 for 0x0A252228 and 0xE5BFCF53.
#if _0A252228 || _E5BFCF53
#define DOF_CB cb1
#else
#define DOF_CB cb0
#endif
// 0x71E80209 / 0x1AF00D20 / 0x2A9397C5 / 0x0A252228 / 0xE5BFCF53 depth of field composite, mirrors the dump op by op (r0..r7 = the dump's registers).
// t0 / t1 = half-res blur layers (bicubic 4-tap upsample, s0 / s1), t2 = full-res scene (alpha = depth / CoC, s2).
float3 TwdDOFComposite(float2 uv)
{
  float4 r0 = 0.0, r1 = 0.0, r2 = 0.0, r3 = 0.0, r4 = 0.0, r5 = 0.0, r6 = 0.0, r7 = 0.0;
  uint w1 = 0, h1 = 0, lv1 = 0;
  DOF_A.GetDimensions(0, w1, h1, lv1);

  // Block 1: t1 (blur layer A)
  r0.xy = float2((float)w1, (float)h1);
  r0.zw = (uv.xxxy * r0.xxxy + float4(0.0, 0.0, -0.5, -0.5)).zw;
  r0.zw = floor(r0.zw);
  r1.xy = r0.zw + float2(0.5, 0.5);
  r1.xy = uv.xy * r0.xy - r1.xy;
  r0.xy = 1.0 / r0.xy;
  r1.zw = r1.xy * r1.xy;
  r2.xy = r1.xy * r1.zw + r1.xy;
  r2.xy = -r2.xy * float2(0.5, 0.5) + r1.zw;
  r2.zw = (-r2.xxxy + float4(0.0, 0.0, 1.0, 1.0)).zw;
  r3.xy = r1.zw * r1.xy;
  r1.xy = r1.xy * r1.zw - r1.zw;
  r1 = r1 * float4(0.5, 0.5, 2.5, 2.5);
  r1.zw = (r3.xxxy * float4(0.0, 0.0, 1.5, 1.5) - r1.zzzw).zw;
  r1.zw = (r1.zzzw + float4(0.0, 0.0, 1.0, 1.0)).zw;
  r2.zw = (-r1.zzzw + r2.zzzw).zw;
  r1.xy = r1.xy / r2.zw;
  r1.xy = r0.zw + r1.xy;
  r1.xy = r1.xy + float2(1.5, 1.5);
  r3.xy = r0.xy * r1.xy;
  r1.xy = r1.zw + r2.xy;
  r1.zw = r1.zw / r1.xy;
  r0.zw = r0.zw + r1.zw;
  r0.zw = r0.zw + float2(-0.5, -0.5);
  r3.zw = r0.xy * r0.zw;
  r0.xyz = DOF_A.Sample(DOF_A_S, r3.xw).xyz;
  r0.xyz = r2.z * r0.xyz;
  r0.xyz = r1.y * r0.xyz;
  r4.xyz = DOF_A.Sample(DOF_A_S, r3.zw).xyz;
  r5.xyz = DOF_A.Sample(DOF_A_S, r3.zy).xyz;
  r3.xyz = DOF_A.Sample(DOF_A_S, r3.xy).xyz;
  r2.xyz = r2.z * r3.xyz;
  r3.xyz = r1.x * r5.xyz;
  r1.xzw = r1.x * r4.xyz;
  r0.xyz = r1.xzw * r1.y + r0.xyz;
  r0.xyz = r3.xyz * r2.w + r0.xyz;
  r0.xyz = r2.xyz * r2.w + r0.xyz;

  // Block 1 end: scene sample and CoC blend
  r1 = DOF_SCENE.Sample(DOF_SCENE_S, uv);
  r0.xyz = r0.xyz - r1.xyz;
  r0.w = max(r1.w, DOF_CB[14].z);
  r0.w = -r0.w + DOF_CB[14].w;
  r0.w = saturate(r0.w * DOF_CB[15].z);
  r1.w = min(r1.w, DOF_CB[15].y);
  r1.w = -r1.w + DOF_CB[15].x;
  r1.w = r1.w * DOF_CB[15].w;
  r2.x = (r1.w < 0.0) ? 1.0 : 0.0;
  r0.w = (r2.x != 0.0) ? r1.w : r0.w;
  r0.w = r0.w * 0.5 + 0.5;
  r0.w = r0.w * 4.0 - 2.0;
  r1.w = r0.w * DOF_CB[14].x;
  r1.w = max(r1.w, -1.0);
  r2.x = min(r0.w, 1.0);
  r0.w = (r0.w < 0.0) ? 1.0 : 0.0;
  r1.w = (r0.w != 0.0) ? r1.w : r2.x;
  r0.w = (r0.w != 0.0) ? DOF_CB[12].y : DOF_CB[12].x;
  r0.w = min(r0.w, 0.05);
  r0.w = r1.w * r0.w;
  r0.w = r0.w * 20.0;
  r0.xyz = abs(r0.w) * r0.xyz + r1.xyz;
  r0.w = saturate(r0.w);

  // Block 2: t0 (blur layer B)
  uint w0 = 0, h0 = 0, lv0 = 0;
  DOF_B.GetDimensions(0, w0, h0, lv0);
  r2.xy = float2((float)w0, (float)h0);
  r2.zw = (uv.xxxy * r2.xxxy + float4(0.0, 0.0, -0.5, -0.5)).zw;
  r2.zw = floor(r2.zw);
  r3.xy = r2.zw + float2(0.5, 0.5);
  r3.xy = uv.xy * r2.xy - r3.xy;
  r2.xy = 1.0 / r2.xy;
  r3.zw = r3.xy * r3.xy;
  r4.xy = r3.xy * r3.zw + r3.xy;
  r4.xy = -r4.xy * float2(0.5, 0.5) + r3.zw;
  r4.zw = (-r4.xxxy + float4(0.0, 0.0, 1.0, 1.0)).zw;
  r5.xy = r3.zw * r3.xy;
  r3.xy = r3.xy * r3.zw - r3.zw;
  r3 = r3 * float4(0.5, 0.5, 2.5, 2.5);
  r3.zw = (r5.xxxy * float4(0.0, 0.0, 1.5, 1.5) - r3.zzzw).zw;
  r3.zw = (r3.zzzw + float4(0.0, 0.0, 1.0, 1.0)).zw;
  r4.zw = (-r3.zzzw + r4.zzzw).zw;
  r3.xy = r3.xy / r4.zw;
  r3.xy = r2.zw + r3.xy;
  r3.xy = r3.xy + float2(1.5, 1.5);
  r5.xy = r2.xy * r3.xy;
  r3.xy = r3.zw + r4.xy;
  r3.zw = r3.zw / r3.xy;
  r2.zw = r2.zw + r3.zw;
  r2.zw = r2.zw + float2(-0.5, -0.5);
  r5.zw = r2.xy * r2.zw;
  r2 = DOF_B.Sample(DOF_B_S, r5.xw);
  r2 = r4.z * r2;
  r2 = r3.y * r2;
  r6 = DOF_B.Sample(DOF_B_S, r5.zw);
  r7 = DOF_B.Sample(DOF_B_S, r5.zy);
  r5 = DOF_B.Sample(DOF_B_S, r5.xy);
  r5 = r4.z * r5;
  r7 = r3.x * r7;
  r6 = r3.x * r6;
  r2 = r6 * r3.y + r2;
  r2 = r7 * r4.w + r2;
  r2 = r5 * r4.w + r2;
  r1.w = saturate(r2.w * DOF_CB[40].z);
  r3.x = min(DOF_CB[12].x, 0.05);
  r1.w = r1.w * r3.x;
  r3.x = r1.w * 20.0;
  r1.w = -r1.w * 20.0 + 1.0;
  r2.xyz = r2.xyz * r3.x;
  r3.x = max(r2.w, 0.001);
  r3.x = rcp(r3.x);
  r2.xyz = r2.xyz * r3.x;
  r1.xyz = r1.xyz * r2.w + -r2.xyz;
  r2.w = 1.0 - DOF_CB[12].x;
  r0.w = r0.w * r2.w;
  r1.xyz = r0.w * r1.xyz + r2.xyz;
  r0.xyz = r0.xyz * r1.w + r1.xyz;
#if _1AF00D20
  // Additive overlay (t0 / s0), added to the DOF colour before the white clamp, as in the dump.
  r0.xyz = r0.xyz + t0.Sample(s0, uv).xyz;
#endif
  return r0.xyz;
}
#endif

// Gradient view position: v3 for 0x0A252228 (its input layout differs), v1 for the grade hashes.
#if _0A252228
#define TWD_POS v3
#else
#define TWD_POS v1
#endif

#if TONEMAP_TYPE >= 1
// The HDR path also runs in SDR when SDR Tonemap is on (the final pass rolls its unclipped values off to SDR white).
bool TwdUseHDRPath()
{
  return LumaSettings.DisplayMode == 1 || LumaSettings.GameSettings.SDRTonemap > 0.0;
}
#endif

void main(
  float2 v0 : TEXCOORD0,
#if _0A252228
  float2 v0zw : TEXCOORD3,
  float4 v1 : TEXCOORD1,
  float4 v2 : TEXCOORD2,
  float3 v3 : TEXCOORD7,
  float4 v4 : SV_Position0,
#elif _71E80209 || _1AF00D20 || _2A9397C5 || _E5BFCF53
  float4 v1 : TEXCOORD1,
  float4 v2 : TEXCOORD2,
  float4 v3 : SV_Position0,
#elif _70170639
  float4 v1 : SV_Position0,
#elif !TWD_NO_GRADE
  float2 v0zw : TEXCOORD3,
  float3 v1 : TEXCOORD7,
  float4 v2 : SV_Position0,
#else
  float4 v2 : SV_Position0,
#endif
  out float4 o0 : SV_Target0)
{
  float3 sdrColor;
  float3 color;

#if _71E80209 || _1AF00D20 || _2A9397C5 || _E5BFCF53
  // Depth of field composite, then the same tonemap as 0x0855D3C9.
  float3 r0 = TwdDOFComposite(v0.xy);
#elif TWD_NO_GRADE
  // No grade: the scene is the colour.
  float3 r0 = t0.Sample(s0, v0.xy).xyz;
#else
  // Gradient term from the view direction (cb0[10] - v1), normalised by its length.
  float3 d = cb0[10].xyz - TWD_POS;
  float g = -d.y * rsqrt(dot(d, d)) - GRADE_CB[1].w;
  float3 r0 = saturate(g / GRADE_CB[6].xyz);
  float3 r1 = GRADE_CB[0].xyz - GRADE_CB[1].xyz;
  r0 = r0 * r1 + GRADE_CB[1].xyz;

  // Second gradient term, a power curve on a per-channel exponent.
  float s = dot(v0zw, GRADE_CB[3].yw) + GRADE_CB[4].y;
  float3 pw = (s > 0.0) ? exp2(log2(s) * GRADE_CB[5].xyz) : float3(0.0, 0.0, 0.0);
  float3 r2 = GRADE_CB[1].xyz - GRADE_CB[0].xyz;
  r1 = pw * r2 + GRADE_CB[0].xyz;
  r0 = r0 - r1;
  r0 = GRADE_CB[2].x * r0 + r1;

  // Soft clamp of the gradient towards [0, 1] and a scale.
  float3 r1s = saturate(r0);
  r1s = r1s - r0;
  r0 = GRADE_CB[2].y * r1s + r0;
  r0 = r0 * GRADE_CB[2].z;

  // Scene colour and the menu grade (0x0A252228: the scene is the DOF composite).
#if _0A252228
  float3 scene = TwdDOFComposite(v0.xy);
#else
  float3 scene = t0.Sample(s0, v0.xy).xyz;
#endif
  r0 = scene * r0 - scene;
  r0 = GRADE_CB[7].xyz * r0 + scene;
#endif

#if _70F2E90E
  // Luminance-driven tint and a vignette (Definitive menu grade only).
  sdrColor = TwdVignette(r0, v0.xy, cb1[16], cb1[39]);
  color = sdrColor;
#elif _F3B2850E
  // Vignette only: no white clamp and no curve, so the HDR colour is the same as the SDR one.
  sdrColor = TwdVignette(r0, v0.xy, TM_CB[16], TM_CB[39]);
  color = sdrColor;
#elif _B4511668 || _F29AB300 || _0855D3C9 || _71E80209 || _1AF00D20 || _2A9397C5 || _0A252228 || _70170639 || _E5BFCF53
  // Tonemap: white clamp, per-hash curve (gain/offset for 0x2A9397C5), vignette (+ radial blend for 0x70170639 / 0xE5BFCF53, levels for 0xF29AB300). Constants in TM_CB (cb1 or cb0).
  float3 clipW = TwdClipW();
#if _70170639 || _E5BFCF53
  float radialF;
  sdrColor = TwdVignetteRadial(TwdGrade(min(r0, clipW)), v0.xy, radialF);
  float3 radialTex = TWD_RADIAL_T.Sample(TWD_RADIAL_S, v0.xy).xyz;
  sdrColor = TwdRadialBlend(sdrColor, radialF, radialTex);
#else
  sdrColor = TwdVignette(TwdGrade(min(r0, clipW)), v0.xy, TM_CB[16], TM_CB[39]);
#endif
#if _F29AB300
  sdrColor = TwdLevels(sdrColor);
#endif
  color = sdrColor;
#if TONEMAP_TYPE >= 1
  if (TwdUseHDRPath()) // HDR: UpgradeToneMap structure, no white clamp, scaled to the grade's white
  {
#if _B4511668 || _0855D3C9 || _F29AB300
    // Seasons 1/2 and 0xF29AB300 keep their original HDR path (clip 1, no normalisation); A New Frontier hashes are normalised to their clip point
    float3 x = max(r0, 0.0);
    float3 neutral = TwdCompressMaxChannel(x);
    float3 graded = TwdGrade(neutral);
    float3 hdrGraded = UpgradeToneMap(x, neutral, graded, 1.0);
#else
    float3 x = max(r0, 0.0) / max(clipW, 0.0001);
    float3 neutral = TwdCompressMaxChannel(x);
    float3 graded = TwdGrade(neutral * clipW);
    float S = GetLuminance(TwdGrade(clipW), CS_BT709);
    float3 hdrGraded = UpgradeToneMap(x * S, neutral * S, graded, 1.0);
#endif
    float hs = saturate(LumaSettings.GameSettings.VanillaHueRestore);
    hdrGraded = RestoreHueAndChrominance(hdrGraded, graded, 0.75 * hs, hs);
#if _70170639 || _E5BFCF53
    color = TwdVignette(hdrGraded, v0.xy, TM_CB[16], TM_CB[39]);
    color = TwdRadialBlend(color, radialF, radialTex);
#else
    color = TwdVignette(hdrGraded, v0.xy, TM_CB[16], TM_CB[39]);
#endif
#if _F29AB300
    color = TwdLevelsHDR(color);
#endif
  }
#endif
#elif _588F0A7D
  // Season 2 menu tonemap: luminance Reinhard, no grade, no vignette.
  sdrColor = TwdReinhard(r0);
  color = sdrColor;
#if TONEMAP_TYPE >= 1
  if (TwdUseHDRPath()) // HDR: UpgradeToneMap structure, same as the tonemap hashes above
  {
    float3 hdr = max(r0, 0.0);
    float3 neutral = TwdCompressMaxChannel(hdr);
    float3 neutralGraded = TwdReinhard(neutral);
    float3 hdrGraded = UpgradeToneMap(hdr, neutral, neutralGraded, 1.0);
    float hs = saturate(LumaSettings.GameSettings.VanillaHueRestore);
    hdrGraded = RestoreHueAndChrominance(hdrGraded, neutralGraded, 0.75 * hs, hs);
    color = hdrGraded;
  }
#endif
#else
  // Season 1 menu grade (and no vignette).
  sdrColor = r0;
  color = r0;
#endif

  // Vanilla alpha, from the vanilla colour.
#if TONEMAP_TYPE >= 1
  float alpha = sqrt(max(dot(sdrColor, float3(0.3, 0.59, 0.11)), 0.0));
#else
  float alpha = sqrt(dot(sdrColor, float3(0.3, 0.59, 0.11)));
#endif

#if TONEMAP_TYPE >= 1 && !(_B4511668 || _0855D3C9 || _588F0A7D || _71E80209 || _1AF00D20 || _2A9397C5 || _0A252228 || _F29AB300 || _70170639 || _E5BFCF53)
  if (TwdUseHDRPath()) // HDR (the tonemap hashes above restore hue in their own HDR path)
  {
    float3 hdrLin = color;
    float3 sdrLin = saturate(sdrColor);
    float hs = saturate(LumaSettings.GameSettings.VanillaHueRestore);
    hdrLin = RestoreHueAndChrominance(hdrLin, sdrLin, 0.75 * hs, hs);
    color = hdrLin;
    // No saturate on the HDR output.
  }
#endif

  o0.xyz = color;
  o0.w = alpha;
}
