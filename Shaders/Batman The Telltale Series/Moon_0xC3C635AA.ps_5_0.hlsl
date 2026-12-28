// Batman The Telltale Series - Season 2 moon 0xC3C635AA.
// Lit PBR material (albedo t0, gloss t1, emissive t2, mask t3, screen mask t4, env cube t5), alpha blended, depth tested without depth write.
// Writes o0 (color + alpha) and o1 (bloom glow mask in x, alpha in w). It has no light cap to lift.
// MOON_EXPAND == 0 (or TONEMAP_TYPE == 0) is the exact vanilla dump.
// Otherwise (HDR, scene draws only) the brightest far texels are expanded like the Season 1 sky (Includes/SkyHighlight.hlsl).

#include "Includes/Common.hlsl"

#include "Includes/SkyHighlight.hlsl"

#ifndef MOON_EXPAND
#define MOON_EXPAND 1
#endif
// Reversed Z: the moon sits behind the sky dome (SV_Position.z ~3e-5..6e-5, distant city < ~7e-5), near objects drawn by this shared material shader are far above.
#ifndef MOON_FAR_Z
#define MOON_FAR_Z 1e-4
#endif

cbuffer cb0 : register(b0) { float4 cb0[11]; }
cbuffer cb1 : register(b1) { float4 cb1[1]; }
cbuffer cb2 : register(b2) { float4 cb2[12]; }
cbuffer cb3 : register(b3) { float4 cb3[6]; }
cbuffer cb4 : register(b4) { float4 cb4[4]; }
cbuffer cb5 : register(b5) { float4 cb5[7]; }
cbuffer cb6 : register(b6) { float4 cb6[6]; }

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);
SamplerState s3 : register(s3);
SamplerState s4 : register(s4);
SamplerState s5 : register(s5);
Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t2 : register(t2);
Texture2D<float4> t3 : register(t3);
Texture2D<float4> t4 : register(t4);
TextureCube<float4> t5 : register(t5);

// One wrap lit light falloff. lightPos = cb6[i]: x = radius, yzw = light vector.
float WrapLight(float3 normal, float4 lightPos)
{
  float lenSq = dot(lightPos.yzw, lightPos.yzw);
  float invLen = rsqrt(max(lenSq, 0.0001));
  float3 dir = invLen * lightPos.yzw;
  float len = lenSq * invLen;
  float halfLambert = max(dot(normal, dir) * 0.5 + 0.5, 0.0001);
  float d = len / max(lightPos.x, 0.0001);
  float a = d * 2.0 + 1.0;
  float b = d * 2.0 + 2.0;
  float p = exp2(log2(halfLambert) * a);
  float w = b * p;
  float c = 1.0 - p * b;
  float f = (1.0 - d) / (1.0 + d) * c + w;
  return (lenSq != 0.0) ? f * lightPos.x : lightPos.x;
}

