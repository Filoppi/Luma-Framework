#ifndef SRC_GAME_SETTINGS_HLSL
#define SRC_GAME_SETTINGS_HLSL

// Include this after the global "Settings.hlsl" file

// No game specific advanced settings. The mod's defines: "TONEMAP_TYPE" (declared in main.cpp, 0 = vanilla, 1 = Luma HDR), "SS2_HDR10_OUTPUT" (set by main.cpp on
// the display composition, see Luma_SS2_DisplayComposition.hlsl), "ENABLE_SS2_MOTION_VECTORS" (Includes/SS2MotionVectors.hlsl, default 1) and the global
// "UI_DRAW_TYPE" (the HDR scene scale in HDR.hlsl follows it).

#endif // SRC_GAME_SETTINGS_HLSL