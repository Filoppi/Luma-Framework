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
				uint BloomMatchVanilla; // 1 = clamp the bloom source like vanilla's 8 bit buffers did
		float Dithering; // 0/1 (SDR only): 8 bit output dithering
		float SRJitterX; float SRJitterY; // This frame's SR sub-pixel jitter in pixels (0 when SR is off), removed from the game's motion vectors
		float VanillaHueRestore; // 0-1 (HDR): restore the vanilla (clipped SDR) hue and chroma on highlights
		float SDRTonemap; // 0/1 (SDR only): soft per channel rolloff to SDR white instead of the game's hard clip
	};
	
	// Define the game specific cbuffer (instance/pass) data here
	struct LumaGameData
	{
		float Dummy; // hlsl doesn't support empty structs
	};
}

#endif // LUMA_GAME_CB_STRUCTS