void main(
  float4 v0 : TEXCOORD0,
  float4 v1 : TEXCOORD3,
  float4 v2 : TEXCOORD4,
  float4 v3 : TEXCOORD5,
  float3 v4 : TEXCOORD6,
  float4 v5 : SV_Position0,
  out float4 o0 : SV_Target0,
  out float4 o1 : SV_Target1)
{
  float3 V = normalize(cb0[8].xyz - v4);
  float3 N = normalize(v3.xyz);
  float3 R = N * -(2.0 * dot(-V, N)) - V;
  float fres = exp2(saturate(dot(V, N)) * -9.28);

  // Specular lights (reflection vector)
  float3 specLights = max(float3(WrapLight(R, cb6[3]), WrapLight(R, cb6[4]), WrapLight(R, cb6[5])), 0.0);

  float m = saturate(t3.SampleBias(s3, v0.zw, cb4[3].x).x * v2.x + v2.y);
  float ss = saturate((0.55 - m) * 9.999998);
  ss = ss * ss * (3.0 - 2.0 * ss);
  float3 tint = cb4[1].xyz - ss * (1.0 - m);
  float3 f0 = cb4[2].yzw - ss * (1.0 - m);
  f0 = max(f0, 0.0);
  f0 = max(f0, 0.04);

  float gloss = saturate(t1.Sample(s1, v0.xy).w * cb4[0].x);
  float4 g = gloss * float4(1.041667, 0.475, 0.018229, 0.25) + float4(0.0, 0.0, -0.015625, 0.75);
  float lod = (1.0 - gloss) * cb2[9].w;
  float4 env = t5.SampleLevel(s5, R, lod);
  float fr = min(fres, g.y);
  fr = g.x * fr + g.z;
  float3 F = saturate(f0 * (g.w - fr) + fr);
  float3 col = specLights * F;
  float3 envc = env.xyz * cb2[9].xyz;
  envc = env.w * envc;
  envc = envc * envc;
  envc *= cb2[11].w;
  col = col * cb5[6].w + F * envc;
  col = tint * col;

  // Diffuse lights (surface normal)
  float3 lights = max(float3(WrapLight(N, cb6[0]), WrapLight(N, cb6[1]), WrapLight(N, cb6[2])), 0.0);
  lights *= cb5[6].w;

  float m2 = saturate(t3.Sample(s3, v0.zw).x * v2.x + v2.y);
  float ss2 = saturate((0.55 - m2) * 9.999998);
  ss2 = ss2 * ss2 * (3.0 - 2.0 * ss2);
  float4 albedo = t0.Sample(s0, v0.xy);
  float3 alb = albedo.xyz * cb3[0].yzw;
  alb = ss2 * -alb + alb;
  alb *= cb2[8].xyz;
  col = lights * alb + col;

  float3 emis = t2.Sample(s2, v0.xy).xyz * cb4[3].yzw * cb4[0].yzw;
  emis = min(1.0 - (1.0 - m2), emis); // the dump computes 1 - (1 - m2)
  col += emis;
  col -= cb5[5].xyz;

  // Fog
  float3 toPos = v4 - cb0[8].xyz;
  float fogK = min(max(toPos.y * cb5[6].y, -127.0), 127.0);
  float fogFactor = (abs(fogK) > 0.000001) ? (1.0 - exp2(-fogK)) / fogK * cb5[6].z : cb5[6].z;
  float distSq = dot(toPos, toPos);
  float invDist = rsqrt(distSq);
  float fogDist = max(distSq * invDist - cb5[5].w, 0.0);
  float trans = max(exp2(-fogFactor * fogDist), cb5[6].x);
  col = trans * col + cb5[5].xyz;

  float lum = dot(col, float3(0.3, 0.59, 0.11));
  col = cb1[0].w * (lum * cb1[0].xyz - col) + col;
  o0.xyz = col * cb0[6].x;

  // Alpha
  float m3 = saturate(t3.SampleBias(s3, v0.zw, cb3[5].z).x * v2.x + v2.y);
  float a = min(max(1.0 - m3, albedo.w), 1.0) * cb2[6].w;
  float2 screenUV = v5.xy * cb0[10].xy;
  float4 mask = t4.Sample(s4, screenUV);
  float maskDepth = mask.y * 0.003922 + mask.x - 0.000001;
  bool depthOk = v2.w >= maskDepth;
  bool maskOk = 0.0 >= mask.z;
  float alphaOut = (depthOk && maskOk) ? (1.0 - mask.w) * a : a;
  o0.w = alphaOut;
  o1.w = alphaOut;
  o1.x = cb0[6].y * cb4[1].w;
  o1.yz = 0.0;

#if TONEMAP_TYPE != 0 && MOON_EXPAND
  // HDR: expand the brightest moon texels on far, scene draws only. Near objects drawn by this material are left alone.
  if (SkyHighlightActive() && v5.z <= MOON_FAR_Z)
  {
    float e = SkyHighlightExpand(o0.xyz);
    o1.x = max(o1.x, SKY_GLOW_MASK * e);
  }
#endif
}
