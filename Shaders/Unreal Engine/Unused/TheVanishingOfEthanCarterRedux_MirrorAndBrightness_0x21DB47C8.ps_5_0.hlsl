Texture2D<float4> t0 : register(t0);

SamplerState s0_s : register(s0);

cbuffer cb1 : register(b1)
{
  float4 cb1[5];
}

cbuffer cb0 : register(b0)
{
  float4 cb0[111];
}

// For some reason this shader flips the image horizontally
void main(
  float4 v0 : TEXCOORD0,
  float4 v1 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1;
  r0.x = cb0[42].x / cb0[110].z;
  r0.yz = v0.xy / v0.ww;
  r1.yz = r0.yz * cb0[40].xy + cb0[40].wz;
  r1.x = -r1.y + r0.x;
  r0.w = v0.x * 0.5 + 0.5;
  r0.w = max(9.99999997e-007, abs(r0.w));
  r0.w = pow(r0.w, cb1[4].x);

  r0.xyz = t0.Sample(s0_s, r1.xz).xyz;
  
  r0.xyz = r0.xyz * r0.w + cb1[1].xyz;

  //r0.xyz = max(0.0, r0.xyz); // Luma: disabled clamping
  
  o0.xyz = r0.xyz;
  o0.w = 1;
}