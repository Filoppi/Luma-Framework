cbuffer PerInstanceCB : register(b2)
{
  float4 cb_bink_adj : packoffset(c0);
  float4 cb_bink_yscale : packoffset(c1);
  float4 cb_bink_crc : packoffset(c2);
  float4 cb_bink_cbc : packoffset(c3);
}

SamplerState smp_bilinearsampler_s : register(s0);
Texture2D<float> ro_binkcb : register(t0);
Texture2D<float> ro_binkcr : register(t1);
Texture2D<float> ro_binky : register(t2);

void main(
  float4 v0 : INTERP0,
  out float4 o0 : SV_TARGET0)
{
  float4 r0;
  r0.x = ro_binkcr.Sample(smp_bilinearsampler_s, v0.xy).x;
  r0.xyz = cb_bink_crc.xyz * r0.xxx;
  r0.w = ro_binky.Sample(smp_bilinearsampler_s, v0.xy).x;
  r0.xyz = r0.www * cb_bink_yscale.xyz + r0.xyz;
  r0.w = ro_binkcb.Sample(smp_bilinearsampler_s, v0.xy).x;
  r0.xyz = r0.www * cb_bink_cbc.xyz + r0.xyz;
  r0.xyz = cb_bink_adj.xyz + r0.xyz;
  r0.xyz = log2(r0.xyz);
  r0.xyz = float3(2.20000005,2.20000005,2.20000005) * r0.xyz;
  o0.xyz = exp2(r0.xyz);
  o0.w = 1;
}