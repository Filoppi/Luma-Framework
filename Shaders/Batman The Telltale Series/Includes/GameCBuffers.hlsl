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
		float HighlightsRolloffStrength;
		float VanillaHueRestore; // 0-1 (HDR): restore the vanilla (clipped SDR) hue and chroma on highlights
		float SDRTonemap; // 0/1 (SDR only): soft per channel rolloff to SDR white instead of the game's hard clip
		float FXHighlightBoost; // 1-8 (HDR): peak (paper whites) the brightest particle/FX texels (fire, sparks, glows) are expanded to by the FX recipe, 1 = vanilla
		float BloomHDRRange; // 0-1 (HDR): 0 = vanilla bloom source range (clamped like its 8 bit buffers), 1 = uncapped, between = soft shoulder
		float Dithering; // 0/1 (SDR only): 8 bit output dithering
		float BloomStrength; // 0-2, 1 = vanilla bloom intensity
		uint BloomWideBlur; // 0/1: wider 9 tap gaussian bloom blur instead of the game's 5 tap one
		uint HighlightsRolloffMode; // 0 = max channel (keeps hue), 1 = per channel (vanilla-like whitening, default)
		float SkyHighlightBoost; // 1-8 (HDR): peak (paper whites) the brightest sky texels (the moon) are expanded to by the sky backdrop shader, 1 = vanilla
		float EmissiveBoost; // 1-4 (HDR): brightness multiplier for glowing materials (the game's per material bloom glow mask), 1 = vanilla
	};
	
	// Define the game specific cbuffer (instance/pass) data here
	struct LumaGameData
	{
		float SkyExpand; // 1 = this sky backdrop draw is part of the scene (before the bloom prefilter), 0 = after it (menu backdrops in the UI phase)
		float2 RenderUVScale; // Render scale, game AO chain draws only: texture UV scale to the render size sub-rect of the full size targets, (1,1) = vanilla (see "RenderScaleAO.hlsl")
		float RenderUVPadding; // Keeps RenderUVMax on its own 16 byte row, the same in HLSL and c++
		float2 RenderUVMax; // Max UV inside the render size sub-rect of the pass's source texture (last texel centre), (1,1) = vanilla
	};
}

#endif // LUMA_GAME_CB_STRUCTS
