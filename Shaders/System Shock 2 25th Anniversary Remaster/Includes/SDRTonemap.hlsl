#ifndef SS2_SDR_TONEMAP_HLSL
#define SS2_SDR_TONEMAP_HLSL

// Optional per-channel C-infinity rolloff for SDR mode (avoids hard clipping above SDR white).
#include "../../Includes/CInfinityRolloff.hlsl"

#define SS2_SDR_TONEMAP_PEAK 1.0
#define SS2_SDR_TONEMAP_ANCHOR 0.8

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
	return Tonemap::CInfinityRollOff::Apply(linearColor, (float3)SS2_SDR_TONEMAP_PEAK, (float3)SS2_SDR_TONEMAP_ANCHOR, 1.0);
}

#endif // SS2_SDR_TONEMAP_HLSL
