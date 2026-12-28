#define cmp
#define asfloatbits(value) asfloat((asuint(value) * 3u) * 0xaaaaaaabu)

Texture3D<float4> t3 : register(t3);

Texture2D<float4> t2 : register(t2);

Texture2D<float4> t1 : register(t1);

Texture2D<float4> t0 : register(t0);

SamplerState s2_s : register(s2);

SamplerState s1_s : register(s1);

SamplerState s0_s : register(s0);

cbuffer cb1 : register(b1)
{
  float4 cb1[136];
}

cbuffer cb0 : register(b0)
{
  float4 cb0[69];
}




void main(
  linear noperspective float2 in_v0_xy : TEXCOORD0,
  linear noperspective float2 in_v0_zw : TEXCOORD3,
  linear noperspective float3 v1 : TEXCOORD1,
  linear noperspective float4 v2 : TEXCOORD2,
  linear noperspective float2 v3 : TEXCOORD4,
  linear noperspective float4 v4 : SV_POSITION0,
  out float4 o0 : SV_Target0)
{
  float4 v0 = 0;
  v0.xy = in_v0_xy;
  v0.zw = in_v0_zw;
  float4 r0,r3,r4,r5;
  uint4 r1,r2,r6,r7,r8;

  r0.xyzw = asint(cb0[65].xzyw);
  r0.xz = asfloat(cmp(v4.xy < r0.xz) ? ~0u : 0u);
  r0.yw = asfloat(cmp(r0.yw < v4.xy) ? ~0u : 0u);
  r0.x = asfloatbits(asint(r0.y) | asint(r0.x));
  r0.x = asfloatbits(asint(r0.z) | asint(r0.x));
  r0.x = asfloatbits(asint(r0.w) | asint(r0.x));
  if (asuint(r0.x) == 0) {
    r0.x = v2.w * 543.309998 + v2.z;
    r0.x = sin(r0.x);
    r0.x = 493013.0 * r0.x;
    r0.x = frac(r0.x);
    r0.yz = cb0[54].zw * v3.xy;
    r1.xy = (uint2)((int2)r0.yz);
    r0.y = saturate(6.0 * cb0[62].y);
    r0.y = r0.y * -3.0 + 8.0;
    r0.y = rcp(r0.y);
    r2.xyzw = (uint4)(asint(r1.xyxy) + int4(-1,0,0,-1));
    r3.xy = asfloat(r2.zw);
    r3.zw = float2(0.0,0.0);
    r3.xyz = t0.Load(asint(r3.xyw)).xyz;
    r2.zw = asuint((float2)(float2(0.0,0.0)));
    r2.xyz = asuint((float3)(t0.Load(asint(r2.xyw)).xyz));
    r1.zw = asuint((float2)(float2(0.0,0.0)));
    r4.xyz = t0.Load(asint(r1.xyw)).xyz;
    r1.xyzw = (uint4)(asint(r1.xyxy) + int4(0,1,1,0));
    r5.xy = asfloat(r1.zw);
    r5.zw = float2(0.0,0.0);
    r5.xyz = t0.Load(asint(r5.xyw)).xyz;
    r1.zw = asuint((float2)(float2(0.0,0.0)));
    r1.xyz = asuint((float3)(t0.Load(asint(r1.xyw)).xyz));
    r6.xyz = asuint((float3)(min(r5.xyz, r4.xyz)));
    r6.xyz = asuint((float3)(min(asfloat(r6.xyz), asfloat(r2.xyz))));
    r7.xyz = asuint((float3)(min(r3.xyz, asfloat(r1.xyz))));
    r6.xyz = asuint((float3)(min(asfloat(r7.xyz), asfloat(r6.xyz))));
    r7.xyz = asuint((float3)(max(r5.xyz, r4.xyz)));
    r7.xyz = asuint((float3)(max(asfloat(r7.xyz), asfloat(r2.xyz))));
    r8.xyz = asuint((float3)(max(r3.xyz, asfloat(r1.xyz))));
    r7.xyz = asuint((float3)(max(asfloat(r8.xyz), asfloat(r7.xyz))));
    r8.xyz = (uint3)(-asint(r7.xyz) + int3(2129690299,2129690299,2129690299));
    r7.xyz = asuint((float3)(float3(1.0,1.0,1.0) + -asfloat(r7.xyz)));
    r6.xyz = asuint((float3)(min(asfloat(r7.xyz), asfloat(r6.xyz))));
    r6.xyz = asuint((float3)(saturate(asfloat(r6.xyz) * asfloat(r8.xyz))));
    r6.xyz = (uint3)(r6.xyz >> uint3(1,1,1));
    r6.xyz = (uint3)(asint(r6.xyz) + int3(532432441,532432441,532432441));
    r0.yzw = asfloat(r6.xyz) * -r0.yyy;
    r6.xyz = asuint((float3)(r0.yzw * float3(4.0,4.0,4.0) + float3(1.0,1.0,1.0)));
    r7.xyz = (uint3)(-asint(r6.xyz) + int3(2129764351,2129764351,2129764351));
    r6.xyz = asuint((float3)(-asfloat(r7.xyz) * asfloat(r6.xyz) + float3(2.0,2.0,2.0)));
    r6.xyz = asuint((float3)(asfloat(r7.xyz) * asfloat(r6.xyz)));
    r2.xyz = asuint((float3)(asfloat(r2.xyz) * r0.yzw));
    r2.xyz = asuint((float3)(r3.xyz * r0.yzw + asfloat(r2.xyz)));
    r2.xyz = asuint((float3)(r5.xyz * r0.yzw + asfloat(r2.xyz)));
    r0.yzw = asfloat(r1.xyz) * r0.yzw + asfloat(r2.xyz);
    r0.yzw = r0.yzw + r4.xyz;
    r0.yzw = saturate(r0.yzw * asfloat(r6.xyz));
    r0.yzw = cb1[135].zzz * r0.yzw;
    r1.xy = asuint((float2)(cb0[58].zw * v0.xy + cb0[59].xy));
    r1.xy = asuint((float2)(max(cb0[50].zw, asfloat(r1.xy))));
    r1.xy = asuint((float2)(min(cb0[51].xy, asfloat(r1.xy))));
    r1.xyz = asuint((float3)(t1.Sample(s0_s, asfloat(r1.xy)).xyz));
    r1.xyz = asuint((float3)(cb1[135].zzz * asfloat(r1.xyz)));
    r2.xy = asuint((float2)(v0.zw * cb0[68].zw + cb0[68].xy));
    r2.xy = asuint((float2)(asfloat(r2.xy) * float2(0.5,-0.5) + float2(0.5,0.5)));
    r2.xyz = asuint((float3)(t2.Sample(s1_s, asfloat(r2.xy)).xyz));
    r2.xyz = asuint((float3)(asfloat(r2.xyz) * cb0[67].xyz + cb0[61].xyz));
    r1.xyz = asuint((float3)(asfloat(r2.xyz) * asfloat(r1.xyz)));
    r0.yzw = r0.yzw * cb0[60].xyz + asfloat(r1.xyz);
    r0.yzw = v1.xxx * r0.yzw;
    r1.xy = asuint((float2)(cb0[62].xx * v1.yz));
    r1.x = asuint((float)(dot(asfloat(r1.xy), asfloat(r1.xy))));
    r1.x = asuint((float)(1.0 + asfloat(r1.x)));
    r1.x = asuint((float)(rcp(asfloat(r1.x))));
    r1.x = asuint((float)(asfloat(r1.x) * asfloat(r1.x)));
    r0.yzw = asfloat(r1.xxx) * r0.yzw;
    r1.x = asuint((float)(dot(r0.yzw, float3(0.300000012,0.589999974,0.109999999))));
    r1.x = asuint((float)(1.0 + -asfloat(r1.x)));
    r1.x = asuint((float)(max(0.0, asfloat(r1.x))));
    r1.x = asuint((float)(asfloat(r1.x) * asfloat(r1.x)));
    r1.x = asuint((float)(min(1.0, asfloat(r1.x))));
    r1.x = asuint((float)(cb0[64].x * asfloat(r1.x)));
    r1.y = asuint((float)(asfloat(r1.x) * -0.5 + 1.0));
    r1.x = asuint((float)(r0.x * asfloat(r1.x) + asfloat(r1.y)));
    r0.yzw = r0.yzw * asfloat(r1.xxx) + float3(0.00266771927,0.00266771927,0.00266771927);
    r0.yzw = log2(r0.yzw);
    r0.yzw = saturate(r0.yzw * float3(0.0714285746,0.0714285746,0.0714285746) + float3(0.610726953,0.610726953,0.610726953));
    r0.yzw = r0.yzw * float3(0.96875,0.96875,0.96875) + float3(0.015625,0.015625,0.015625);
    r0.yzw = t3.Sample(s2_s, r0.yzw).xyz;
    r1.xyz = asuint((float3)(float3(1.04999995,1.04999995,1.04999995) * r0.yzw));
    o0.w = saturate(dot(asfloat(r1.xyz), float3(0.298999995,0.587000012,0.114)));
    r0.x = r0.x * 0.00390625 + -0.001953125;
    r0.xyz = r0.yzw * float3(1.04999995,1.04999995,1.04999995) + r0.xxx;
    if (asuint(cb0[66].y) != 0) {
      r1.xyz = asuint((float3)(log2(r0.xyz)));
      r1.xyz = asuint((float3)(float3(0.0126833133,0.0126833133,0.0126833133) * asfloat(r1.xyz)));
      r1.xyz = asuint((float3)(exp2(asfloat(r1.xyz))));
      r2.xyz = asuint((float3)(float3(-0.8359375,-0.8359375,-0.8359375) + asfloat(r1.xyz)));
      r2.xyz = asuint((float3)(max(float3(0.0,0.0,0.0), asfloat(r2.xyz))));
      r1.xyz = asuint((float3)(-asfloat(r1.xyz) * float3(18.6875,18.6875,18.6875) + float3(18.8515625,18.8515625,18.8515625)));
      r1.xyz = asuint((float3)(asfloat(r2.xyz) / asfloat(r1.xyz)));
      r1.xyz = asuint((float3)(log2(asfloat(r1.xyz))));
      r1.xyz = asuint((float3)(float3(6.27739477,6.27739477,6.27739477) * asfloat(r1.xyz)));
      r1.xyz = asuint((float3)(exp2(asfloat(r1.xyz))));
      r1.xyz = asuint((float3)(float3(10000.0,10000.0,10000.0) * asfloat(r1.xyz)));
      r1.xyz = asuint((float3)(asfloat(r1.xyz) / cb0[66].xxx));
      r1.xyz = asuint((float3)(max(float3(6.10351999e-05,6.10351999e-05,6.10351999e-05), asfloat(r1.xyz))));
      r2.xyz = asuint((float3)(float3(12.9200001,12.9200001,12.9200001) * asfloat(r1.xyz)));
      r1.xyz = asuint((float3)(max(float3(0.00313066994,0.00313066994,0.00313066994), asfloat(r1.xyz))));
      r1.xyz = asuint((float3)(log2(asfloat(r1.xyz))));
      r1.xyz = asuint((float3)(float3(0.416666657,0.416666657,0.416666657) * asfloat(r1.xyz)));
      r1.xyz = asuint((float3)(exp2(asfloat(r1.xyz))));
      r1.xyz = asuint((float3)(asfloat(r1.xyz) * float3(1.05499995,1.05499995,1.05499995) + float3(-0.0549999997,-0.0549999997,-0.0549999997)));
      o0.xyz = min(asfloat(r2.xyz), asfloat(r1.xyz));
    } else {
      o0.xyz = r0.xyz;
    }
  } else {
    o0.xyzw = float4(0.0,0.0,0.0,0.0);
  }
}