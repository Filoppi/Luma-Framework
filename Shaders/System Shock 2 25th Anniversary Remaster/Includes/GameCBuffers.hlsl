#ifndef LUMA_GAME_CB_STRUCTS
#define LUMA_GAME_CB_STRUCTS

#ifdef __cplusplus
// This include is needed to allow reading shader types from c++.
#include "../../../Source/Core/includes/shader_types.h"
#endif

// Mirrors c++ name spaces.
namespace CB
{
	// Define the game specific cbuffer settings here. They don't need 4 bytes alignment.
	struct LumaGameSettings
	{
		uint DevBypassFlags; // Development A/B only, see "SS2_BYPASS_*" in DevFlags.hlsl (0 in release builds)
		float VideoAutoHDR; // 0 = off, 0-1 = PumboAutoHDR peak from 80 nits to the peak white
		float LumaBloom; // 0 = the game's bloom, 1 = Luma Bloom (replaces it)
		float LumaBloomIntensity; // Luma Bloom amount, added in linear
		float LumaBloomThreshold; // Luma Bloom soft threshold, linear (1 = SDR white)
		float VideoDeband; // 0 = off, 0-1 = video deband threshold 0-2 8 bit codes
		float VideoBicubicChroma; // 0 = bilinear (vanilla), 1 = bicubic video chroma upscaling
		float HueCorrection; // 0-1: restore the hue vanilla showed (it clipped per channel) on colors above the SDR range
		float ChrominanceCorrection; // 0-1: same, for the saturation
		float AmbientOcclusionActive; // 1 = the apply reads the XeGTAO texture this frame (main.cpp took over the AO chain), 0 = ASSAO
		// The highlight boosts the shaders apply: the sliders above are what they do on the display they were tuned on (1060 nits peak, 203 nits paper white),
		// main.cpp carries them over to the user's peak and paper white every frame ("UpdateAppliedHighlightBoosts()"), not saved
		float AppliedLightPoolBoost; // "GetLightmapHDRScale()" boost (HDRLighting * 2 at the reference display, only ever lower)
		float AppliedReflectionBoost; // "ExpandCubeMapReflection()" boost (HDRReflections * 2 at the reference display)
		float AppliedEmissiveExcessCurve; // "RemapEmissiveExcess()" curve for the emissives' brightness above paper white (0 = as the sliders set it, the reference display)
		// The emissive boosts in use: the sliders, the Auto Boost defaults, or 1 (vanilla) with the Asset Highlight Boost off. Set by main.cpp like the above
		float AppliedEmissiveBrightness;
		float AppliedEmissiveHighlights;
		float SDRTonemap; // 0/1 (SDR only): a soft per channel rolloff to SDR white instead of the original's hard clip (see "FinalSceneToHDR()")
		float Dithering; // 0/1 (SDR only): 8 bit output dithering (HDR10 output is always dithered, see "Luma_SS2_DisplayComposition")
		float ShoulderStrength; // 0.5-3: strength of the C-infinity max channel rolloff toward the display peak (HDR), default 1
		float SuperResolutionActive; // 1 = DLSS/FSR anti aliased the scene this frame: the SMAA blend passes the scene through (set per frame by main.cpp)
	};

	// Define the game specific cbuffer (instance/pass) data here
	struct LumaGameData
	{
		float Dummy; // hlsl doesn't support empty structs
	};
}

#endif // LUMA_GAME_CB_STRUCTS
