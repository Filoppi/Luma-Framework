#include "../../Includes/Common.hlsl"

cbuffer _Globals : register(b0)
{
  row_major float4x4 mP2V : packoffset(c0);
  row_major float4x4 mV2P : packoffset(c4);
  int nMaxRaySmpl : packoffset(c8);
  float4 vReflParam : packoffset(c9);
  float4 vDepthParam : packoffset(c10);
  float4 vDepthFadeParam : packoffset(c11);
  float4 vSampleEdgeFadeParam : packoffset(c12);
}

SamplerState __smpsDepth_s : register(s0);
SamplerState __smpsScene_s : register(s1);
SamplerState __smpsSceneNormal_s : register(s2);
Texture2D<float4> sDepth : register(t0);
Texture2D<float4> sScene : register(t1);
Texture2D<float4> sSceneNormal : register(t2);

#define cmp

// Now patched in c++ on all the similar shaders
void main(
  float4 v0 : SV_Position0,
  float4 v1 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2,r3,r4,r5,r6;
  int4 r1i, r4i;
  uint4 r1u;
  r0.xy = v1.xy * float2(0.5,-0.5) + float2(0.5,0.5);
  r0.z = sScene.Sample(__smpsScene_s, r0.xy).w;
  r0.z = cmp(r0.z != 0.000000);
  r1.xyz = sSceneNormal.Sample(__smpsSceneNormal_s, r0.xy).xyz;
  if (r0.z != 0) {
    r0.x = sDepth.SampleLevel(__smpsDepth_s, r0.xy, 0).x;
    r2.xyzw = mP2V._m10_m11_m12_m13 * v1.yyyy;
    r2.xyzw = v1.xxxx * mP2V._m00_m01_m02_m03 + r2.xyzw;
    r2.xyzw = r0.xxxx * mP2V._m20_m21_m22_m23 + r2.xyzw;
    r2.xyzw = mP2V._m30_m31_m32_m33 + r2.xyzw;
    r0.yzw = r2.xyz / r2.www;
    r1.xyz = float3(255,0.996336997,0.996336997) * r1.zxy;
    
    r1u.x = r1.x; // ftou
    r1.w = r1u.x & 15; // utof
    r2.x = r1.w * 0.000244200259 + r1.y;
    r1.x = r1u.x >> 4; // utof
    r2.y = r1.x * 0.000244200259 + r1.z;

    r1.xy = r2.xy * float2(2,2) + float2(-1,-1);
    r2.xyz = float3(1,1,1) + -abs(r1.xyx);
    r3.z = r2.x + -abs(r1.y);
    r1.z = cmp(r3.z >= 0);
    r2.xw = cmp(r1.xy >= float2(0,0));
    r2.xw = r2.xw ? float2(1,1) : float2(-1,-1);
    r2.xy = r2.yz * r2.xw;
    r3.xy = r1.zz ? r1.xy : r2.xy;
    r1.x = dot(r3.xyz, r3.xyz);
    r1.x = rsqrt(r1.x);
    r1.xyz = r3.xyz * r1.xxx;
    r1.w = dot(r0.yzw, r1.xyz);
    r1.w = r1.w + r1.w;
    r1.xyz = r1.xyz * -r1.www + r0.yzw;
    r1.w = dot(r1.xyz, r1.xyz);
    r1.w = rsqrt(r1.w);
    r1.w = r1.z * r1.w;
    r1.w = r1.w * vReflParam.z + vReflParam.w;
    r2.x = cmp(r1.w < 1);
    if (r2.x != 0) {
      r0.yzw = r1.xyz + r0.yzw;
      r2.xyzw = mV2P._m10_m11_m12_m13 * r0.zzzz;
      r2.xyzw = r0.yyyy * mV2P._m00_m01_m02_m03 + r2.xyzw;
      r2.xyzw = r0.wwww * mV2P._m20_m21_m22_m23 + r2.xyzw;
      r2.xyzw = mV2P._m30_m31_m32_m33 + r2.xyzw;
      r0.yzw = r2.xyz / r2.www;
      r1.xy = v1.xy;
      r1.z = r0.x;
      r0.yzw = -r1.xyz + r0.yzw;
      r2.x = vReflParam.y * r0.y;
      r2.x = max(abs(r2.x), abs(r0.z));
      r2.x = vReflParam.x / r2.x;
      r0.yzw = r2.xxx * r0.yzw;
      r1.xy = v1.xy * float2(0.5,-0.5) + float2(0.5,0.5);
      r1.xyz = r0.yzw * float3(0.5,-0.5,1) + r1.xyz;
      r1.w = saturate(r1.w);
      r2.xyzw = float4(0,0,0,0);
      r3.xyz = r1.xyz;
      r3.w = r0.x;
      r4i.x = 0;
      int nMaxRaySmplLuma = nMaxRaySmpl;
      nMaxRaySmplLuma = DVS1 * 10; //TODO
      while (true) {
        r4.y = cmp(r4i.x >= nMaxRaySmplLuma);
        if (r4.y != 0) break;
        r4.yz = cmp(r3.xy >= float2(0,0));
        r5.xy = cmp(float2(1,1) >= r3.xy);
        r4.yz = asfloat(asint(r4.yz) & asint(r5.xy));
        r4.y = asfloat(asint(r4.z) & asint(r4.y));
        if (r4.y != 0) {
          r4.y = sDepth.SampleLevel(__smpsDepth_s, r3.xy, 0).x;
          r4.z = cmp(r3.z < r4.y);
          if (r4.z != 0) {
            r4.z = saturate(r3.z);
            r4.z = r4.z * vDepthParam.x + vDepthParam.y;
            r4.z = 1 / r4.z;
            r4.w = r4.y * vDepthParam.x + vDepthParam.y;
            r4.w = 1 / r4.w;
            r4.z = r4.z + -r4.w;
            r5.xyz = r3.xyz;
            r5.xyz = -r0.wyz * float3(1,0.5,-0.5) + r5.zxy;
            r4.w = cmp(r3.w < r5.x);
            r5.w = cmp(r3.z < r3.w);
            r4.w = asfloat(asint(r4.w) & asint(r5.w));
            r5.x = saturate(r5.x);
            r5.x = r5.x * vDepthParam.x + vDepthParam.y;
            r5.x = 1 / r5.x;
            r5.w = r3.w * vDepthParam.x + vDepthParam.y;
            r5.w = 1 / r5.w;
            r5.x = r5.w + -r5.x;
            r5.w = r5.x + r4.z;
            r5.x = r5.x / r5.w;
            r6.xy = -r5.yz + r3.xy;
            r5.xy = r5.xx * r6.xy + r5.yz;
            r3.xy = r4.ww ? r5.xy : r3.xy;
            r4.w = cmp(r4.z < vDepthFadeParam.x);
            if (r4.w != 0) {
              r4.z = saturate(r4.z * vDepthFadeParam.y + vDepthFadeParam.z);
              r2.xyz = sScene.SampleLevel(__smpsScene_s, r3.xy, 0).xyz;
              r5.xy = float2(-0.5,-0.5) + r3.xy;
              r4.w = max(abs(r5.x), abs(r5.y));
              r4.w = saturate(r4.w * vSampleEdgeFadeParam.z + vSampleEdgeFadeParam.w);
              r5.x = r4i.x; // itof
              r5.x = saturate(r5.x * vSampleEdgeFadeParam.x + vSampleEdgeFadeParam.y);
              r4.w = max(r4.w, r1.w);
              r4.z = max(r5.x, r4.z);
              r4.z = max(r4.w, r4.z);
              r2.w = 1 + -r4.z;
            }
            r4i.x = nMaxRaySmplLuma;
          }
          r3.w = r4.y;
        } else {
          r4i.x = nMaxRaySmplLuma;
        }
        r3.xyz = r0.yzw * float3(0.5,-0.5,1) + r3.xyz;
        r4.y = cmp(r3.z < vDepthParam.z);
        r4i.y = r4.y ? nMaxRaySmplLuma : r4i.x;
        r4i.x = r4i.y + 1;
      }
      o0.xyzw = r2.xyzw;
    } else {
      o0.xyzw = float4(0,0,0,0);
    }
  } else {
    o0.xyzw = float4(0,0,0,0);
  }
}