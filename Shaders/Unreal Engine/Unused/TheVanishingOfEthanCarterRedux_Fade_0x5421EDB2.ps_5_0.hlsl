Texture2D<float4> t0 : register(t0);

SamplerState s0_s : register(s0);

cbuffer cb1 : register(b1)
{
  float4 cb1[7];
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
  float4 r0,r1;
  r0.xy = v0.xy / v0.ww;
  r0.xy = r0.xy * cb0[40].xy + cb0[40].wz;
  r0.xyz = t0.Sample(s0_s, r0.xy).xyz;
  r1.xyz = cb1[2].xyz + -r0.xyz;
  r0.xyz = cb1[6].xxx * r1.xyz + r0.xyz;
  r0.xyz = cb1[3].xyz + r0.xyz;

  //r0.xyz = max(0.0, r0.xyz); // Luma: disabled clamping
  
  o0.xyz = r0.xyz;
  o0.w = 1;
}