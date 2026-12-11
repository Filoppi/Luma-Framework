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
		uint HighlightsRolloffMode;
		uint BloomType; // 0 = game bloom, 1 = Luma bloom
		uint BloomMatchVanilla; // 1 = clamp the bloom source like vanilla's 8 bit buffers did
		float LumaBloomIntensity;
		float VideoHDRBoost; // 0 = SDR videos (vanilla), 1 = full PumboAutoHDR expansion of the Extras videos
	};
	
	// Define the game specific cbuffer (instance/pass) data here
	struct LumaGameData
	{
		float Dummy; // hlsl doesn't support empty structs
	};
}

#endif // LUMA_GAME_CB_STRUCTS
