// Batman The Telltale Series - render scale helpers for the game's AO chain replacements (AO_*.ps_5_0.hlsl).
// While an upscaler runs below the output size, the chain is drawn in the top left of its (full size) targets, and the texture reads of every pass are
// scaled to that sub-rect. LumaData.GameData.RenderUVScale / RenderUVMax are set per draw by the mod: (1,1) / (1,1) is the vanilla math.
// RENDER_SCALE_PATCH 0 compiles every helper out: the shaders are then the exact vanilla dumps (op list diff against Dump/).

#ifndef RENDER_SCALE_PATCH
#define RENDER_SCALE_PATCH 1
#endif

#if RENDER_SCALE_PATCH
#define RS_SCALE (LumaData.GameData.RenderUVScale)
// A texture UV in the full target's space -> the same spot in the render size sub-rect, clamped to the last texel centre inside it
#define RS_UV(uv) min((uv) * RS_SCALE, LumaData.GameData.RenderUVMax)
// A texture UV that is already in the sub-rect (a pixel index based one): only clamped
#define RS_CL(uv) min((uv), LumaData.GameData.RenderUVMax)
// A 0-1 coordinate that selects a pixel (round / floor of coord * size) -> scaled to the sub-rect
#define RS_SC2(v) ((v) * RS_SCALE)
#define RS_SC4(v) ((v) * RS_SCALE.xyxy)
// The texel size in the v0 (viewport) domain of a pass that draws to the render size sub-rect
#define RS_TEXEL(c) ((c) / RS_SCALE.xyxy)
// A pixel radius at the full size -> the render size one
#define RS_RADIUS(r) ((r) * RS_SCALE.x)
#else
#define RS_SCALE float2(1.0, 1.0)
#define RS_UV(uv) (uv)
#define RS_CL(uv) (uv)
#define RS_SC2(v) (v)
#define RS_SC4(v) (v)
#define RS_TEXEL(c) (c)
#define RS_RADIUS(r) (r)
#endif
