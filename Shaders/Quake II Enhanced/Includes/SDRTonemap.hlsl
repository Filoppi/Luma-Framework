#ifndef Q2_SDR_TONEMAP_HLSL
#define Q2_SDR_TONEMAP_HLSL

#include "../../Includes/CInfinityRolloff.hlsl"

#define Q2_SDR_TONEMAP_PEAK 1.0
#define Q2_SDR_TONEMAP_ANCHOR 0.8

bool SDRTonemapActive()
{
	return LumaSettings.DisplayMode != 1 && LumaSettings.GameSettings.SDRTonemap > 0.0;
}

bool SceneKeepsAboveSDRWhite()
{
	return LumaSettings.DisplayMode == 1 || LumaSettings.GameSettings.SDRTonemap > 0.0;
}

float3 SDRTonemap(float3 linearColor)
{
	return Tonemap::CInfinityRollOff::Apply(linearColor, (float3)Q2_SDR_TONEMAP_PEAK, (float3)Q2_SDR_TONEMAP_ANCHOR, 1.0);
}

#endif
