#include "../Includes/Common.hlsl"

#define cmp
#define asfloatbits(value) asfloat((asuint(value) * 3u) * 0xaaaaaaabu)

cbuffer M_Common_PSConstants_Framebuffer : register(b2)
{
  float2 mRenderTargetScale : packoffset(c0);
}

SamplerState texture0_sampler : register(s0);
SamplerState refractionTexture_sampler : register(s1);
SamplerState normalMap_sampler : register(s2);
SamplerState pixelConstantsMap_sampler : register(s6);
Texture2D<float4> texture0 : register(t0);
Texture2D<float4> refractionTexture : register(t1);
Texture2D<float4> normalMap : register(t2);
Texture2D<float4> pixelConstantsMap : register(t6);

void main(
  float4 v0 : COLOR0,
  linear centroid float4 v1 : TEXCOORD0,
  float4 v2 : TEXCOORD1,
  linear centroid float4 v3 : TEXCOORD2,
  float4 v4 : TEXCOORD3,
  float4 v5 : TEXCOORD4,
  float4 v6 : TEXCOORD5,
  nointerpolation float4 v7 : TEXCOORD6,
  float4 v8 : TEXCOORD7,
  float4 v9 : TEXCOORD8,
  linear noperspective float4 v10 : SV_POSITION0,
  bool in_v11_x : SV_ISFRONTFACE0,
  out float4 o0 : SV_TARGET0)
{
  float4 v11 = 0;
  v11.x = asfloat(in_v11_x ? ~0u : 0u);
  float4 r0,r1,r2;

  r0.x = 0.722222209;
  r0.y = v3.z * 0.00048828125 + 0.000244140625;
  r0.x = pixelConstantsMap.SampleLevel(pixelConstantsMap_sampler, r0.xy, 0.0).y;
  r1.xyzw = texture0.Sample(texture0_sampler, v1.xy).xyzw;
  r2.xyzw = v0.xyzw * r1.xyzw;
  r0.y = r1.w * v0.w + -0.00390625;
  r0.y = asfloat(cmp(r0.y < 0.0) ? ~0u : 0u);
  if (asuint(r0.y) != 0) discard;
  r0.x = r2.w * r0.x;
  r0.y = 1.0 / v1.z;
  r0.z = r0.x * r0.y + -0.000500000024;
  r0.x = r0.x * r0.y;
  r0.y = asfloat(cmp(r0.z < 0.0) ? ~0u : 0u);
  if (asuint(r0.y) != 0) discard;
  r0.yz = normalMap.Sample(normalMap_sampler, v3.xy).yw;
  r0.yz = r0.zy * float2(2.0,2.0) + float2(-1.0,-1.0);
  r0.yz = v7.ww * r0.yz;
  r1.xyz = -v6.xyz * r0.zzz;
  r0.yzw = r0.yyy * v5.xyz + r1.xyz;
  r0.yzw = v4.xyz + r0.yzw;
  r1.x = dot(r0.yzw, r0.yzw);
  r1.x = 9.99999975e-05 + r1.x;
  r1.x = rsqrt(r1.x);
  r0.yzw = r1.xxx * r0.yzw;
  r0.w = dot(r0.yzw, v4.xyz);
  r1.xy = v4.xy * r0.ww;
  r0.w = asfloatbits(asint(v11.x) & 1065353216);
  r0.w = r0.w + r0.w;
  r1.xy = -r0.ww * r1.xy + r0.yz;
  r1.z = -r1.x;
  r0.xy = r1.zy * r0.xx;
#if 1
  // Luma: the refraction offset is in UV space, the same amount on both axes, so in pixels it was proportional to the width horizontally and to the height vertically.
  // The game was made for 16:9, and with the aspect ratio unlocked it's Hor+ (the vertical FOV stays the same), so the horizontal offset would stretch at wider aspect ratios (and shrink at narrower ones).
  // Keep the horizontal offset as it was at 16:9 relative to the height. "mRenderTargetScale" is the inverse of the render target resolution.
  const float aspectRatio = mRenderTargetScale.y / mRenderTargetScale.x;
  r0.x *= (16.0 / 9.0) / aspectRatio;
#endif
  r0.xy = v10.xy * mRenderTargetScale.xy + r0.xy;
  r0.xyz = refractionTexture.Sample(refractionTexture_sampler, r0.xy).xyz;
  o0.xyz = r2.xyz * r0.xyz;
  o0.w = 1.0 + -v1.w;
}