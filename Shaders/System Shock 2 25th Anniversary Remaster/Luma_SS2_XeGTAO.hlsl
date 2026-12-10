// XeGTAO (https://github.com/GameTechDev/XeGTAO, Intel, MIT) for System Shock 2: 25th Anniversary Remaster, replacing the game's Intel ASSAO. Pattern: Luma_BL_XeGTAO.hlsl (Borderlands GOTY Enhanced).
// - The game's ASSAO runs at half resolution per interleave layer: prepare depths + normals 0x925ED8E7 -> depth mips 0x45375040 -> generate
//   0xB500D766 (x4) -> smart blur 0xAD6F8CF2 (x4) -> apply 0xDC1397E9. main.cpp skips all but the first and runs this chain (prefilter ->
//   main pass -> denoise x2) at full resolution right before the apply, which then reads the final AO at t1.
// - It reads the game's ASSAO_Params (bound by main.cpp at b1, the PS slot of the first pass): ASSAO's own uv -> view mapping
//   (viewPos.xy = (uv * NDCToViewMul + NDCToViewAdd) * viewZ, the convention XeGTAO shares: same author) and EffectRadius, so FOV and
//   resolution changes follow.
// - Depth: the game's full-res depth (0x925ED8E7 t0), linearized as ASSAO does: viewZ = DepthUnpackConsts.x / (DepthUnpackConsts.y - depth).
// - Normals: the game's own full-res view space normals (0x925ED8E7 u4, R8G8B8A8_SNORM). That pass stores the normalized view space normal
//   xyz as is, in [-1, 1] (the SNORM format does the unpack: the generate pass uses them in dot products as loaded, and
//   NormalsUnpackMul/Add only matter for its UNORM variant). They face the camera (z < 0, the pass biases z by -0.0005), XeGTAO's convention.
// - Noise: frozen at 0 (the game has no TAA: a frame index would make the pattern boil), and both denoise passes run.

// --- Game constant buffers (bound by main.cpp at the dispatches) ---

cbuffer ASSAO_Params : register(b1) // Intel ASSAO's ASSAOConstants, the part we use (offsets from the game's dump)
{
   float2 ViewportPixelSize;               // Offset:   0  (1 / the full res depth size)
   float2 HalfViewportPixelSize;           // Offset:   8
   float2 DepthUnpackConsts;               // Offset:  16  (viewZ = x / (y - deviceDepth))
   float2 CameraTanHalfFOV;                // Offset:  24
   float2 NDCToViewMul;                    // Offset:  32
   float2 NDCToViewAdd;                    // Offset:  40
   int2 PerPassFullResCoordOffset;         // Offset:  48
   float2 PerPassFullResUVOffset;          // Offset:  56
   float2 Viewport2xPixelSize;             // Offset:  64
   float2 Viewport2xPixelSize_x_025;       // Offset:  72
   float EffectRadius;                     // Offset:  80  (view space units)
}

// --- Luma runtime knobs (main.cpp) ---
cbuffer LumaGTAO : register(b11)
{
   float FinalValuePowerRT; // darkness dial (1 = the raw XeGTAO visibility)
   float3 UnusedRT;        // Unused (main.cpp uploads 0): kept so the buffer keeps its size
   float4 PaddingRT;
}

// clang-format off
#include "Includes/Common.hlsl" // Game-local, before any shared include (see Includes/Common.hlsl)
// clang-format on

// Not used by this mod (main.cpp never sets them): the shared "XeGTAO.hlsl" reads them, so they're constants
#define RadiusOverrideRT 0.0
#define DebugViewRT 0.0
#define NoiseIndexRT 0.0

// The search radius is the game's ASSAO one in view space units (the main pass scales it by XeGTAO's RADIUS_MULTIPLIER, see below)
#define XE_GTAO_EFFECT_RADIUS(viewspaceZ) EffectRadius

#define VIEWPORT_PIXEL_SIZE ViewportPixelSize

// ASSAO's NDC to view pair, on the raw uv: viewPos.xy = (uv * NDCToViewMul + NDCToViewAdd) * viewZ
#define NDC_TO_VIEW_MUL NDCToViewMul
#define NDC_TO_VIEW_ADD NDCToViewAdd

// ASSAO's linearization of the game's depth (the value is not reversed: far is 1 and gives the farthest z, ~2800 units)
float XeGTAO_ScreenSpaceToViewSpaceDepth(const float screenDepth)
{
   return max(0.0, DepthUnpackConsts.x / (DepthUnpackConsts.y - screenDepth));
}

#define XE_GTAO_ADJUST_VISIBILITY(visibility, viewspaceZ) visibility = max(0.03, visibility); // disallow total occlusion (which wouldn't make any sense anyhow since pixel is visible)
#define XE_GTAO_FINAL_OUTPUT_TYPE                         unorm float // the full res R8_UNORM AO the apply shader reads
#define XE_GTAO_ENCODE_FINAL(v)                           (v)

Texture2D tex1 : register(t1);

float3 XeGTAO_LoadViewspaceNormal(uint2 pixCoord)
{
   // tex1 = the game's normals (R8G8B8A8_SNORM): view space xyz in [-1, 1] as loaded, facing the camera (see the header)
   return normalize(tex1.Load(int3(pixCoord, 0)).xyz);
}

// The main pass: XeGTAO's radius multiplier compensates its falloff, so the radius it reaches matches ASSAO's (Intel's default 1.457).
// No TAA to average its noise, so Luma's "High" preset (10 slices x 3 steps).
#define XE_GTAO_MAIN_PASS_EFFECT_RADIUS(viewspaceZ) (EffectRadius * RADIUS_MULTIPLIER)
#define XE_GTAO_QUALITY 2
#include "../Includes/XeGTAO.hlsl"
