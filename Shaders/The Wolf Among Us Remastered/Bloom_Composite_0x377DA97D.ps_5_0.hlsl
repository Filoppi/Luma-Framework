// The Wolf Among Us Remastered - bloom composite 0x377DA97D.
// Vanilla decodes each RGBM mip (t1..t4) as rgb * 2 * a, sums them with the scene t0 * cb0[7].z and multiplies by cb0[7].y.
// TONEMAP_TYPE == 0 is the exact vanilla dump.
// TONEMAP_TYPE != 0 samples the mips with a bicubic B-spline (4 bilinear fetches, same kernel as Bloom.hlsl's bicubic upsample).
// The filter runs on the encoded texels before the rgb * 2 * a decode, the same order as vanilla's bilinear sampling.
// BloomType 1 ignores the game's mips and adds Luma's bloom (bound to t8) scaled by LumaBloomIntensity.

#include "Includes/Common.hlsl"

cbuffer cb0 : register(b0)
{
  float4 cb0[8];
}

SamplerState s0 : register(s0);
SamplerState s1 : register(s1);
SamplerState s2 : register(s2);
SamplerState s3 : register(s3);
SamplerState s4 : register(s4);
Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t2 : register(t2);
Texture2D<float4> t3 : register(t3);
Texture2D<float4> t4 : register(t4);

#if TONEMAP_TYPE != 0
// Luma's bloom texture (bound by the C++ side when BloomType == 1).
Texture2D<float4> t8 : register(t8);

// Cubic B-spline filter in 4 bilinear fetches. Same weights and fetch layout as the bicubic upsample in Shaders/Includes/Bloom.hlsl,
// but takes the texture and sampler as arguments and reads the texel size from the texture (the game's mips do not use the Luma bloom cbuffer).
float4 sample_bspline4(Texture2D<float4> tex, SamplerState smp, float2 uv)
{
  float2 src_size;
  tex.GetDimensions(src_size.x, src_size.y);
  const float2 inv_src_size = rcp(src_size);

  float2 coord_grid = uv * src_size - 0.5;
  float2 index = floor(coord_grid);
  float2 fraction = coord_grid - index;
  float2 one_frac = 1.0 - fraction;
  float2 one_frac2 = one_frac * one_frac;
  float2 fraction2 = fraction * fraction;
  float2 w0 = 1.0 / 6.0 * one_frac2 * one_frac;
  float2 w1 = 2.0 / 3.0 - 0.5 * fraction2 * (2.0 - fraction);
  float2 w2 = 2.0 / 3.0 - 0.5 * one_frac2 * (2.0 - one_frac);
  float2 w3 = 1.0 / 6.0 * fraction2 * fraction;
  float2 g0 = w0 + w1;
  float2 g1 = w2 + w3;
  float2 h0 = ((w1 / g0) - 0.5 + index) * inv_src_size;
  float2 h1 = ((w3 / g1) + 1.5 + index) * inv_src_size;

  float4 tex00 = tex.SampleLevel(smp, float2(h0.x, h0.y), 0.0);
  float4 tex10 = tex.SampleLevel(smp, float2(h1.x, h0.y), 0.0);
  float4 tex01 = tex.SampleLevel(smp, float2(h0.x, h1.y), 0.0);
  float4 tex11 = tex.SampleLevel(smp, float2(h1.x, h1.y), 0.0);

  tex00 = lerp(tex01, tex00, g0.y);
  tex10 = lerp(tex11, tex10, g0.y);
  return lerp(tex10, tex00, g0.x);
}
#endif

void main(
  float2 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
#if TONEMAP_TYPE == 0
  float4 r0 = t2.Sample(s2, v0.xy);
  r0.w = r0.w + r0.w;
  float3 acc = r0.xyz * r0.w;

  float4 r1 = t1.Sample(s1, v0.xy);
  float a1 = r1.w + r1.w;
  acc = r1.xyz * a1 + acc;

  r1 = t3.Sample(s3, v0.xy);
  a1 = r1.w + r1.w;
  acc = r1.xyz * a1 + acc;

  r1 = t4.Sample(s4, v0.xy);
  a1 = r1.w + r1.w;
  acc = r1.xyz * a1 + acc;

  float3 scene = t0.Sample(s0, v0.xy).xyz;
  acc = scene * cb0[7].z + acc;
  o0.xyz = acc * cb0[7].y;
  o0.w = 1.0;
#else
  float3 bloom;
  if (LumaSettings.GameSettings.BloomType == 1)
  {
    bloom = t8.Sample(s0, v0.xy).rgb * LumaSettings.GameSettings.LumaBloomIntensity;
  }
  else
  {
    float4 m2 = sample_bspline4(t2, s2, v0.xy);
    float4 m1 = sample_bspline4(t1, s1, v0.xy);
    float4 m3 = sample_bspline4(t3, s3, v0.xy);
    float4 m4 = sample_bspline4(t4, s4, v0.xy);
    bloom = m2.rgb * (m2.w + m2.w)
          + m1.rgb * (m1.w + m1.w)
          + m3.rgb * (m3.w + m3.w)
          + m4.rgb * (m4.w + m4.w);
  }

  float3 scene = t0.Sample(s0, v0.xy).xyz;
  float3 acc = bloom + scene * cb0[7].z;
  o0.xyz = acc * cb0[7].y;
  o0.w = 1.0;
#endif
}
