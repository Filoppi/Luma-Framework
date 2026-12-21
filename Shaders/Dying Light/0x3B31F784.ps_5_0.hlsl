// ---- Created with 3Dmigoto v1.3.16 on Sat Apr 11 05:44:35 2026
Texture2D<float4> t2 : register(t2);

Texture2D<float4> t1 : register(t1);

Texture2D<float4> t0 : register(t0);

SamplerState s2_s : register(s2);

SamplerState s1_s : register(s1);

SamplerState s0_s : register(s0);

cbuffer cb0 : register(b0)
{
  float4 cb0[4];
}




// 3Dmigoto declarations
#define cmp -


void main(
  float4 v0 : SV_POSITION0,
  float4 v1 : TEXCOORD0,
  float4 v2 : TEXCOORD1,
  float4 v3 : TEXCOORD2,
  float4 v4 : TEXCOORD3,
  float4 v5 : TEXCOORD4,
  float4 v6 : TEXCOORD5,
  out float4 o0 : SV_TARGET0,
  out float4 o1 : SV_TARGET1,
  out float4 o2 : SV_TARGET2,
  out float2 o3 : SV_TARGET3)
{
  float4 r0,r1;
  uint4 bitmask, uiDest;
  float4 fDest;

  r0.xyzw = t1.Sample(s1_s, v1.xy).xyzw;
  r0.x = dot(float3(0.212500006,0.715399981,0.0720999986), r0.xyz);
  o0.w = saturate(r0.w * cb0[0].x + cb0[0].y);
  r0.x = cb0[0].z * r0.x;
  r0.x = log2(abs(r0.x));
  r0.x = 0.454545468 * r0.x;
  o0.xyz = exp2(r0.xxx);
  r0.xyz = t0.Sample(s0_s, v1.xy).xyz;
  o1.xyz = r0.xyz;
  o1.w = 0;
  r0.xy = t2.Sample(s2_s, v1.xy).yw;
  r0.xy = r0.yx * cb0[1].ww + cb0[2].xx;
  r1.xyzw = v3.xyzx * r0.yyyy;
  r0.xyzw = r0.xxxx * v4.xyzx + r1.xyzw;
  r0.xyzw = v5.xyzx + r0.xyzw;
  r1.x = dot(r0.yzw, r0.yzw);
  r1.x = rsqrt(r1.x);
  r0.xyzw = r1.xxxx * r0.xyzw;
  o2.xyzw = r0.xyzw * cb0[1].xxxy + cb0[1].xxxz;
  r0.xyzw = v2.xyzw / v6.xxyy;
  r0.xy = r0.xy + -r0.zw;
  r0.z = saturate(v6.x * cb0[2].y + cb0[2].z);
  r0.zw = r0.zz * -cb0[3].xy + cb0[3].xy;
  o3.xy = -r0.xy * r0.zw + v6.zw;
  return;
}