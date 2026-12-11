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
		uint BloomMatchVanilla; // 1 = clamp the bloom source like vanilla's 8 bit buffers did
		// Render size / output size (1 when render scale is off)
		float RenderScaleX;
		float RenderScaleY;
		// Max UV of the render rect: (render size - 0.5) / output size (1 when off)
		float RenderUVMaxX;
		float RenderUVMaxY;
		float SDRTonemap; // 0/1 (SDR only): soft per channel rolloff to SDR white instead of the original's hard clip
		float Dithering; // 0/1 (SDR only): 8 bit output dithering
	};
	
	// Define the game specific cbuffer (instance/pass) data here
	struct LumaGameData
	{
		float Dummy; // hlsl doesn't support empty structs
	};
}

#endif // LUMA_GAME_CB_STRUCTS
