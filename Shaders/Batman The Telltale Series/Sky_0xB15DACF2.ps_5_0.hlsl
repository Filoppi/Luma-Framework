// Batman The Telltale Series - sky backdrop 0xB15DACF2.
// Samples the sky texture, applies three wrap lit falloffs, distance fog and a saturation tint, then writes o0 (color) and o1 (bloom glow mask).
// The same draw also paints the menu backdrop after the tonemap (UI phase), so the HDR change is gated on LumaData.GameData.SkyExpand.
// TONEMAP_TYPE == 0 is the exact vanilla dump.
// TONEMAP_TYPE != 0 (HDR, scene draws only) expands the brightest sky texels (the moon) to SkyHighlightBoost paper whites with a smooth, hue preserving curve,
// and writes a small glow mask for them into o1.x so the bloom picks them up.

#include "Includes/Common.hlsl"

#include "Includes/SkyHighlight.hlsl"

cbuffer cb0 : register(b0)
{
  float4 cb0[11];
}

cbuffer cb1 : register(b1)
{
  float4 cb1[1];
}

cbuffer cb2 : register(b2)
{
  float4 cb2[9];
}

cbuffer cb3 : register(b3)
{
  float4 cb3[2];
}

cbuffer cb4 : register(b4)
{
  float4 cb4[2];
}

cbuffer cb5 : register(b5)
{
  float4 cb5[7];
}

cbuffer cb6 : register(b6)
{
  float4 cb6[3];
}

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);

// One wrap lit light falloff. lightPos = cb6[i]: x = radius, yzw = light vector.
float SkyWrapLight(float3 normal, float4 lightPos)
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
  float2 v0 : TEXCOORD0,
  float4 v1 : TEXCOORD4,
  float3 v2 : TEXCOORD5,
  float3 v3 : TEXCOORD6,
  float4 v4 : SV_Position0,
  out float4 o0 : SV_Target0,
  out float4 o1 : SV_Target1)
{
  float3 lights = max(float3(SkyWrapLight(v2, cb6[0]), SkyWrapLight(v2, cb6[1]), SkyWrapLight(v2, cb6[2])), 0.0);
  lights *= cb5[6].w;

  float4 sky = t0.Sample(s0, v0);
  sky.xyz *= cb3[1].xyz;
  float alpha = saturate(sky.w * cb3[0].x) * cb2[6].w;
  sky.xyz *= cb2[8].xyz;
  float3 col = lights * sky.xyz - cb5[5].xyz;

  float3 toPos = v3 - cb0[8].xyz;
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

  float2 screenUV = v4.xy * cb0[10].xy;
  float4 mask = t1.Sample(s1, screenUV);
  float maskDepth = mask.y * (1.0 / 255.0) + mask.x - 0.000001;
  bool depthOk = v1.w >= maskDepth;
  bool maskOk = 0.0 >= mask.z;
  float alphaOut = (depthOk && maskOk) ? alpha * (1.0 - mask.w) : alpha;
  o0.w = alphaOut;
  o1.w = alphaOut;
  o1.x = cb0[6].y * cb4[1].z;
  o1.yz = 0.0;

#if TONEMAP_TYPE != 0
  // HDR: expand the brightest sky texels (the moon) on scene draws only (SkyExpand), not on menu backdrops.
  if (SkyHighlightActive())
  {
    float e = SkyHighlightExpand(o0.xyz);
    o1.x = max(o1.x, SKY_GLOW_MASK * e);
  }
#endif
}
