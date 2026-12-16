#include "../Includes/Common.hlsl"

// Same order as YUVtoRGB: 0 BT.709 full, 1 BT.709 limited, 2 BT.601 full, 3 BT.601 limited (vanilla).
#ifndef VIDEO_YUV_TYPE
#define VIDEO_YUV_TYPE 3
#endif

Texture2D<float4> t2 : register(t2);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t0 : register(t0);

SamplerState s2_s : register(s2);
SamplerState s1_s : register(s1);
SamplerState s0_s : register(s0);

void main(
  float4 v0 : SV_POSITION0,
  float2 v1 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2;

  float2 uv = v1.xy;
#if _30927F2E
  uv *= float2(0.5,1);
#endif

  r0.xyzw = t1.Sample(s1_s, uv).xyzw;
  r1.xyzw = t0.Sample(s0_s, uv).xyzw;
  r2.xyzw = t2.Sample(s2_s, uv).xyzw;

#if 0 // Unity's approximate BT.601 limited range conversion (if interpreted as BT.709 we get out of gamut pixels so it's likely BT.601 in and out indeed (or well, BT.709 encoded assuming it was 601, then 601 decoded and assumed to be 709, fully mirrored, no loss of quality, just unoptimal encoding)) (there's some bad math here)

  r0.xy = float2(0.390625,1.984375) * r0.ww;
  r0.x = r1.w * 1.15625 + -r0.x;
  r0.y = r1.w * 1.15625 + r0.y;
  r1.z = -1.06861997 + r0.y;
  r0.x = -r2.w * 0.8125 + r0.x;
  r0.y = 1.59375 * r2.w;
  r0.y = r1.w * 1.15625 + r0.y;
  r1.xy = float2(-0.872539997,0.531369984) + r0.yx;

#else // Luma: Unity maps limited range white (235) to 0.993, so even the white mask isn't fully opaque.

  float3 ycbcr = float3(r1.w, r0.w, r2.w) * 255.0;
#if VIDEO_YUV_TYPE == 1 || VIDEO_YUV_TYPE == 3
  ycbcr = (ycbcr - float3(16, 128, 128)) / float3(219, 224, 224);
#else
  ycbcr = (ycbcr - float3(0, 128, 128)) / 255.0;
#endif

#if VIDEO_YUV_TYPE < 2 // BT.709
  const float Kr = 0.2126;
  const float Kb = 0.0722;
#else // BT.601
  const float Kr = 0.299;
  const float Kb = 0.114;
#endif
  const float Kg = 1.0 - Kr - Kb;
  float2 chroma = 2.0 * (1.0 - float2(Kr, Kb)) * ycbcr.zy;
  r1.xyz = ycbcr.x + float3(chroma.x, -dot(float2(Kr, Kb) / Kg, chroma), chroma.y);

#endif

#if 0 // Unity approximate linearization, it crushes blacks a bit, and was likely not intended as videos were authored externally
  r0.xyz = r1.xyz * 0.305306017 + 0.682171106;
  r0.xyz = r1.xyz * r0.xyz + 0.0125228781;
  o0.xyz = r1.xyz * r0.xyz;
#else // Luma: these were drawing on sRGB views in the UI phase, like the rest of the UI (everything is linear, including the swapchain).
  // Luma upgrades the backbuffer to FLOAT so non sRGB views end up broken, however, FLOAT and UNORM_SRGB are both meant to store linear colors, as opposed to gamma space, hence they are equal as far as this is concerned, as long as the reads are also done through UNORM_SRGB views (which they are).
  o0.rgb = gamma_sRGB_to_linear(r1.xyz, GCT_MIRROR);
#endif

#if _30927F2E
  o0.w = t0.Sample(s0_s, uv + float2(0.5, 0.0)).w;
#else
  o0.w = 1;
#endif
}