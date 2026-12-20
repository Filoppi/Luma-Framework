#ifndef SRC_GAME_SETTINGS_HLSL
#define SRC_GAME_SETTINGS_HLSL

// Include this after the global "Settings.hlsl" file

/////////////////////////////////////////
// Template LUMA advanced settings
// (note that the defaults might be mirrored in c++, the shader values will be overridden anyway)
/////////////////////////////////////////

#ifndef ENABLE_LUMA
#define ENABLE_LUMA 1
#endif

// Implies textures were upgraded from UNORM to FLOAT
#ifndef HDR_ENABLED
#define HDR_ENABLED 1
#endif // HDR_ENABLED

// Placement of the temporal resolve, including DLAA at render resolution.
// 0 After tonemapping and motion blur
// 1 Before DoF and bloom
// 2 Before tonemapping and motion blur
#ifndef LUMA_SUPER_RESOLUTION_PLACEMENT
#define LUMA_SUPER_RESOLUTION_PLACEMENT 1
#endif

// How the color grading LUT is extended for HDR (see "ColorGradingLUT_0x########"):
// 0 Blend with the untonemapped color above mid grey
// 1 Continue the LUT above mid grey with the slope of its grey diagonal there
// 2 The source LUTs are the game's ACES followed by some grading: extract the grading by comparing the LUT with that ACES, and re-apply it on the HDR extended ACES.
//   The LUT input range also starts from 0 then, instead of clipping near black.
#ifndef HIGH_QUALITY_LUT
#define HIGH_QUALITY_LUT 2
#endif

#ifndef REDUCE_RAISED_BLACKS
#define REDUCE_RAISED_BLACKS 1
#endif

// Softens the scene highlights before adding bloom, to avoid stepped edges around strong lights
#ifndef ENABLE_HIGHLIGHTS_SOFTENING
#define ENABLE_HIGHLIGHTS_SOFTENING 1
#endif

#ifndef IMPROVE_SDR_TONEMAPPING
#define IMPROVE_SDR_TONEMAPPING 1
#endif

#if IMPROVE_SDR_TONEMAPPING && HDR_ENABLED
static const bool ImproveSDRTonemapping = true;
#else
static const bool ImproveSDRTonemapping = false;
#endif

#if IMPROVE_SDR_TONEMAPPING && HDR_ENABLED
static const bool DoLumaTonemapping = LumaSettings.DisplayMode == 1 || ImproveSDRTonemapping;
#else
static const bool DoLumaTonemapping = false;
#endif

#endif // SRC_GAME_SETTINGS_HLSL