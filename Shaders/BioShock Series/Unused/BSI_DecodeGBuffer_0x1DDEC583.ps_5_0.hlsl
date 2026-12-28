#include "Includes/Common.hlsl"

SamplerState PrimaryColorN_s : register(s0);
Texture2D<float4> PrimaryColorN : register(t0);

// Outputs the "light attenuation" texture
void main(
  float4 v0 : TEXCOORD0,
  float4 v1 : TEXCOORD1,
  float4 v2 : TEXCOORD2,
  out float4 o0 : SV_Target0)
{
  o0.xyzw = PrimaryColorN.SampleLevel(PrimaryColorN_s, v2.wz, 0).xyzw;
#if BIOSHOCK_INFINITE_UPGRADE_ALL_TEXTURE_FORMATS
  o0 = saturate(o0); // Luma!
  // Luma: for some reason this texture was written with a pure UNORM view but here sampled with UNORM_SRGB, given that Luma upgrades textures to FLOAT, we need to do this manually
  o0.xyz = gamma_sRGB_to_linear(o0.xyz, GCT_NONE);
#endif
}