cbuffer M_Common_Misc_PSConstants : register(b7)
{
  float4 mVPosToUVScaleAndOffset : packoffset(c0);
  float3 mGammaPower : packoffset(c1);
  float4 mWorldToDepthCoefficients : packoffset(c2);
}

SamplerState baseTexture_sampler : register(s0);
Texture2D<float4> baseTexture : register(t0);

void main(
  linear noperspective float4 v0 : SV_POSITION0,
  out float4 o0 : SV_TARGET0)
{
  float4 r0;
  r0.xy = v0.xy * mVPosToUVScaleAndOffset.xy + mVPosToUVScaleAndOffset.zw;
  o0.xyzw = baseTexture.Sample(baseTexture_sampler, r0.xy).xyzw;
}