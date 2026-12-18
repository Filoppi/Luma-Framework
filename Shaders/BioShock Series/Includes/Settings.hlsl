#ifndef SRC_GAME_SETTINGS_HLSL
#define SRC_GAME_SETTINGS_HLSL

// Include this after the global "Settings.hlsl" file

/////////////////////////////////////////
// BioShock Series LUMA advanced settings
// (note that the defaults might be mirrored in c++, the shader values will be overridden anyway)
/////////////////////////////////////////

#if !defined(ENABLE_LUMA)
#define ENABLE_LUMA 1
#endif

#if !defined(ALLOW_FXAA)
#define ALLOW_FXAA 1
#endif

#if XE_GTAO_QUALITY == 0
// Force no VBAO for faster performance
#undef VISIBILITY_BITMASK
#define VISIBILITY_BITMASK 0
#elif !defined(VISIBILITY_BITMASK)
#define VISIBILITY_BITMASK 1
#endif
// Luma: The remasters and Infinite use different world units. Scale thickness with the AO search radius.
#define XE_GTAO_VBAO_THICKNESS(radius) ((radius) * 0.2)

#ifndef ENABLE_IMPROVED_BLOOM
#define ENABLE_IMPROVED_BLOOM 1
#endif

#ifndef FIX_BLOOM_BLUR
#define FIX_BLOOM_BLUR 1
#endif

#ifndef TONEMAP_TYPE
#define TONEMAP_TYPE 1
#endif

#ifndef ENABLE_HDR_BOOST
#define ENABLE_HDR_BOOST 1
#endif

#ifndef ENABLE_COLOR_GRADING
#define ENABLE_COLOR_GRADING 1
#endif

#ifndef DISABLE_BLACK_BARS
#define DISABLE_BLACK_BARS 0
#endif

// BioShock 2
#ifndef LUT_SAMPLING_ERROR_EMULATION_MODE
#define LUT_SAMPLING_ERROR_EMULATION_MODE 1
#endif

// BioShock 2
// it's better to keep this disabled by default, given that in the game's calibration menu, the image would end up telling that it's calibrated at a gamma of ~1 (two steps down from the default of 1.2)
#ifndef DEFAULT_GAMMA_RAMP_EMULATION_MODE
#define DEFAULT_GAMMA_RAMP_EMULATION_MODE 0
#endif

// Enable this if we unconditionally upgraded all texture formats to R16G16B16A16_FLOAT, which can break UNORM vs UNORM_SRGB views in case they are toggled between passes. This manually emulates them.
// Theoretically this should be a runtime setting as there would be a mismatch if we disable texture upgrades temporarily (in development) as we keep the upgraded shaders, but it's not worth handling!
// Note: turned off as we disabled upgrading R8G8B8A8_TYPELESS textures, which was exclusively used in textures that get SRGB views swapped, which luckily don't need HDR/FLOAT upgrades!
#ifndef BIOSHOCK_INFINITE_UPGRADE_ALL_TEXTURE_FORMATS
#define BIOSHOCK_INFINITE_UPGRADE_ALL_TEXTURE_FORMATS 0
#endif

#endif // SRC_GAME_SETTINGS_HLSL