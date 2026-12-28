#ifndef LUMA_GAME_CB_STRUCTS
#define LUMA_GAME_CB_STRUCTS

#ifdef __cplusplus
#include "../../../Source/Core/includes/shader_types.h"
#endif

namespace CB
{
	struct LumaGameSettings
	{
		uint DevBypassFlags;
		float LumaBloom;
		float LumaBloomIntensity;
		float LumaBloomThreshold;
		float SDRTonemap;
		float Dithering;
		float PrismHighlights;
		float PrismShadows;
		float PrismContrast;
		float PrismSaturation;
		float PrismHighlightSaturation;
		float PrismBlowout;
		float PrismFlare;
		float PrismWhiteClip;
		float PrismShadowSoftness;
		float PrismHighlightDefinition;
		float PrismGamutGuard;
	};

	struct LumaGameData
	{
		uint PassType; // 0 = pass-through, 1 = final scene tonemap blit
		float ApplyLumaBloom;
		float2 SRInputScale;
	};
}

#endif
