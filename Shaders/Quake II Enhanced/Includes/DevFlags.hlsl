#ifndef Q2_DEV_FLAGS_HLSL
#define Q2_DEV_FLAGS_HLSL

#define Q2_DEBUG_PRISM_INPUT (1u << 0)
#define Q2_BYPASS_SMAA_HDR (1u << 1)
#define Q2_BYPASS_HDR10_DITHERING (1u << 2)

bool IsBypassed(uint flag)
{
#if DEVELOPMENT
	return (LumaSettings.GameSettings.DevBypassFlags & flag) != 0;
#else
	return false;
#endif
}

#endif
