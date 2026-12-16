cbuffer _Globals : register(b0)
{
  float4 tor : packoffset(c0);
  float4 tog : packoffset(c1);
  float4 tob : packoffset(c2);
  float4 consts : packoffset(c3);
}

SamplerState tex0_s : register(s0);
SamplerState tex1_s : register(s1);
SamplerState tex2_s : register(s2);
Texture2D<float4> tex0 : register(t0);
Texture2D<float4> tex1 : register(t1);
Texture2D<float4> tex2 : register(t2);

void main(
  float2 v0 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1;
  o0.w = consts.w;
  r0.xyzw = tex0.Sample(tex0_s, v0.xy).xyzw;
  r1.xyzw = tex1.Sample(tex1_s, v0.xy).xyzw;
  r0.y = r1.x;
  r1.xyzw = tex2.Sample(tex2_s, v0.xy).xyzw;
  r0.z = r1.x;
  r0.w = consts.x;
  o0.x = dot(tor.xyzw, r0.xyzw);
  o0.y = dot(tog.xyzw, r0.xyzw);
  o0.z = dot(tob.xyzw, r0.xyzw);
}