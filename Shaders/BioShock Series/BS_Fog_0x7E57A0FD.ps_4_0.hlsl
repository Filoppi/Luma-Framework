#include "Includes/Fog.hlsl"

cbuffer _Globals : register(b0)
{
  float Canvas_hlsl_PSMain01_1bits : packoffset(c0) = {0};
  float4 fogColor : packoffset(c1);
  float3 fogTransform : packoffset(c2);
  float4x3 screenDataToCamera : packoffset(c3);
  float globalScale : packoffset(c6);
  float sceneDepthAlphaMask : packoffset(c6.y);
  float globalOpacity : packoffset(c6.z);
  float distortionBufferScale : packoffset(c6.w);
  float2 wToZScaleAndBias : packoffset(c7);
  float4 screenTransform[2] : packoffset(c8);
  float4x4 worldViewProj : packoffset(c10);
  float3 localEyePos : packoffset(c14);
  float4 vertexClipPlane : packoffset(c15);
  float ViewX : packoffset(c16);
  float ViewY : packoffset(c16.y);
  float ViewZ : packoffset(c16.z);
  float NormalX : packoffset(c16.w);
  float NormalY : packoffset(c17);
  float NormalZ : packoffset(c17.y);
  float4 globalColor : packoffset(c18);
}

SamplerState s_sceneDepth_s : register(s0);
Texture2D<float4> s_sceneDepth : register(t0);
Texture2D<float4> sceneTexture : register(t1);

float4 GetAdditiveFogByDepth(float depth, float2 depthUV, float4 fogOpacity, float4 fogIntensity)
{
  float4 r0,r1;
  r0.x = depth - wToZScaleAndBias.x;
  r1.z = wToZScaleAndBias.y / r0.x;
  r1.xy = r1.zz * depthUV;
  r1.w = 1;
  r0.x = dot(screenDataToCamera._m00_m10_m20_m30, r1.xyzw);
  r0.y = dot(screenDataToCamera._m01_m11_m21_m31, r1.xyzw);
  r0.z = dot(screenDataToCamera._m02_m12_m22_m32, r1.xyzw);
  r0.x = dot(r0.xyz, r0.xyz);
  r0.x = sqrt(r0.x);
  r0.x = r0.x * fogTransform.x + fogTransform.y;
  r0.x = 1.44269502 * r0.x;
  r0.x = exp2(r0.x);
  r0.x = min(1, r0.x);
  r0.x = -fogColor.w * r0.x + fogColor.w;
  r0.x = fogTransform.z * r0.x;
  r0.x = fogIntensity.w * r0.x;
  r0.y = globalOpacity * fogOpacity.w;
  float4 outColor;
  outColor.w = r0.x * r0.y;
  r0.xyz = fogColor.xyz * fogIntensity.xyz;
  outColor.xyz = globalScale * r0.xyz;
  return outColor;
}

void main(
  float4 v0 : TEXCOORD6,
  float4 fogOpacity : TEXCOORD7,
  float4 fogIntensity : COLOR0,
  out float4 outColor : SV_Target0)
{
  // Luma: Zero intensity means transparent fog. We don't bind the background in this case.
  [branch] if (LumaSettings.GameSettings.FogIntensity == 0.0)
  {
    outColor = 0.0;
    return;
  }

  const float2 depthUV = v0.xy / v0.ww;
  const float depth = s_sceneDepth.Sample(s_sceneDepth_s, depthUV).x;
  float4 additiveFog = GetAdditiveFogByDepth(depth, depthUV, fogOpacity, fogIntensity);

  additiveFog.a = pow(additiveFog.a, 1.0 / LumaSettings.GameSettings.FogIntensity); // Division by 0 goes +INF
  //additiveFog.a *= LumaSettings.GameSettings.FogIntensity; // Doesn't properly work > 1

#if ENABLE_LUMA // LUMA: Fix fog to avoid it raising blacks
  [branch] if (LumaSettings.GameSettings.FogCorrectionIntensity == 0.0)
  {
    outColor = additiveFog;
    return;
  }

  //additiveFog.rgba = max(additiveFog.rgba - (GetAdditiveFogByDepth(0.0, depthUV, fogOpacity, fogIntensity).rgba * (1.0 - pow(depth, 125.0))), 0.0); // Attempted change

  // Pre-blend with the background (straight alpha, as the state was set to) and force the alpha to 1 to fully control the result (we can't fix the fact that it raises blacks without knowing the background color)
  const float3 backgroundColor = sceneTexture.Sample(s_sceneDepth_s, depthUV).rgb; // Added by luma
  float4 sceneWithFog = float4(lerp(backgroundColor.rgb, additiveFog.rgb, additiveFog.a), 1.0);

  // Luma: Correct the fog before writing the pre-blended scene.
  sceneWithFog.rgb = CorrectFog(backgroundColor, sceneWithFog.rgb, additiveFog, depth);

  outColor = sceneWithFog;

#else

  outColor = additiveFog;

#endif
}