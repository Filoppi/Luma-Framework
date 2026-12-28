Texture2D<float4> t0 : register(t0);

SamplerState s0_s : register(s0);

cbuffer cb1 : register(b1)
{
  float4 cb1[5];
}

cbuffer cb0 : register(b0)
{
  float4 cb0[41];
}

void main(
  float4 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2;
  r0.xy = v0.xy * float2(0.5,0.5) + float2(0,-0.199999988);
  r0.x = dot(r0.xy, r0.xy);
  r0.x = sqrt(r0.x);
  r0.x = -r0.x * 0.333333343 + 1;
  r0.x = max(9.99999997e-007, r0.x);
  r0.x = pow(r0.x, cb1[4].x);
  r0.x = saturate(cb1[4].y * r0.x);
  r0.xyz = r0.xxx * float3(0.0588229895,0.321569026,0.501960993) + float3(0.941177011,0.678430974,0.498039007);
  r1.xy = v0.xy / v0.ww;
  r1.xy = r1.xy * cb0[40].xy + cb0[40].wz;
  r1.xyz = t0.Sample(s0_s, r1.xy).xyz;
  r2.xyz = r1.xyz * r0.xyz;
  r0.xyz = -r0.xyz * r1.xyz + r1.xyz;
  r0.xyz = cb1[4].zzz * r0.xyz + r2.xyz;
  r0.xyz = cb1[1].xyz + r0.xyz;

  //r0.xyz = max(0.0, r0.xyz); // Luma: disabled clamping

  o0.xyz = r0.xyz;
  o0.w = 1;
}