cbuffer _Globals : register(b0)
{
  float4x4 ScreenToWorldMatrix : packoffset(c0);
  bool bDecompressSceneColor : packoffset(c4);
  float4 SceneShadowsAndDesaturation : packoffset(c5);
  float4 SceneInverseHighLights : packoffset(c6);
  float4 SceneMidTones : packoffset(c7);
  float4 SceneScaledLuminanceWeights : packoffset(c8);
  float4 SceneColorize : packoffset(c9);
  float4 GammaColorScaleAndInverse : packoffset(c10);
  float4 GammaOverlayColor : packoffset(c11);
  float4 RenderTargetExtent : packoffset(c12);
  float LUTWeights[5] : packoffset(c13);
}

#define LUT_SIZE 16.0

void main(
  float2 v0 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1;
  r0.xz = float2(-0.5 / (LUT_SIZE * LUT_SIZE), -0.5 / LUT_SIZE) + v0.xy;
  r1.x = LUT_SIZE * r0.x;
  r0.y = frac(r1.x);
  r0.w = -r0.y * (1.0 / LUT_SIZE) + r0.x;

  // Neutral LUT
  r0.xyz = LUTWeights[0] * r0.yzw;

  r0.xyz = saturate(r0.xyz * ((LUT_SIZE - 1.0) / LUT_SIZE) - SceneShadowsAndDesaturation.xyz); // TODO: unclamp?
  r0.xyz = SceneInverseHighLights.xyz * r0.xyz;
  r0.xyz = max(float3(9.99999994e-009,9.99999994e-009,9.99999994e-009), r0.xyz); // TODO: remove?
  r0.xyz = pow(r0.xyz, SceneMidTones.xyz);
  r0.w = dot(r0.xyz, SceneScaledLuminanceWeights.xyz); // Calc luminance. Note: this is probably BT.601 instead of BT.709 (though it might be scaled by a factor)
  r0.xyz = r0.xyz * SceneShadowsAndDesaturation.w + r0.w;
  r0.xyz = r0.xyz * GammaColorScaleAndInverse.xyz + GammaOverlayColor.xyz;
  r0.xyz = SceneColorize.xyz * r0.xyz;
  r0.xyz = max(float3(9.99999994e-009,9.99999994e-009,9.99999994e-009), r0.xyz);
  r0.w = 9.99999994e-009;
  o0.xyzw = pow(r0.xyzw, 2.2 * GammaColorScaleAndInverse.w);
}