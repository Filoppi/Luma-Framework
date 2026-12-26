// TAA pass replacement (stage 1: DLSS) + camera motion vectors.
//
// The engine's TAA never jitters and never produces motion vectors, so this shader
// supplies everything the super resolution implementation needs:
//   o0 = scene colour passthrough (DLSS overwrites it right after this draw)
//   o1 = motion vectors in pixels (xy), replacing the engine TAA history colour
//        (nothing reads it any more: the TAA pass is fully taken over)
//   o2 = depth normalised to [0,1] with 1 = near (-> SettingsData.inverted_depth)
//
// Motion vectors are camera-only: world position is rebuilt from the engine's linear
// depth with the current camera basis and reprojected with the previous frame's basis.
// Animated characters still have no velocity of their own, so they will smear.

// Mirror of CB::LumaGameData from Shaders/Digimon Story Time Stranger/Includes/GameCBuffers.hlsl.
// Duplicated on purpose: the packaged mod mounts its shaders as "Luma/<Game>/", so a
// relative include back into the source tree would not resolve at runtime.
namespace CB
{
    struct LumaGameData
    {
        float4 PrevCamRight;
        float4 PrevCamUp;
        float4 PrevCamFront;
        float4 PrevCamPos;
        float2 OutputSize;
        float  PrevCamValid;
        float  Pad0;
        float2 JitterPx;   // geometry jitter, render pixels, +x right / +y up (DLSS convention)
        float2 MvSize;     // render (input) size, DLSS motion vectors are in these pixels
    };
}

// Luma per pass data. Only the tail (GameData) is used, the header has to match the
// layout declared in Shaders/Includes/Common.hlsl exactly.
cbuffer LumaData : register(LUMA_DATA_CB_INDEX)
{
    struct
    {
        uint   CustomData1;
        uint   CustomData2;
        float  CustomData3;
        float  CustomData4;

        float2 RenderResolutionScale;
        float2 PreviousRenderResolutionScale;

        uint   RenderScaleActive;

        CB::LumaGameData GameData;
    } LumaData : packoffset(c0);
};

// The engine's own $Params cbuffer, laid out as measured on the running game:
//   c0 DiffuseColor / c1 camera position / c2 right + tanX / c3 up + tanY
//   c4 front / c5 projection jitter
cbuffer EngineParams : register(b0)
{
    float4 DiffuseColor;
    float4 CameraPosition;
    float4 CameraRight;
    float4 CameraUp;
    float4 CameraFront;
    float4 CameraProjJitter;
};

Texture2D<float4> tColor : register(t0);
Texture2D<float>  tDepth : register(t1);
// Previous frame's camera, copied from the engine's own b0 on the GPU by the addon.
// Element 0 is DiffuseColor, 1 camera position, 2 right + tanX, 3 up + tanY, 4 front.
Buffer<float4>    tPrevCam : register(t2);

SamplerState sColor : register(s0);
SamplerState sDepth : register(s1);

// Engine depth is view space linear (measured ~1.95 .. 1063 world units).
// Any monotonic mapping with 1 = near is valid for DLSS.
static const float DEPTH_NEAR = 0.5;

struct PSIn
{
    float2 uv  : TEXCOORD0;
    float2 ray : TEXCOORD1;
    float4 v1  : TEXCOORD2;
    float4 v2  : TEXCOORD3;
};

struct PSOut
{
    float4 o0 : SV_Target0;
    float4 o1 : SV_Target1;
    float  o2 : SV_Target2;
};

float2 ProjectToUv(float3 world, float4 cam_right, float4 cam_up, float4 cam_front, float4 cam_pos)
{
    const float3 v = world - cam_pos.xyz;
    const float z = dot(v, cam_front.xyz);
    if (z <= 1e-4)
        return float2(-1.0, -1.0); // Behind the previous camera

    const float x = dot(v, cam_right.xyz);
    const float y = dot(v, cam_up.xyz);
    const float2 ndc = float2(x / (z * cam_right.w), y / (z * cam_up.w));
    return ndc * float2(0.5, -0.5) + 0.5;
}

PSOut main(PSIn i)
{
    PSOut o;
    o.o0 = tColor.SampleLevel(sColor, i.uv, 0);

    const float linear_z = tDepth.SampleLevel(sDepth, i.uv, 0);
    o.o2 = saturate(DEPTH_NEAR / max(linear_z, 1e-4));

    float2 mv_pixels = 0.0;
    // Pad0 = the GPU side history buffer holds a previous frame (preferred: it needs no
    // CPU readback). PrevCamValid is the older constant buffer path, kept as a fallback.
    const bool has_buffer_history = LumaData.GameData.Pad0 > 0.5;
    const bool has_cb_history = LumaData.GameData.PrevCamValid > 0.5;
    if (has_buffer_history || has_cb_history)
    {
        float4 prev_right, prev_up, prev_front, prev_pos;
        if (has_buffer_history)
        {
            prev_pos   = tPrevCam[1];
            prev_right = tPrevCam[2];
            prev_up    = tPrevCam[3];
            prev_front = tPrevCam[4];
        }
        else
        {
            prev_pos   = LumaData.GameData.PrevCamPos;
            prev_right = LumaData.GameData.PrevCamRight;
            prev_up    = LumaData.GameData.PrevCamUp;
            prev_front = LumaData.GameData.PrevCamFront;
        }

        // Rebuild the world position exactly like the engine's own TAA shader does.
        const float2 p = i.ray * float2(CameraRight.w, CameraUp.w);
        const float3 dir = CameraFront.xyz + p.x * CameraRight.xyz + p.y * CameraUp.xyz;
        const float3 world = CameraPosition.xyz + dir * linear_z;

        const float2 uv_prev = ProjectToUv(world, prev_right, prev_up, prev_front, prev_pos);
        if (uv_prev.x >= 0.0 || uv_prev.y >= 0.0)
        {
            // Pixels, prev - curr in screen space (+x right, +y down -> positive when moving towards top-left;
            // matches DLSS/FSR backward motion vector convention: prev_px = curr_px + mv * InMVScale).
            mv_pixels = (uv_prev - i.uv) * LumaData.GameData.MvSize;
            // Both the depth this world position was rebuilt from and the previous frame's
            // camera produce the sub-pixel jitter as if it were camera motion (a static camera
            // with jitter J yields mv == J), so DLSS would compensate the jitter twice and
            // smear every edge. Take it back out; DLSS gets it through InJitterOffset instead.
            mv_pixels -= LumaData.GameData.JitterPx;
        }
    }

    o.o1 = float4(mv_pixels, 0.0, 1.0);
    return o;
}
