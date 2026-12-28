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
		float AmbientOcclusionActive; // 1 = the apply reads the XeGTAO texture this frame (main.cpp took over the AO chain), 0 = ASSAO
		// The scene referred highlight boosts the shaders apply (Prism maps them to the display), set by main.cpp every frame ("UpdateAppliedHighlightBoosts()"), not saved
		float AppliedLightPoolBoost; // "GetLightmapHDRScale()" boost (HDRLighting * 2)
		float AppliedReflectionBoost; // "ExpandCubeMapReflection()" boost (HDRReflections * 2)
		// The emissive boosts in use: the sliders, the Auto Boost defaults, or 1 (vanilla) with the Asset Highlight Boost off
		float AppliedEmissiveBrightness;
		float AppliedEmissiveHighlights;
		float SDRTonemap; // 0/1 (SDR only): a soft per channel rolloff to SDR white instead of the original's hard clip (see "FinalSceneToHDR()")
		float Dithering; // 0/1 (SDR only): 8 bit output dithering (HDR10 output is always dithered, see "Luma_SS2_DisplayComposition")
		// Prism HDR tone mapper controls (HDR only, see "Includes/Prism.hlsl")
		float PrismHighlights; // highlight_intensity, default 1
		float PrismShadows; // shadow_brightness, neutral 1 (shipped default 0.72, main.cpp)
		float PrismContrast; // contrast, neutral 1 (shipped default 1.075, main.cpp)
		float PrismSaturation; // saturation, default 1
		float PrismHighlightSaturation; // highlight_saturation, default 1
		float PrismBlowout; // blowout, default 0
		float PrismFlare; // 0-1 slider, the shader passes PrismFlare * PrismFlareScale (0.1, HDR.hlsl) as Prism's deep_shadow (flare), default 0
		float PrismWhiteClip; // tone_map_white_clip in paper whites, default 12
		float PrismPrimaries; // 0 = SS2 (authored in the Prism Primary Tool, "Includes/PrismPrimaries.hlsl"), 1 = Prism Default, 2 = High Integration, 3 = Low Integration
		float PrismShadowSoftness; // shadow_softness, default 0.56
		float PrismHighlightDefinition; // highlight_definition, default 1
		float PrismGamutGuard; // 0/1, gamut_expansion_guard, default 1 (0 is faster but can shift very saturated lights)
		float SuperResolutionActive; // 1 = DLSS/FSR anti aliased the scene this frame: the SMAA blend passes the scene through (set per frame by main.cpp)
	};

	// Define the game specific cbuffer (instance/pass) data here
	struct LumaGameData
	{
		float Dummy; // hlsl doesn't support empty structs
	};
}

#endif // LUMA_GAME_CB_STRUCTS
