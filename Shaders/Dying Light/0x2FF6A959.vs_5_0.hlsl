// ---- Created with 3Dmigoto v1.3.16 on Sat Apr 11 05:44:32 2026
cbuffer cb4 : register(b4)
{
  float4 cb4[1536];
}

cbuffer cb2 : register(b2)
{
  float4 cb2[7];
}

cbuffer cb0 : register(b0)
{
  float4 cb0[5];
}




// 3Dmigoto declarations
#define cmp -


void main(
  float4 v0 : POSITION0,
  float4 v1 : BLENDWEIGHT0,
  float4 v2 : BLENDINDICES0,
  float3 v3 : NORMAL0,
  float4 v4 : TANGENT0,
  float2 v5 : TEXCOORD0,
  out float4 o0 : SV_Position0,
  out float4 o1 : TEXCOORD0,
  out float4 o2 : TEXCOORD1,
  out float4 o3 : TEXCOORD2,
  out float4 o4 : TEXCOORD3,
  out float4 o5 : TEXCOORD4,
  out float4 o6 : TEXCOORD5)
{
  float4 r0,r1,r2,r3,r4;
  uint4 bitmask, uiDest;
  float4 fDest;

  r0.xyzw = float4(765.299988,765.299988,765.299988,765.299988) * v2.xyzw;
  r0.xyzw = (int4)r0.xyzw;
  bitmask.x = ((~(-1 << 31)) << 1) & 0xffffffff;  r1.x = (((uint)r0.x << 1) & bitmask.x) | ((uint)1 & ~bitmask.x);
  bitmask.y = ((~(-1 << 31)) << 1) & 0xffffffff;  r1.y = (((uint)r0.y << 1) & bitmask.y) | ((uint)1 & ~bitmask.y);
  bitmask.z = ((~(-1 << 31)) << 1) & 0xffffffff;  r1.z = (((uint)r0.z << 1) & bitmask.z) | ((uint)1 & ~bitmask.z);
  bitmask.w = ((~(-1 << 31)) << 1) & 0xffffffff;  r1.w = (((uint)r0.w << 1) & bitmask.w) | ((uint)1 & ~bitmask.w);
  r0.xyzw = (uint4)r0.xyzw << int4(1,1,1,1);
  r2.xyzw = cb4[r1.y+0].xyzw * v1.yyyy;
  r2.xyzw = cb4[r1.x+0].xyzw * v1.xxxx + r2.xyzw;
  r2.xyzw = cb4[r1.z+0].xyzw * v1.zzzz + r2.xyzw;
  r1.xyzw = cb4[r1.w+0].xyzw * v1.wwww + r2.xyzw;
  r2.y = dot(v0.xyzw, r1.xyzw);
  r3.xyzw = cb4[r0.y+0].xyzw * v1.yyyy;
  r3.xyzw = cb4[r0.x+0].xyzw * v1.xxxx + r3.xyzw;
  r3.xyzw = cb4[r0.z+0].xyzw * v1.zzzz + r3.xyzw;
  r3.xyzw = cb4[r0.w+0].xyzw * v1.wwww + r3.xyzw;
  r0.xyzw = (int4)r0.xyzw + int4(2,2,2,2);
  r2.x = dot(v0.xyzw, r3.xyzw);
  r4.xyzw = cb4[r0.y+0].xyzw * v1.yyyy;
  r4.xyzw = cb4[r0.x+0].xyzw * v1.xxxx + r4.xyzw;
  r4.xyzw = cb4[r0.z+0].xyzw * v1.zzzz + r4.xyzw;
  r0.xyzw = cb4[r0.w+0].xyzw * v1.wwww + r4.xyzw;
  r2.z = dot(v0.xyzw, r0.xyzw);
  r2.w = 1;
  r4.x = dot(r2.xyzw, cb2[0].xyzw);
  r4.y = dot(r2.xyzw, cb2[1].xyzw);
  r4.w = dot(r2.xyzw, cb2[3].xyzw);
  o0.xyw = r4.xyw;
  o2.xy = r4.xy;
  o6.x = r4.w;
  o0.z = dot(r2.xyzw, cb2[2].xyzw);
  o1.xy = cb0[0].ww * v5.xy;
  o2.z = dot(r2.xyzw, cb0[1].xyzw);
  o2.w = dot(r2.xyzw, cb0[2].xyzw);
  o6.y = dot(r2.xyzw, cb0[4].xyzw);
  r2.z = dot(v3.xyz, r0.xyz);
  r0.z = dot(v4.xyz, r0.xyz);
  r2.x = dot(v3.xyz, r3.xyz);
  r0.x = dot(v4.xyz, r3.xyz);
  r2.y = dot(v3.xyz, r1.xyz);
  r0.y = dot(v4.xyz, r1.xyz);
  r1.x = dot(r2.xyz, cb2[4].xyz);
  r1.y = dot(r2.xyz, cb2[5].xyz);
  r1.z = dot(r2.xyz, cb2[6].xyz);
  r0.w = dot(r1.xyz, r1.xyz);
  r0.w = rsqrt(r0.w);
  r1.xyz = r1.xyz * r0.www;
  r2.x = dot(r0.xyz, cb2[4].xyz);
  r2.y = dot(r0.xyz, cb2[5].xyz);
  r2.z = dot(r0.xyz, cb2[6].xyz);
  r0.x = dot(r2.xyz, r2.xyz);
  r0.x = rsqrt(r0.x);
  r0.xyz = r2.xyz * r0.xxx;
  r2.xyz = r1.zxy * r0.yzx;
  r2.xyz = r1.yzx * r0.zxy + -r2.xyz;
  o5.xyz = r1.xyz;
  o4.xyz = r0.xyz;
  o3.xyz = v4.www * r2.xyz;
  o6.zw = float2(0,0);
  o1.zw = float2(0,0);
  o3.w = 0;
  o4.w = 0;
  o5.w = 0;
  return;
}