#include "../includes/Common.hlsl"

#define cmp
#define asfloatbits(value) asfloat((asuint(value) * 3u) * 0xaaaaaaabu)

Texture2D<float4> t1 : register(t1);

Texture2D<float4> t0 : register(t0);

SamplerState s1_s : register(s1);

SamplerState s0_s : register(s0);

cbuffer cb2 : register(b2)
{
  float4 cb2[8];
}

cbuffer cb1 : register(b1)
{
  float4 cb1[12];
}

cbuffer cb0 : register(b0)
{
  float4 cb0[82];
}

// TODO: make sure this is the only Sky shader, or add the others too
// Note: this can influence moon shafts too, maybe negatively
void main(
  linear centroid float4 v0 : TEXCOORD10,
  linear centroid float4 v1 : TEXCOORD11,
  float4 v2 : TEXCOORD0,
  float4 v3 : VELOCITY_PREV_POS0,
  float4 v4 : TEXCOORD8,
  linear noperspective float4 v5 : SV_Position0,
  bool in_v6_x : SV_IsFrontFace0,
  out float4 o0 : SV_Target0,
  out float4 o1 : SV_Target1,
  out float4 o2 : SV_Target2,
  out float4 o3 : SV_Target3,
  out float4 o4 : SV_Target4,
  out float4 o5 : SV_Target5,
  out float4 o6 : SV_Target6)
{
  float4 v6 = 0;
  v6.x = asfloat(in_v6_x ? ~0u : 0u);
  float4 r1,r4,r5;
  uint4 r0,r2,r3;

  r0.xyz = asuint((float3)(v1.zxy * v0.yzx));
  r0.xyz = asuint((float3)(v1.yzx * v0.zxy + -asfloat(r0.xyz)));
  r0.xyz = asuint((float3)(v1.www * asfloat(r0.xyz)));
  r1.xy = -cb0[42].xy + v5.xy;
  r1.xy = r1.xy * cb0[43].zw + float2(-0.5,-0.5);
  r1.xy = v5.ww * r1.xy;
  r2.xyz = asuint((float3)(cb0[50].www * float3(0.0,0.0,1.0) + cb0[50].xyz));
  r0.w = asuint((float)(dot(asfloat(r2.xyz), asfloat(r2.xyz))));
  r0.w = asuint((float)(rsqrt(asfloat(r0.w))));
  r2.xyz = asuint((float3)(asfloat(r2.xyz) * asfloat(r0.www)));
  r0.xyz = asuint((float3)(asfloat(r2.yyy) * asfloat(r0.xyz)));
  r0.xyz = asuint((float3)(asfloat(r2.xxx) * v0.xyz + asfloat(r0.xyz)));
  r0.xyz = asuint((float3)(asfloat(r2.zzz) * v1.xyz + asfloat(r0.xyz)));
  r0.w = asuint((float)(dot(asfloat(r0.xyz), asfloat(r0.xyz))));
  r0.w = asuint((float)(rsqrt(asfloat(r0.w))));
  r0.xyz = asuint((float3)(asfloat(r0.xyz) * asfloat(r0.www)));
  r2.xyzw = asuint((float4)(t0.Sample(s0_s, v2.xy).xyzw));
  r0.w = asuint((float)(cb2[7].x * cb0[54].z));
  r0.w = asuint((float)(frac(asfloat(r0.w))));
  r1.z = 0.2 * asfloat(r0.w);
  r1.zw = -v2.zw * r1.zz + v2.xy;
  r3.xyzw = asuint((float4)(t1.Sample(s1_s, r1.zw).xyzw));
  r1.z = cb0[54].z * cb2[7].x + 0.5;
  r1.z = frac(r1.z);
  r1.xyz = float3(2.0,-2.0,0.2) * r1.xyz;
  r1.zw = -v2.zw * r1.zz + v2.xy;
  r4.xyzw = t1.Sample(s1_s, r1.zw).xyzw;
  r0.w = asuint((float)(-0.5 + asfloat(r0.w)));
  r0.w = asuint((float)(abs(asfloat(r0.w)) + abs(asfloat(r0.w))));
  r0.w = asuint((float)(-asfloat(r0.w) * asfloat(r0.w) + 1.0));
  r0.w = asuint((float)(-asfloat(r0.w) * asfloat(r0.w) + 1.0));
  r4.xyzw = r4.xyzw + -asfloat(r3.xyzw);
  r3.xyzw = asuint((float4)(asfloat(r0.wwww) * r4.xyzw + asfloat(r3.xyzw)));
  r3.xyz = asuint((float3)(asfloat(r3.xyz) + -asfloat(r2.xyz)));
  r2.xyz = asuint((float3)(asfloat(r3.www) * asfloat(r3.xyz) + asfloat(r2.xyz)));
  r3.xyz = asuint((float3)(cb2[7].yyy * asfloat(r2.xyz) + -asfloat(r2.xyz)));
  r2.xyz = asuint((float3)(asfloat(r2.www) * asfloat(r3.xyz) + asfloat(r2.xyz)));
  r2.xyz = asuint((float3)(asfloat(r2.xyz) * cb2[7].zzz + cb2[1].xyz));
#if ENABLE_LUMA
  {
    // Boost the sky brightness a bit as it was extremely dim/clipped in the game
    float normalizationPoint = 0.025; // Found empyrically
    float fakeHDRIntensity = 0.4;
    float fakeHDRSaturation = 0.2; // Boosting saturation in the sky just looks nice!
    r2.xyz = asuint((float3)FakeHDR((float3)asfloat(r2.xyz), normalizationPoint, fakeHDRIntensity, fakeHDRSaturation));
  }
#endif
  r2.xyz = asuint((float3)(max(float3(0.0,0.0,0.0), asfloat(r2.xyz))));
  r0.w = cmp(0.0 < cb0[52].w) ? ~0u : 0u;
  if (r0.w != 0) {
    r3.xyz = asuint((float3)(-cb0[52].xyz + v4.xyz));
    r4.xyz = -cb1[8].xyz + asfloat(r3.xyz);
    r5.xyz = float3(1.0,1.0,1.0) + cb1[9].xyz;
    r4.xyz = asfloat(cmp(r5.xyz < abs(r4.xyz)) ? ~0u : 0u);
    r0.w = (uint)(asint(r4.y) | asint(r4.x));
    r0.w = (uint)(asint(r4.z) | asint(r0.w));
    r1.z = dot(asfloat(r3.xyz), float3(0.577000022,0.577000022,0.577000022));
    r1.z = 0.002 * r1.z;
    r1.z = frac(r1.z);
    r1.z = asfloat(cmp(0.5 < r1.z) ? ~0u : 0u);
    r3.xyz = (uint3)(asuint(r1.zzz) ? uint3(0,1065353216,1065353216) : uint3(1065353216,1065353216,0));
    r2.xyz = (uint3)(r0.www ? r3.xyz : r2.xyz);
  }
  r2.w = asuint((float)(GetLuminance(asfloat(r2.xyz)))); // Luma: fix BT.601 luminance coeffs
  r1.zw = asfloatbits((uint2)cb1[11].xy);
  r1.xy = r1.xy / v5.ww;
  r1.xy = -cb0[18].xy + r1.xy;
  r3.xy = asuint((float2)(v3.xy / v3.ww));
  r3.xy = asuint((float2)(-cb0[81].xy + asfloat(r3.xy)));
  r1.xy = -asfloat(r3.xy) + r1.xy;
  r1.xy = r1.xy * float2(0.2495,0.2495) + float2(0.499992371,0.499992371);
  o6.xy = v3.zz * r1.xy;
  o6.zw = float2(0.0,0.0);
  o1.xyz = asfloat(r0.xyz) * float3(0.5,0.5,0.5) + float3(0.5,0.5,0.5);
  r0.x = (uint)(asuint(r1.w) << 1);
  r0.x = (uint)(asint(r0.x) + asint(r1.z));
  r0.x = asuint((float)(r0.x));
  o1.w = 0.333333343 * asfloat(r0.x);
  o0.xyzw = asfloat(r2.xyzw);
  o2.xyzw = float4(0.0,0.0,0.0,0.0);
  o3.xyzw = float4(0.0,0.0,0.0,0.0);
  o4.xyzw = float4(0.0,0.0,0.0,0.0);
  o5.xyzw = float4(1.0,1.0,1.0,1.0);
}