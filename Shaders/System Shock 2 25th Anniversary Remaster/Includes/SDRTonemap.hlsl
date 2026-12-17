#ifndef SS2_SDR_TONEMAP_HLSL
#define SS2_SDR_TONEMAP_HLSL

// SDR Tonemap (SDR only, an option): the original clipped every channel at SDR white; this rolls each channel off smoothly towards it instead,
// identity up to "SS2_SDR_TONEMAP_ANCHOR" (white lands at ~0.93), so anything brighter keeps some detail. Per channel like the original clip, so bright
// colors turn and whiten the same way. As in the Thief: The Dark Project Remastered Luma mod. With it on, the material shaders don't clip in SDR
// (see "ClipLikeVanillaInSDR()") and the ambient occlusion leaves the light above white alone, as in HDR.
// The single home of the activation rule and the constants: included by HDR.hlsl (final composite, videos), DarkMaterial.hlsl (through HDR.hlsl),
// the ambient occlusion apply and the Luma Bloom input. Needs "Common.hlsl" (LumaSettings) included first. Small on purpose: no Prism.
#include "../../Includes/CInfinityRolloff.hlsl"

#define SS2_SDR_TONEMAP_PEAK 1.0 // The rolloff's destination (SDR white)
#define SS2_SDR_TONEMAP_ANCHOR 0.8 // Where the rolloff starts

// SDR display mode with the option on
bool SDRTonemapActive()
{
	return LumaSettings.DisplayMode != 1 && LumaSettings.GameSettings.SDRTonemap > 0.0;
}

// The scene keeps what's brighter than SDR white (HDR, or the SDR Tonemap option, which rolls it off at the end instead of clipping it in every draw)
bool SceneKeepsAboveSDRWhite()
{
	return LumaSettings.DisplayMode == 1 || LumaSettings.GameSettings.SDRTonemap > 0.0;
}

float3 SDRTonemap(float3 linearColor)
{
	return Tonemap::CInfinityRollOff::Apply(linearColor, (float3)SS2_SDR_TONEMAP_PEAK, (float3)SS2_SDR_TONEMAP_ANCHOR, 1.0);
}

#endif // SS2_SDR_TONEMAP_HLSL
