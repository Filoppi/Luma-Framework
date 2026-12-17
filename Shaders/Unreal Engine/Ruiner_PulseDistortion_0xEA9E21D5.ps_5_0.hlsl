#include "../Includes/ColorGradingLUT.hlsl"

// Distort and tint the scene based on the distance from a point in world space.
Texture2D<float4> t1 : register(t1);

Texture2D<float4> t0 : register(t0);

SamplerState s1_s : register(s1);

SamplerState s0_s : register(s0);

cbuffer cb2 : register(b2)
{
  float4 cb2[11];
}

cbuffer cb1 : register(b1)
{
  float4 cb1[120];
}

cbuffer cb0 : register(b0)
{
  float4 cb0[10];
}

void main(
  linear noperspective float4 v0 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1;

  r0.xyzw = cb1[37].xyzw * v0.yyyy;
  r0.xyzw = v0.xxxx * cb1[36].xyzw + r0.xyzw;
  r1.xy = cb1[119].zw * v0.xy;
  r1.z = t0.SampleLevel(s0_s, r1.xy, 0.0).x;
  r1.z = max(1.00000005e-18, r1.z);
  r0.xyzw = r1.zzzz * cb1[38].xyzw + r0.xyzw;
  r0.xyzw = cb1[39].xyzw + r0.xyzw;
  r0.xyz = r0.xyz / r0.www;
  r0.xyz = -cb1[58].xyz + r0.xyz;
  r0.xyz = -cb2[3].xyz + r0.xyz;
  r0.x = dot(r0.xyz, r0.xyz);
  r0.x = sqrt(r0.x);
  r0.y = r0.x / cb2[10].z;
  r0.y = max(0.0, r0.y);
  r0.y = log2(r0.y);
  r0.y = cb2[10].x * r0.y;
  r0.y = exp2(r0.y);
  r0.y = min(1.0, r0.y);
  r0.y = 1.0 + -r0.y;
  r0.z = r0.x / cb2[9].w;
  r0.x = 0.0199999996 * r0.x;
  r0.x = log2(r0.x);
  r0.x = 32.0 * r0.x;
  r0.x = exp2(r0.x);
  r0.z = max(0.0, r0.z);
  r0.z = log2(r0.z);
  r0.z = cb2[10].x * r0.z;
  r0.z = exp2(r0.z);
  r0.xz = min(float2(1.0,1.0), r0.xz);
  r0.y = r0.z * r0.y;
  r0.z = max(0.0, cb2[10].w);
  r0.z = log2(r0.z);
  r0.z = 0.899999976 * r0.z;
  r0.z = exp2(r0.z);
  r0.y = r0.y * r0.z;
  r0.x = r0.y * r0.x;
  float2 offset = cb2[1].xy;
#if ENABLE_LUMA
  // Only the UV offset stretches on ultrawide. The pulse radius is in world space.
  const float invAspectRatio = cb1[119].y * cb1[119].z;
  offset.x *= min(1.0, NativeAspectRatio * invAspectRatio);
#endif
  r0.yz = r0.xx * offset + r1.xy;
  r0.yz = max(cb0[9].xy, r0.yz);
  r0.yz = min(cb0[9].zw, r0.yz);
  const float3 color = t1.Sample(s1_s, r0.yz).xyz;
  float3 result = lerp(color, color * cb2[6].xyz, r0.x) + cb2[7].xyz;
#if ENABLE_LUMA // Note: we could just run "GAMUT_MAPPING_TYPE" to deal with this but it wouldn't look as good!
  if (LumaSettings.DisplayMode == 1 && any(result != saturate(result)))
  {
    result = max(result, min(color, 0.0)); // Luma: prevent math from expanding gamut

    const uint displayEncoding = GAMMA_CORRECTION_TYPE == 1 ? LUT_EXTRAPOLATION_TRANSFER_FUNCTION_GAMMA_2_2 : LUT_EXTRAPOLATION_TRANSFER_FUNCTION_SRGB;
    const uint extendedEncoding = GAMMA_CORRECTION_RANGE_TYPE == 1 ? VANILLA_ENCODING_TYPE : displayEncoding;
    const float relativePeak = PeakWhiteNits / GamePaperWhiteNits;
    float3 wideColor = BT709_To_BT2020(ColorGradingLUTTransferFunctionOutCorrected(result, extendedEncoding, displayEncoding));
    wideColor = max(0.0, wideColor);
    wideColor *= relativePeak / max(relativePeak, max3(wideColor));
    result = ColorGradingLUTTransferFunctionInCorrected(BT2020_To_BT709(wideColor), displayEncoding, extendedEncoding);
  }
  else
#endif
    result = max(0.0, result);

  o0.xyz = result;
  o0.w = 1.0;
}