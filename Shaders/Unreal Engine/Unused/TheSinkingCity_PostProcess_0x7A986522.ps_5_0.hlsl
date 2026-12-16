#include "../includes/Common.hlsl"

Texture2D<float4> t2 : register(t2);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t0 : register(t0);

SamplerState s2_s : register(s2);
SamplerState s1_s : register(s1);
SamplerState s0_s : register(s0);

cbuffer cb2 : register(b2)
{
  float4 cb2[7];
}

cbuffer cb1 : register(b1)
{
  float4 cb1[133];
}

cbuffer cb0 : register(b0)
{
  float4 cb0[26];
}

void main(
  float4 v0 : SV_POSITION0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2,r3;
  r0.xy = asuint(cb0[25].xy);
  r0.xy = v0.xy + -r0.xy;
  r0.xy = cb0[24].zw * r0.xy;
  r0.zw = float2(4,4) * r0.xy;
  r0.z = cb1[132].z * 0.2 + r0.z;
  r0.zw = t0.Sample(s0_s, r0.zw).xy;
  r0.zw = float2(-0.5,-0.5) + r0.zw;
  r0.zw = r0.zw + r0.zw;
  r1.x = cb2[4].y * cb2[4].z;
  r0.zw = r0.zw * r1.xx + r0.xy;
  r1.xyz = t2.Sample(s2_s, r0.xy).xyz;
  r0.x = 3 * cb2[4].y;
  r2.xy = r0.zw / r0.xx;
  r0.yz = r0.zw / cb2[5].yy;
  r0.yz = float2(0.5,0.5) + r0.yz;
  r0.yz = -cb2[5].zz + r0.yz;
  r0.y = t1.Sample(s1_s, r0.yz).x;
  r0.x = 0.5 / r0.x;
  r0.zw = float2(0.5,0.5) + r2.xy;
  r0.xz = r0.zw + -r0.xx;
  r0.x = t1.Sample(s1_s, r0.xz).y;
  r0.x = cb2[5].x * r0.x;
  r0.z = GetLuminance(r1.xyz); // Luma: fixed BT.601 luminance (it's still calculated in gamma space though!)
  r2.xyz = r0.zzz * cb2[4].xxx + -r1.xyz;
  r0.z = cb2[4].x * r0.z;
  r2.xyz = cb2[4].yyy * r2.xyz + r1.xyz;
  r3.xyz = r1.xyz * cb2[2].xyz + -r2.xyz;
  r2.xyz = r0.xxx * r3.xyz + r2.xyz;
  r1.xyz = r1.xyz * cb2[2].xyz + -r0.zzz;
  r0.xyz = r0.yyy * r1.xyz + r0.zzz;
  r0.xyz = r0.xyz + -r2.xyz;
  r0.xyz = cb2[6].yyy * r0.xyz + r2.xyz;
  r0.xyz = cb2[3].xyz + r0.xyz;
  //r0.xyz = max(0.0, r0.xyz); // Luma: disabled clamping
  o0.xyz = r0.xyz;
  o0.w = 1;
}