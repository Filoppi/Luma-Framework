cbuffer _Globals : register(b0)
{
  float Brightness : packoffset(c0);
}

SamplerState TextureSampler_s : register(s0);
Texture2D<float4> Tex0 : register(t0);

void main(
  float4 v0 : SV_Position0,
  float2 v1 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  float4 r0;
  r0.xyzw = Tex0.Sample(TextureSampler_s, v1.xy).xyzw;
  o0.xyz = (Brightness + r0.xyz); // Luma: removed saturate!
  o0.w = r0.w;
}