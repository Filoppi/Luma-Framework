#include "Includes/Common.hlsl"
#include "../Includes/Reinhard.hlsl"

#define cmp
#define asfloatbits(value) asfloat((asuint(value) * 3u) * 0xaaaaaaabu)

cbuffer SSRCompute : register(b0)
{
  float2 OneOverDestTextureSize : packoffset(c0);
  float DepthScale : packoffset(c0.z);
  uint SampleIndex : packoffset(c0.w);
  uint2 DestTextureSize : packoffset(c1);
  uint2 SourceTextureSize : packoffset(c1.z);
}

SamplerState ColorClamp : register(s0);
Texture2D<float4> SSRCompute__InputTexture : register(t0);
RWTexture2D<float4> SSRCompute__OutputTextureRW : register(u0);

[numthreads(8, 8, 1)]
void main(
  uint3 in_vThreadID : SV_DispatchThreadID)
{
  float3 vThreadID = asfloatbits(in_vThreadID);
  float4 r0;
  r0.xy = asfloat(cmp(asuint(vThreadID.xy) < asuint(asfloat(DestTextureSize.xy))) ? ~0u : 0u);
  r0.x = asfloatbits(asint(r0.y) & asint(r0.x));
  if (asuint(r0.x) != 0) {
    r0.xy = asuint(vThreadID.xy);
    r0.xy = float2(0.5,0.5) + r0.xy;
    r0.xy = OneOverDestTextureSize.xy * r0.xy;
    r0.xyzw = SSRCompute__InputTexture.SampleLevel(ColorClamp, r0.xy, 0.0).xyzw;
    SSRCompute__OutputTextureRW[asint(vThreadID.xy)] = r0.xyzw;
  }
}