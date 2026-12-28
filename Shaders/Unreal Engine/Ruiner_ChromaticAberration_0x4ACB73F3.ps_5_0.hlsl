#include "../Includes/ColorGradingLUT.hlsl"

// Radial blur with chromatic aberration.
#define cmp
#define asfloatbits(value) asfloat((asuint(value) * 3u) * 0xaaaaaaabu)

Texture2D<float4> t0 : register(t0);

SamplerState s0_s : register(s0);

cbuffer cb1 : register(b1)
{
  float4 cb1[11];
}

cbuffer cb0 : register(b0)
{
  float4 cb0[120];
}

void main(
  linear noperspective float4 v0 : SV_Position0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2,r3,r4;

  r0.x = max(0.0, cb1[7].y);
  r0.x = log2(r0.x);
  r0.x = 0.45449999 * r0.x;
  r0.x = exp2(r0.x);
  r0.yz = float2(-2.0,-1.10000002) + cb1[7].zw;
  r0.xy = r0.xx * r0.yz + float2(2.0,1.10000002);
  r0.zw = v0.xy * cb0[119].zw + float2(-0.5,-0.5);
  r1.xy = cb1[1].xy * r0.zw;
#if ENABLE_LUMA
  // Keep the 16:9 mask width on ultrawide. The radial sample offsets already scale with distance from the center.
  const float aspectRatio = cb0[119].x * cb0[119].w;
  r1.x *= max(1.0, aspectRatio / NativeAspectRatio);
#endif
  r1.x = dot(r1.xy, r1.xy);
  r1.x = sqrt(r1.x);
  r1.x = r1.x + -r0.x;
  r0.x = r0.y + -r0.x;
  r0.x = saturate(r1.x / r0.x);
  r0.y = r0.x * r0.x;
  r0.x = -r0.x * 2.0 + 3.0;
  r0.x = r0.y * r0.x;
  r0.x = min(1.0, r0.x);
  r0.y = -1.0 + cb1[10].x;
  r1.xyzw = float4(0.0,0.0,0.0,0.0);
  [loop] while (true) {
    r2.x = asint(r1.w);
    r2.y = asfloat(cmp(r2.x >= cb1[10].x) ? ~0u : 0u);
    if (asuint(r2.y) != 0) break;
    r2.x = r2.x / r0.y;
    r3.xyzw = cb1[4].yyww * r2.xxxx + cb1[4].yyzz;
    r2.x = cb1[5].y * r2.x + cb1[5].x;
    r3.xyzw = r0.zwzw * r3.xyzw + float4(0.5,0.5,0.5,0.5);
    r4.xyzw = v0.xyxy * cb0[119].zwzw + -r3.xyzw;
    r3.xyzw = r0.xxxx * r4.xyzw + r3.xyzw;
    r2.xy = r0.zw * r2.xx + float2(0.5,0.5);
    r2.zw = v0.xy * cb0[119].zw + -r2.xy;
    r2.xy = r0.xx * r2.zw + r2.xy;
    r2.z = t0.Sample(s0_s, r3.xy).x;
    r1.x = r2.z + r1.x;
    r2.z = t0.Sample(s0_s, r3.zw).y;
    r1.y = r2.z + r1.y;
    r2.x = t0.Sample(s0_s, r2.xy).z;
    r1.z = r2.x + r1.z;
    r1.w = asfloatbits(asint(r1.w) + 1);
  }
  const float3 color = r1.xyz / cb1[10].xxx;
  float3 result = color + cb1[6].xyz;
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