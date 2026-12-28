#ifndef LUMA_COMBINELUTWHITEBALANCE_HLSL
#define LUMA_COMBINELUTWHITEBALANCE_HLSL
// Modified from Unreal Engine source code. Copyright Epic Games, Inc. All Rights Reserved.
// Licensed under the Unreal Engine EULA, not under the Luma license: see "Shaders/Unreal Engine/Unreal Engine EULA.md".
float2 PlanckianLocusChromaticity( float Temp )
{
  float u = ( 0.860117757f + 1.54118254e-4f * Temp + 1.28641212e-7f * Temp*Temp ) / ( 1.0f + 8.42420235e-4f * Temp + 7.08145163e-7f * Temp*Temp );
  float v = ( 0.317398726f + 4.22806245e-5f * Temp + 4.20481691e-8f * Temp*Temp ) / ( 1.0f - 2.89741816e-5f * Temp + 1.61456053e-7f * Temp*Temp );

  float x = 3*u / ( 2*u - 8*v + 4 );
  float y = 2*v / ( 2*u - 8*v + 4 );

  return float2(x,y);
}

float2 D_IlluminantChromaticity( float Temp )
{
  // Correct for revision of Plank's law
  // This makes 6500 == D65
  Temp *= 1.4388 / 1.438;

  float x =  Temp <= 7000 ?
        0.244063 + ( 0.09911e3 + ( 2.9678e6 - 4.6070e9 / Temp ) / Temp ) / Temp :
        0.237040 + ( 0.24748e3 + ( 1.9018e6 - 2.0064e9 / Temp ) / Temp ) / Temp;
  
  float y = -3 * x*x + 2.87 * x - 0.275;

  return float2(x,y);
}

float2 PlanckianIsothermal( float Temp, float Tint )
{
  float u = ( 0.860117757f + 1.54118254e-4f * Temp + 1.28641212e-7f * Temp*Temp ) / ( 1.0f + 8.42420235e-4f * Temp + 7.08145163e-7f * Temp*Temp );
  float v = ( 0.317398726f + 4.22806245e-5f * Temp + 4.20481691e-8f * Temp*Temp ) / ( 1.0f - 2.89741816e-5f * Temp + 1.61456053e-7f * Temp*Temp );

  float ud = ( -1.13758118e9f - 1.91615621e6f * Temp - 1.53177f * Temp*Temp ) / Square( 1.41213984e6f + 1189.62f * Temp + Temp*Temp );
  float vd = (  1.97471536e9f - 705674.0f * Temp - 308.607f * Temp*Temp ) / Square( 6.19363586e6f - 179.456f * Temp + Temp*Temp );

#if LUMA_UE_VERSION >= 501 || GAME_GTA_TRILOGY
  float2 uvd = normalize(float2(ud, vd));
#else
  // Preserve the authored tint response before the 5.1 tangent correction.
  float2 uvd = normalize(float2(u, v));
#endif

  // Correlated color temperature is meaningful within +/- 0.05
#if LUMA_UE_VERSION >= 501 || GAME_GTA_TRILOGY
  u += uvd.y * Tint * 0.05;
  v -= uvd.x * Tint * 0.05;
#else
  u -= uvd.y * Tint * 0.05;
  v += uvd.x * Tint * 0.05;
#endif

  float x = 3*u / ( 2*u - 8*v + 4 );
  float y = 2*v / ( 2*u - 8*v + 4 );

  return float2(x,y);
}

float3 xyY_2_XYZ( float3 xyY )
{
  float3 XYZ;
  XYZ[0] = xyY[0] * xyY[2] / max( xyY[1], 1e-10);
  XYZ[1] = xyY[2];  
  XYZ[2] = (1.0 - xyY[0] - xyY[1]) * xyY[2] / max( xyY[1], 1e-10);

  return XYZ;
}

float3x3 ChromaticAdaptation( float2 src_xy, float2 dst_xy )
{
  // Von Kries chromatic adaptation 

  // Bradford
  const float3x3 ConeResponse =
  {
     0.8951,  0.2664, -0.1614,
    -0.7502,  1.7135,  0.0367,
     0.0389, -0.0685,  1.0296,
  };
  const float3x3 InvConeResponse =
  {
     0.9869929, -0.1470543,  0.1599627,
     0.4323053,  0.5183603,  0.0492912,
    -0.0085287,  0.0400428,  0.9684867,
  };

  float3 src_XYZ = xyY_2_XYZ( float3( src_xy, 1 ) );
  float3 dst_XYZ = xyY_2_XYZ( float3( dst_xy, 1 ) );

  float3 src_coneResp = mul( ConeResponse, src_XYZ );
  float3 dst_coneResp = mul( ConeResponse, dst_XYZ );

  float3x3 VonKriesMat =
  {
    { dst_coneResp[0] / src_coneResp[0], 0.0, 0.0 },
    { 0.0, dst_coneResp[1] / src_coneResp[1], 0.0 },
    { 0.0, 0.0, dst_coneResp[2] / src_coneResp[2] }
  };

  return mul( InvConeResponse, mul( VonKriesMat, ConeResponse ) );
}

float3 WhiteBalance(float3 color)
{
#if SKIP_TEMPERATURE
  // Stock UE 4.27 selects this at 6500 K and zero tint, when white balance is effectively a no-op.
  return color;
#endif
  float2 planckian = PlanckianLocusChromaticity(WhiteTemp);
  float2 source = WhiteTemp < 4000 ? planckian : D_IlluminantChromaticity(WhiteTemp);
  source += PlanckianIsothermal(WhiteTemp, WhiteTint) - planckian;
  float2 destination = float2(0.31270, 0.32900);
#if LUMA_UE_VERSION >= 427
  if (bIsTemperatureWhiteBalance == 0)
  {
    float2 swap = source;
    source = destination;
    destination = swap;
  }
#endif
  float3x3 adaptation = ChromaticAdaptation(source, destination);
  return mul(mul(WorkingFromXYZ(), mul(adaptation, WorkingToXYZ())), color);
}

#endif
