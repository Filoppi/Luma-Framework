#include "../Includes/Common.hlsl"
#include "../Includes/ColorGradingLUT.hlsl"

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
  r0.xyzw = baseTexture.Sample(baseTexture_sampler, r0.xy).xyzw;
#if 1 // Luma: prevent NaNs
  r0.xyz = max(r0.xyz, 0.0);
  r0.a = saturate(r0.a);
#endif
  o0.xyz = pow(r0.xyz, mGammaPower.xyz); // Expected to be 2.0 for rendering
  // Luma: no need to tonemap here as this isn't used outside of black screens, and anyway it'd just be unclamped in HDR
  o0.w = r0.w;

#if UI_DRAW_TYPE == 2
  ColorGradingLUTTransferFunctionInOutCorrected(o0.rgb, VANILLA_ENCODING_TYPE, GAMMA_CORRECTION_TYPE, true);
  o0.rgb *= LumaSettings.GamePaperWhiteNits / LumaSettings.UIPaperWhiteNits;
  ColorGradingLUTTransferFunctionInOutCorrected(o0.rgb, GAMMA_CORRECTION_TYPE, VANILLA_ENCODING_TYPE, true);
#endif

  o0 = ApplyFP16StoreRoundingCorrection(o0);
}