// Specify a define with the name of the game here (GAME_*).
// This is optional but can be used to hardcode custom (per game) behaviours in the core library,
// or other reasons. We can't automate it through the project define system (based on the project name) because
// we need these defines to be upper case and space free.
#define GAME_BATMAN_THE_TELLTALE_SERIES 1

//// Define all the global "core" defines before including its files: ////

// Enable support for Geometry Shaders (GS), rather rare.
#define GEOMETRY_SHADER_SUPPORT 0

// Enable to stop "You can now attach the debugger" popup.
#define DISABLE_AUTO_DEBUGGER 0

// DLSS/FSR/XeSS are toggled via the "Luma Properties" page in the project properties (UseLumaNGX/UseLumaFSR/UseLumaXeSS/UseLumaFSR4).

// Gives "OnDrawOrDispatch()" the original draw in all builds (by default only DEVELOPMENT ones get it): the HDR10 output redirects the game's swapchain draws through it
#define ENABLE_POST_DRAW_DISPATCH_CALLBACK 1
// XeSS (outside of Intel GPUs) can go through a DX11->DX12 interop device, which Core has to ignore
#define CHECK_GRAPHICS_API_COMPATIBILITY 1
// AMD RCAS sharpening
#define ENABLE_RCAS 1
// Lifts the game's 4.0 per-material light clamp in the pixel shader bytecode as they are created (see "light_cap_patch.h")
#define LUMA_PATCH_BYTECODE_SYNC 1

#include "..\..\Core\core.hpp"
#include "constant_capture.h"
#include "motion_vectors.h"
#include "perf_timers.h"
#include "texture_filtering.h"
#include "light_cap_patch.h"
#include "emissive_auto.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <memory>
#include <optional>
#include <mutex>
#include <unordered_map>
#include <vector>

// Render scale: one render size buffer stretched to full size after the upscaler (see "StretchRenderScaleBuffers()"): the original, its output view, and a cached same size copy
// (SRV-bindable) the stretch reads while it writes the original.
struct RenderScaleStretchBuffer
{
   ComPtr<ID3D11Resource> source;
   ComPtr<ID3D11RenderTargetView> rtv; // Colour buffers
   ComPtr<ID3D11DepthStencilView> dsv; // The scene depth
   ComPtr<ID3D11Texture2D> temp;
   ComPtr<ID3D11ShaderResourceView> temp_srv;
   D3D11_TEXTURE2D_DESC temp_source_desc = {};
   DXGI_FORMAT temp_srv_format = DXGI_FORMAT_UNKNOWN;
   bool skip_logged = false;
};

// Constant row patch buffers (owned by GameDeviceData so they are released before device teardown)
struct RowPatchBuffers
{
   ComPtr<ID3D11Buffer> copy;
   UINT copy_bytes = 0;
   ComPtr<ID3D11Buffer> inv_size;
   UINT width = 0, height = 0;
};

struct BatmanTheTelltaleSeriesGameDeviceData final : public GameDeviceData
{
   // The mod's sampler variants (anisotropic filtering, render scale mip bias, see "texture_filtering.h"); released with the device data
   BatmanTexFilter::Cache tex_filter;

   // Guards the lazily created textures (never held across draws)
   std::mutex resources_mutex;

   // HDR10 output: the game's draws on the swapchain go to this float texture instead (a 10 bit UNORM swapchain would clip the scene at SDR white),
   // which the display composition reads (see "OnDrawOrDispatch()")
   ComPtr<ID3D11Texture2D> hdr10_scene_texture;
   ComPtr<ID3D11RenderTargetView> hdr10_scene_rtv;
   ComPtr<ID3D11ShaderResourceView> hdr10_scene_srv;

   // RCAS's SRV-bindable copy of the scene (the AA output), recreated on a size or format change
   ComPtr<ID3D11Texture2D> rcas_source_texture;
   ComPtr<ID3D11ShaderResourceView> rcas_source_srv;

   // DLSS: the output copy DLSS writes to (the scene is only a render target and a shader resource)
   ComPtr<ID3D11Texture2D> dlss_output_texture;
   // The next DLSS draw resets its history: first use, output size or SR type change, or a failed draw
   bool dlss_reset = true;
   unsigned int dlss_output_width = 0;
   unsigned int dlss_output_height = 0;
   unsigned int dlss_render_width = 0;
   unsigned int dlss_render_height = 0;
   SR::Type dlss_sr_type = SR::Type::None;
   // DLSS drew this frame (the SMAA passes are then replaced), and the bloom prefilter tried it this frame
   bool dlss_scene_frame = false;
   bool dlss_tried_frame = false;
   // The bloom prefilter (0x82CC606A) was drawn this frame: the draws after it are after the bloom (see "UpdateLumaInstanceDataCB()"). Reset in "OnPresent()".
   bool prefilter_ran_this_frame = false;

   // The depth of this frame's scene draws (the DSV, remembered by "OnDrawOrDispatchBatman()"), read by DLSS. Reset in "OnPresent()".
   ComPtr<ID3D11Resource> scene_depth_frame_resource;
   // The colour target (RT0) of this frame's scene draws: the draws into it that aren't scene draws (see "IsSceneSprite()") are scene geometry too. Reset in "OnPresent()".
   ComPtr<ID3D11Resource> scene_color_frame_resource;
   // The depth of the last scene shaped draw of this frame whatever its view (the fallback of "scene_depth_frame_resource", see "OnDrawOrDispatchBatman()"). Reset in "OnPresent()".
   ComPtr<ID3D11Resource> scene_depth_any_frame;
   // The depth of the last off-screen view's scene shaped draw of this frame (a view that isn't the main one, see "scene_depth_resource"). Reset in "OnPresent()".
   ComPtr<ID3D11Resource> scene_depth_offscreen_frame;
   // Render scale, the AO chain: whether the chain that is running (started by its linear depth pass 0x218F07A1) reads the main view's depth. The chain of another view stays vanilla.
   bool ao_chain_main = true;
   // The MAIN view's depth (the one DLSS used, kept across frames, so the render scale knows it before this frame's first scene draw: the depth only prepass shrinks with it, and the draws that bind another depth
   // (an off-screen view like a monitor texture, drawn at the output size too) are left vanilla). Dropped on a size change.
   ComPtr<ID3D11Resource> scene_depth_resource;

   // "IsBackBuffer()": the last resource tested (raw, identity only) and its answer. Reset in "OnPresent()".
   ID3D11Resource* back_buffer_tested = nullptr;
   bool back_buffer_tested_answer = false;

   // UI separation (see "TryDrawUIOnUITexture()"): the game's scene grade ran this frame, so the draws to its scene or swapchain after it are UI.
   // "ui_scene_resource" is the target of that grade.
   bool ui_phase = false;
   // The post mask composite (0xD502A098) ran this frame: the tonemap follows it
   bool mask_composite_drawn = false;
   ComPtr<ID3D11Resource> ui_scene_resource;

   // Render scale: the targets (RTV0) of this frame's pre-upscaler linear depth pass (0x218F07A1) and last AO blur (packed depth / AO), captured by "OnDrawOrDispatchBatman()" for
   // the stretch after the upscaler. Reset in "OnPresent()". The stretch's cached buffers (dropped when the render scale is off) and constants.
   ComPtr<ID3D11RenderTargetView> rs_linear_depth_rtv;
   ComPtr<ID3D11RenderTargetView> rs_ao_rtv;
   // The depth prepass family's RT0 (texcoord, screen offset): Season 2's motion blur (0x5C42300A) reads it after the upscaler
   ComPtr<ID3D11RenderTargetView> rs_prepass_rtv;
   RenderScaleStretchBuffer rs_stretch_linear_depth, rs_stretch_ao, rs_stretch_glow, rs_stretch_depth, rs_stretch_prepass;
   ComPtr<ID3D11Buffer> rs_stretch_constants;
   ComPtr<ID3D11DepthStencilState> rs_stretch_depth_state;
   RowPatchBuffers rs_light_grid_row_patch;
   RowPatchBuffers rs_prepass_row_patch;

   // The game's glow mask (PS slot 1 of the bloom prefilter draw), forwarded to the bloom composite at PS slot 5 (see "OnDrawOrDispatchBatman()"). Reset in "OnPresent()".
   ComPtr<ID3D11ShaderResourceView> emissive_mask_srv;
   // Patched blend states for the UI draws, by the original blend state (null = the default one). The original is kept alive so its address can't be reused.
   struct UIBlendState
   {
      ComPtr<ID3D11BlendState> original;
      ComPtr<ID3D11BlendState> patched;
      bool sets_blend_factor = false; // The patched state reads the blend factor (alpha), which is then set to one
   };
   std::unordered_map<ID3D11BlendState*, UIBlendState> ui_blend_states;

   // Last frame's skinned vertices of a skinning output buffer (u0 of 0xCA3E1CA3), keyed by that buffer (raw, erased on destroy_resource)
   struct SkinnedPrevious
   {
      ComPtr<ID3D11Buffer> previous;
      ID3D11Resource* source = nullptr; // The raw source vertex buffer (t1), identity only
      UINT byte_width = 0;
      uint32_t last_frame = 0;
      bool previous_valid = false;
   };
   std::unordered_map<ID3D11Buffer*, SkinnedPrevious> skinned_previous;
   std::mutex skinned_destroyed_mutex;
   std::vector<ID3D11Buffer*> skinned_destroyed;
   std::atomic<bool> skinned_destroyed_pending = false;

   void QueueDestroyedSkinnedBuffer(ID3D11Buffer* buffer)
   {
      if (!buffer)
         return;
      {
         const std::lock_guard lock(skinned_destroyed_mutex);
         skinned_destroyed.push_back(buffer);
      }
      skinned_destroyed_pending = true;
   }

   void DrainDestroyedSkinnedBuffers()
   {
      if (!skinned_destroyed_pending.exchange(false))
         return;
      std::vector<ID3D11Buffer*> destroyed;
      {
         const std::lock_guard lock(skinned_destroyed_mutex);
         destroyed.swap(skinned_destroyed);
      }
      for (ID3D11Buffer* buffer : destroyed)
         skinned_previous.erase(buffer);
   }

   // Motion vectors stage b2: the patched scene draws and their motion vector target (see "motion_vectors.h")
   BatmanMotionVectors::State batman_mv;
};

// HDR10 output: the float scene, read by the display composition (its HLSL hardcodes t64, see "Luma_Batman_DisplayComposition.hlsl").
// A slot the game and the core's composition don't use, so the binding from the frame's last swapchain draw lasts until "Present()".
constexpr UINT hdr10_scene_slot = 64;
// HDR output is always HDR10 (PQ BT.2020, 10 bit). The swapchain gets it when a display is in HDR at device creation ("OnInitDevice()"): with Windows
// HDR off, a PQ swapchain would show a washed out picture, so SDR keeps a 16 bit float (scRGB) one, which Windows shows as SDR.
bool g_output_hdr10_active = false; // What the swapchain was created with

// Emissive Boost: the user's value, and whether Auto is on (the boost scaled to the display's peak, see "emissive_auto.h"). The applied value is in the cbuffer (see "GetAppliedEmissiveBoost()").
float g_emissive_boost_user = 2.f;
bool g_emissive_boost_auto = true;

// Moon & Sky Highlights: the user's value, and whether Auto is on (scaled to the display's peak, see "emissive_auto.h"). The applied value is in the cbuffer (see "GetAppliedSkyHighlightBoost()").
float g_sky_boost_user = 4.f;
bool g_sky_boost_auto = true;

// FX Highlights: the user's value, and whether Auto is on (scaled to the display's peak, see "emissive_auto.h"). The applied value is in the cbuffer (see "GetAppliedFXHighlightBoost()").
float g_fx_boost_user = 3.f;
bool g_fx_boost_auto = true;

// RCAS sharpening strength applied after DLSS / FSR (0 = off), see "TryDrawDLSS()"
float g_rcas_sharpness = 0.f;
constexpr float default_rcas_sharpness = 0.f;

// Render scale (the "Render Scale" setting, 100 = off), for DLSS / FSR only: while SR draws, everything before the upscaler (the scene, the AO chain) renders in the top left
// g_render_width x g_render_height of the output size textures, and the upscaler takes it to the output size. Decided in "OnPresent()" for the next frame.
constexpr int min_render_scale_percent = 50;
constexpr int default_render_scale_percent = 100;
int g_render_scale_percent = default_render_scale_percent;
bool g_render_scale_active = false;
UINT g_render_width = 0;
UINT g_render_height = 0;
float g_render_scale_x = 1.f; // render / output
float g_render_scale_y = 1.f;
// True from "OnPresent()" until DLSS has run (or tried to) this frame: the draws before it are at the render size
bool g_pre_upscaler_phase = false;
// Counters (frame / last frame, see "OnPresent()"): scene draws, and depth only scene draws (no colour target), drawn with the render size viewport
uint32_t g_rs_scene_draws_shrunk_frame = 0, g_rs_scene_draws_shrunk = 0;
uint32_t g_rs_depth_only_shrunk_frame = 0, g_rs_depth_only_shrunk = 0;
uint32_t g_rs_sprites_shrunk_frame = 0, g_rs_sprites_shrunk = 0;
// Counters: the game AO chain's draws drawn at the render size, and the other pre-upscaler draws into a target that isn't the output's size and whose pixel shader isn't an AO one
// (an unknown pass of another level: it would be drawn at full size over the sub-rect, see "Shaders/Batman The Telltale Series/AO_*.hlsl")
uint32_t g_rs_ao_draws_frame = 0, g_rs_ao_draws = 0;
uint32_t g_rs_unknown_prepasses_frame = 0, g_rs_unknown_prepasses = 0;
// Counters: pre-upscaler draws into an output size colour target that aren't scene / depth only / AO draws (they'd draw full size over the sub-rect), and AO chain draws whose replacement didn't run (kept at full size)
uint32_t g_rs_unknown_scene_rt_draws_frame = 0, g_rs_unknown_scene_rt_draws = 0;
uint32_t g_rs_ao_not_replaced_frame = 0, g_rs_ao_not_replaced = 0;
// Counter: scene shaped draws (output size colour target with depth test) of another view than the main one (e.g. a monitor texture): no render scale, jitter or motion vectors for them
uint32_t g_rs_offscreen_view_draws_frame = 0, g_rs_offscreen_view_draws = 0;
// Set when the upscaler failed to draw while the render scale was active (that frame was shown shrunk): the scale then stays off, so a failure that only happens at the render size doesn't flicker.
// Cleared when the render scale percent or the SR type changes (see "OnPresent()").
bool g_render_scale_blocked = false;
int g_render_scale_blocked_percent = 0;
SR::Type g_render_scale_blocked_sr_type = SR::Type::None;
float g_render_scale_blocked_output_x = 0.f, g_render_scale_blocked_output_y = 0.f;
// Failures of the upscaler in a row, counted among the frames the scale was active (3 block it)
int g_render_scale_fail_streak = 0;

// The pixel extent of a full size extent at a render scale (never 0). The small bias keeps a scale made from integer sizes (render / output) from rounding up by float error.
inline UINT RenderScaledExtent(UINT full, float scale)
{
   return (std::max)(1u, UINT(std::ceil(double(full) * double(scale) - 1e-3)));
}

// The game's ambient occlusion chain (see "Shaders/Batman The Telltale Series/AO_*.hlsl"): every pass is a fullscreen pass addressing its textures by 0-1 coordinates of the
// target, so before the upscaler it draws in the render size sub-rect and its shader scales its reads (LumaData.GameData.RenderUVScale / RenderUVMax, set per draw).
// 0x1AD1137A (the reinterleave: copies each 640x360 layer 1:1 into its fixed tile of the 4x4 atlas) is NOT scaled: the layer's valid sub-rect stays at the tile's top left, so it stays vanilla. 0xC2F42A51 reads that atlas (no sub-rect clamp). Season 2 has its own blurs (0xA98BCDD8, 0x1CB820FD).
constexpr uint32_t kAOPixelShaders[] = {0x218F07A1, 0x313E3495, 0x7779334E, 0xDB98E602, 0xC2F42A51, 0xAEC16EDD, 0x599DE4AE, 0xA98BCDD8, 0x1CB820FD};
// The last pass of the chain, the vertical blur (taps along y, see the disassembly): its viewport is 1 texel bigger each way, so the lit shaders' bilinear reads at the sub-rect's edge find defined values
constexpr uint32_t kAOLastPixelShaders[] = {0x599DE4AE, 0x1CB820FD};
// This draw's values for the shaders above (thread local: set in "OnDrawOrDispatchBatman()", read by "UpdateLumaInstanceDataCB()" of the same draw on the same thread)
thread_local float t_ao_uv_scale[2] = {1.f, 1.f};
// RenderUVMax never clamps (a float16 max) unless the AO handling sets the sub-rect's one: the AO replacements' min(uv, max) is then a no-op, as in the vanilla shaders
constexpr float kRenderUVNoClamp = 65504.f;
thread_local float t_ao_uv_max[2] = {kRenderUVNoClamp, kRenderUVNoClamp};

// Render scale, the clustered light grid: 0x1FCA3812 builds an 80x45x16 grid (one cell per 32x32 pixel tile) that the lit materials read at SV_Position >> 5. It places each tile's corners
// at (tile * 32, tile * 32 + 32) * cb0[7].zw (= 1 / output size) mapped to NDC. The pre-upscaler scene only fills the top left render size sub-rect, so its pixels would look up the wrong tiles:
// before the upscaler the dispatch runs with its constant buffer's row 7 .zw = 1 / render size, in a copy of the bound range (the game's buffer is untouched). The other grid builders after the
// upscaler (3D UI, post) keep their constants. Every dumped variant (Season 1 and 2) is this one shader.
constexpr uint32_t kLightGridComputeShaders[] = {0x1FCA3812};
constexpr UINT kLightGridInvSizeRow = 7;
// Counter: light grid dispatches that ran with the render size (per frame, see "OnPresent()")
uint32_t g_rs_light_grid_patched_frame = 0, g_rs_light_grid_patched = 0;
// Light grid dispatches of the pre-upscaler phase (counted with the render scale off too): this frame's, and last frame's. The grid of the main view is the LAST one (the off-screen views, e.g. a
// monitor texture, are rendered before the main scene), so with last frame's count known only the dispatch of that index is patched. Unknown (0): every dispatch is.
uint32_t g_light_grid_dispatches_frame = 0, g_light_grid_dispatches_last = 0;

// Copies "rows" rows of the bound constant range of "original" (from "first_constant") into "buffers.copy" and writes (1 / render width, 1 / render height) over the 2 floats at byte
// "byte_in_row" of row "row" (a row of the range). The game's buffer is untouched. False if the copy can't be built.
bool BuildRowPatchedCopy(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, RowPatchBuffers& buffers, ID3D11Buffer* original, UINT first_constant, UINT rows, UINT row, UINT byte_in_row, UINT render_width, UINT render_height)
{
   const UINT copy_bytes = rows * 16;
   if (!buffers.copy || buffers.copy_bytes != copy_bytes || !buffers.inv_size || buffers.width != render_width || buffers.height != render_height)
   {
      const BatmanMotionVectors::CreatingOwnObjects creating_own_objects;
      if (!buffers.copy || buffers.copy_bytes != copy_bytes)
      {
         D3D11_BUFFER_DESC desc = {};
         desc.ByteWidth = copy_bytes;
         desc.Usage = D3D11_USAGE_DEFAULT;
         desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
         buffers.copy.reset();
         buffers.copy_bytes = 0;
         if (FAILED(native_device->CreateBuffer(&desc, nullptr, buffers.copy.put())))
            return false;
         buffers.copy_bytes = copy_bytes;
      }
      if (!buffers.inv_size || buffers.width != render_width || buffers.height != render_height)
      {
         const float inv_size[2] = {1.f / float(render_width), 1.f / float(render_height)};
         D3D11_BUFFER_DESC desc = {};
         desc.ByteWidth = sizeof(inv_size);
         desc.Usage = D3D11_USAGE_IMMUTABLE;
         desc.BindFlags = D3D11_BIND_SHADER_RESOURCE; // never bound: the buffer is only a copy source
         D3D11_SUBRESOURCE_DATA data = {inv_size, 0, 0};
         buffers.inv_size.reset();
         if (FAILED(native_device->CreateBuffer(&desc, &data, buffers.inv_size.put())))
            return false;
         buffers.width = render_width;
         buffers.height = render_height;
      }
   }
   D3D11_BOX range_box = {first_constant * 16, 0, 0, (first_constant + rows) * 16, 1, 1};
   native_device_context->CopySubresourceRegion(buffers.copy.get(), 0, 0, 0, 0, original, 0, &range_box);
   D3D11_BOX inv_box = {0, 0, 0, 8, 1, 1};
   native_device_context->CopySubresourceRegion(buffers.copy.get(), 0, row * 16 + byte_in_row, 0, 0, buffers.inv_size.get(), 0, &inv_box);
   return true;
}

// Dispatches with the patched constants. Returns false (nothing changed, the caller runs the dispatch as it is) if the bound buffer can't be copied.
bool DispatchLightGridAtRenderSize(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, RowPatchBuffers& buffers, UINT render_width, UINT render_height, std::function<void()>& original_draw_dispatch_func)
{
   ComPtr<ID3D11DeviceContext1> context1;
   if (FAILED(native_device_context->QueryInterface(IID_PPV_ARGS(context1.put()))) || !context1)
      return false;
   ComPtr<ID3D11Buffer> original;
   UINT first_constant = 0, num_constants = 0;
   context1->CSGetConstantBuffers1(0, 1, original.put(), &first_constant, &num_constants);
   if (!original)
      return false;
   D3D11_BUFFER_DESC original_desc = {};
   original->GetDesc(&original_desc);
   const UINT total_rows = original_desc.ByteWidth / 16;
   const bool whole_buffer = first_constant == 0 && num_constants >= total_rows;
   if (first_constant >= total_rows)
      return false;
   const UINT rows = (std::min)(num_constants, total_rows - first_constant);
   if (rows <= kLightGridInvSizeRow || !(original_desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER))
      return false;
   if (!BuildRowPatchedCopy(native_device, native_device_context, buffers, original.get(), first_constant, rows, kLightGridInvSizeRow, 8, render_width, render_height))
      return false;

   ID3D11Buffer* const patched = buffers.copy.get();
   native_device_context->CSSetConstantBuffers(0, 1, &patched);
   original_draw_dispatch_func();
   ID3D11Buffer* const restore = original.get();
   if (whole_buffer)
      native_device_context->CSSetConstantBuffers(0, 1, &restore);
   else
      context1->CSSetConstantBuffers1(0, 1, &restore, &first_constant, &num_constants);
   g_rs_light_grid_patched_frame++;
   return true;
}

// Render scale, the depth + normals prepass family (see "prepass_family.h": ~90 pixel shaders in Season 1 + 2, found by their bytecode): each rebuilds the NDC of its pixel from SV_Position * cb0[10].xy
// (= 1 / output size), and writes it (the screen offset from the view ray, per object motion) to o0.zw. Before the upscaler the pixels only span the render size sub-rect, so the NDC is wrong
// unless cb0[10].xy = 1 / render size. The draw runs with a copy of its bound cb0 range with that row rewritten (the game's buffer is untouched), the viewport and jitter are the scene draw's.
constexpr UINT kPrepassInvSizeRow = 10;
constexpr UINT kPrepassMaxRows = 16;
uint32_t g_rs_prepass_patched_frame = 0, g_rs_prepass_patched = 0;

// Render scale: whether a pre-upscaler draw into the scene's colour target (but not a scene draw: no depth test, e.g. a blended sprite, particle or decal quad drawn in NDC space) only reads
// textures that aren't render targets or depth buffers. Such a draw places its geometry by its own vertices and samples its own textures, so it lands in the render size sub-rect like a scene
// draw; a pass that reads a screen image (the AO apply, a post effect) reads render targets and is left alone.
bool ReadsOnlyStaticTextures(ID3D11DeviceContext* native_device_context)
{
   ID3D11ShaderResourceView* srvs[16] = {};
   native_device_context->PSGetShaderResources(0, 16, srvs);
   bool only_static = true;
   for (ID3D11ShaderResourceView* srv : srvs)
   {
      if (!srv)
         continue;
      ComPtr<ID3D11Resource> resource;
      srv->GetResource(resource.put());
      ComPtr<ID3D11Texture2D> texture;
      if (resource && SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(texture.put()))))
      {
         D3D11_TEXTURE2D_DESC desc = {};
         texture->GetDesc(&desc);
         only_static &= (desc.BindFlags & (D3D11_BIND_RENDER_TARGET | D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_UNORDERED_ACCESS)) == 0;
      }
      else
         only_static = false; // a buffer or another dimension: not a plain sprite texture
      srv->Release();
   }
   return only_static;
}

// Binds the patched copy of the PS cb0 range for the lifetime of the object, the game's binding is restored when it ends (every path of the draw handler). "bound" is false (nothing changed)
// if the bound buffer can't be copied.
class PrepassConstantsScope
{
public:
   PrepassConstantsScope(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, RowPatchBuffers& buffers, UINT render_width, UINT render_height)
       : context(native_device_context)
   {
      if (FAILED(native_device_context->QueryInterface(IID_PPV_ARGS(context1.put()))) || !context1)
         return;
      context1->PSGetConstantBuffers1(0, 1, original.put(), &first_constant, &num_constants);
      if (!original)
         return;
      D3D11_BUFFER_DESC original_desc = {};
      original->GetDesc(&original_desc);
      const UINT total_rows = original_desc.ByteWidth / 16;
      whole_buffer = first_constant == 0 && num_constants >= total_rows;
      if (first_constant >= total_rows)
         return;
      const UINT bound_rows = (std::min)(num_constants, total_rows - first_constant);
      if (bound_rows <= kPrepassInvSizeRow || !(original_desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER))
         return;
      if (!BuildRowPatchedCopy(native_device, native_device_context, buffers, original.get(), first_constant, (std::min)(bound_rows, kPrepassMaxRows), kPrepassInvSizeRow, 0, render_width, render_height))
         return;
      ID3D11Buffer* const patched = buffers.copy.get();
      native_device_context->PSSetConstantBuffers(0, 1, &patched);
      bound = true;
      g_rs_prepass_patched_frame++;
   }
   ~PrepassConstantsScope()
   {
      if (!bound)
         return;
      ID3D11Buffer* const restore = original.get();
      if (whole_buffer)
         context->PSSetConstantBuffers(0, 1, &restore);
      else
         context1->PSSetConstantBuffers1(0, 1, &restore, &first_constant, &num_constants);
   }
   PrepassConstantsScope(const PrepassConstantsScope&) = delete;
   PrepassConstantsScope& operator=(const PrepassConstantsScope&) = delete;
   bool bound = false;

private:
   ID3D11DeviceContext* context;
   ComPtr<ID3D11DeviceContext1> context1;
   ComPtr<ID3D11Buffer> original;
   UINT first_constant = 0, num_constants = 0;
   bool whole_buffer = false;
};

// Settings menu: show technical tooltips instead of the short ones
bool g_enthusiast_tooltips = false;
constexpr uint32_t tonemap_type_hash = char_ptr_crc32("TONEMAP_TYPE");

// DLSS (Super Resolution "DLSS" in Luma's settings) replaces the game's anti-aliasing resolve, see "TryDrawDLSS()".
// The scene draws are shifted by this frame's sub-pixel jitter (in pixels, picked once per frame in "OnPresent()", only if DLSS drew last frame).
float g_dlss_jitter_x = 0.f;
float g_dlss_jitter_y = 0.f;
// Dev toggles flipping the sign of the motion vectors scale (off = negative, as in Just Cause 3)
bool g_dlss_mv_flip_x = false;
bool g_dlss_mv_flip_y = false;
// The game's motion vectors are computed from the (jittered) rasterized position: on a static camera they equal minus this frame's jitter
bool g_dlss_mvs_jittered = false;
// DLSS draws of this frame, and of the last finished frame (exposed to the MCP as a counter)
uint32_t g_dlss_draws_frame = 0;
uint32_t g_dlss_draws_last_frame = 0;
// Motion vectors step 1: skinning compute dispatches (0xCA3E1CA3) of this frame and of the last finished frame, how many had last frame's vertices kept, and the kept buffers (see "CopySkinnedPreviousVertices()")
uint32_t g_skin_dispatches_frame = 0;
uint32_t g_skin_dispatches_last_frame = 0;
uint32_t g_skin_prev_valid_frame = 0;
uint32_t g_skin_prev_valid_last_frame = 0;
uint32_t g_skin_prev_invalid_frame = 0;
uint32_t g_skin_prev_invalid_last_frame = 0;
uint32_t g_skin_buffers = 0;

#if LUMA_HAS_RECIPE_PROVIDERS
// The DXP recipe handles every tonemap variant (there is no HLSL tonemap), see the recipe for details
static constexpr const char* kTonemapClipHDRRecipe = "PS/Batman_TonemapClipHDR.recipe.yml";
// The DXP recipe that expands the brightest particle/FX texels in HDR (see the recipe for details)
static constexpr const char* kFXHighlightsHDRRecipe = "PS/Batman_FXHighlightsHDR.recipe.yml";
#endif

// Whether one of the adapter's displays is in HDR (Windows HDR on). Multi monitor: any display of the game's GPU counts.
bool IsAdapterOutputInHDR(ID3D11Device* native_device)
{
   ComPtr<IDXGIDevice> dxgi_device;
   ComPtr<IDXGIAdapter> adapter;
   if (FAILED(native_device->QueryInterface(IID_PPV_ARGS(dxgi_device.put()))) || FAILED(dxgi_device->GetAdapter(adapter.put())))
      return false;
   for (UINT i = 0;; i++)
   {
      ComPtr<IDXGIOutput> output;
      if (adapter->EnumOutputs(i, output.put()) == DXGI_ERROR_NOT_FOUND)
         break;
      ComPtr<IDXGIOutput6> output6;
      DXGI_OUTPUT_DESC1 desc = {};
      if (SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(output6.put()))) && SUCCEEDED(output6->GetDesc1(&desc)) && desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
         return true;
   }
   return false;
}

// Motion vectors: the input layouts' elements and the VS/PS bytecode (see "motion_vectors.h"), in all builds (Core keeps neither reliably in release)
void OnInitPipelineMotionVectors(reshade::api::device* device, reshade::api::pipeline_layout layout, uint32_t subobject_count, const reshade::api::pipeline_subobject* subobjects, reshade::api::pipeline pipeline)
{
   (void)layout;
   if (!device || device->get_api() != reshade::api::device_api::d3d11)
      return;
   DeviceData* device_data = device->get_private_data<DeviceData>();
   if (!device_data || !device_data->game)
      return;
   auto& batman_mv = static_cast<BatmanTheTelltaleSeriesGameDeviceData*>(device_data->game)->batman_mv;
   BatmanMotionVectors::OnInitPipelineInputLayout(batman_mv, subobject_count, subobjects, pipeline);
   BatmanMotionVectors::OnInitPipelineShaderBytecode(batman_mv, subobject_count, subobjects, pipeline);
}

void OnDestroyPipelineMotionVectors(reshade::api::device* device, reshade::api::pipeline pipeline)
{
   if (!device || device->get_api() != reshade::api::device_api::d3d11)
      return;
   DeviceData* device_data = device->get_private_data<DeviceData>();
   if (!device_data || !device_data->game)
      return;
   BatmanMotionVectors::OnDestroyPipelineInputLayout(static_cast<BatmanTheTelltaleSeriesGameDeviceData*>(device_data->game)->batman_mv, pipeline);
}

void OnDestroyResourceBatman(reshade::api::device* device, reshade::api::resource resource)
{
   if (!device || device->get_api() != reshade::api::device_api::d3d11 || resource.handle == 0)
      return;
   ConstantCapture::OnDestroyResource(device, resource);
   if (DeviceData* const device_data = device->get_private_data<DeviceData>(); device_data && device_data->game)
      static_cast<BatmanTheTelltaleSeriesGameDeviceData*>(device_data->game)->QueueDestroyedSkinnedBuffer(reinterpret_cast<ID3D11Buffer*>(uintptr_t(resource.handle)));
}

// Whether the resource is a swapchain back buffer. One entry is cached (the last resource tested), reset each frame in "OnPresent()".
bool IsBackBuffer(DeviceData& device_data, BatmanTheTelltaleSeriesGameDeviceData& game_device_data, ID3D11Resource* resource)
{
   if (!resource)
      return false;
   if (resource == game_device_data.back_buffer_tested)
      return game_device_data.back_buffer_tested_answer;
   bool is_back_buffer = false;
   {
      const std::shared_lock lock(device_data.mutex);
      is_back_buffer = device_data.back_buffers.contains((uint64_t)resource);
   }
   game_device_data.back_buffer_tested = resource;
   game_device_data.back_buffer_tested_answer = is_back_buffer;
   return is_back_buffer;
}

class BatmanTheTelltaleSeries final : public Game // Go view "Source/Core/includes/game.h" for all the overridable virtual functions
{
   // Optional helper to hide ugly casts
   static BatmanTheTelltaleSeriesGameDeviceData& GetGameDeviceData(DeviceData& device_data)
   {
      return *static_cast<BatmanTheTelltaleSeriesGameDeviceData*>(device_data.game);
   }

public:
   // Lifts the game's 4.0 light clamp when the pixel shader is created (see "light_cap_patch.h"). The 12 bytes of three 4.0f are a cheap
   // reject first: most shaders don't have them, so nothing is copied for them.
   std::unique_ptr<std::byte[]> PatchShaderBytecodeSync(const std::byte* code, size_t& size, reshade::api::pipeline_subobject_type type, uint64_t shader_hash, const std::byte* shader_object, size_t shader_object_size) override
   {
      if (type != reshade::api::pipeline_subobject_type::pixel_shader || !code || size < 12 || size % sizeof(uint32_t) != 0)
         return nullptr;
      constexpr uint32_t four_bits = std::bit_cast<uint32_t>(BatmanLightCap::kVanillaCap);
      constexpr std::array<uint8_t, 12> four_x3 = {uint8_t(four_bits), uint8_t(four_bits >> 8), uint8_t(four_bits >> 16), uint8_t(four_bits >> 24), uint8_t(four_bits), uint8_t(four_bits >> 8), uint8_t(four_bits >> 16), uint8_t(four_bits >> 24), uint8_t(four_bits), uint8_t(four_bits >> 8), uint8_t(four_bits >> 16), uint8_t(four_bits >> 24)};
      const auto* const code_bytes = reinterpret_cast<const uint8_t*>(code);
      if (std::search(code_bytes, code_bytes + size, four_x3.begin(), four_x3.end()) == code_bytes + size)
         return nullptr;
      // "code" starts after the SHEX/SHDR version and length tokens, which "Lift" needs, so prepend them (length = total token count).
      std::vector<uint8_t> program(size + 8);
      const uint32_t program_header[2] = {0u, uint32_t((size + 8) / sizeof(uint32_t))};
      std::memcpy(program.data(), program_header, 8);
      std::memcpy(program.data() + 8, code, size);
      if (BatmanLightCap::Lift(program.data(), program.size()) == 0)
         return nullptr;
      auto patched = std::make_unique<std::byte[]>(size);
      std::memcpy(patched.get(), program.data() + 8, size);
      std::atomic_ref<uint32_t>(BatmanLightCap::g_patched_shaders).fetch_add(1, std::memory_order_relaxed);
      return patched;
   }

   // You can define any data to initialize once here
   void OnInit(bool async) override
   {
#if LUMA_HAS_RECIPE_PROVIDERS
      Patch::RegisterRecipe({
         .identity = kTonemapClipHDRRecipe,
         .display_name = "Tonemap HDR (all variants)",
         .description = "Expands every curve tonemap past its SDR white in HDR (or with SDR Tonemap on) and removes the white and brightness/gamma clamps, leaving the highlights to the display composition's peak rolloff.",
         .default_enabled = true,
         .visibility = Patch::RecipeVisibility::Always,
      });
      Patch::RegisterRecipe({
         .identity = kFXHighlightsHDRRecipe,
         .display_name = "FX Highlights HDR (particles)",
         .description = "Expands the brightest particle and effect texels (fire, sparks, light glows) above paper white in HDR. Dim smoke and dust stay as they are.",
         .default_enabled = true,
         .visibility = Patch::RecipeVisibility::Always,
      });
#endif
#if DEVELOPMENT
      // For the MCP "luma_dev_values" tool
      Mcp::RegisterToggles({{"DLSS MV Flip X", &g_dlss_mv_flip_x}, {"DLSS MV Flip Y", &g_dlss_mv_flip_y}, {"DLSS MVs Jittered", &g_dlss_mvs_jittered}});
      Mcp::RegisterCounters({{"dlss.draws", &g_dlss_draws_last_frame}, {"mv.skin_dispatches", &g_skin_dispatches_last_frame}, {"mv.skin_prev_valid", &g_skin_prev_valid_last_frame}, {"mv.skin_prev_invalid", &g_skin_prev_invalid_last_frame}, {"mv.skin_buffers", &g_skin_buffers}, {"mv.cb_shadows", &ConstantCapture::g_cb_shadows_last_frame}, {"mv.records", &ConstantCapture::g_records_last_frame}, {"mv.prev_found", &ConstantCapture::g_prev_found_last_frame}, {"mv.no_shadow_b0", &ConstantCapture::g_no_shadow_last_frame[0]}, {"mv.no_shadow_b1", &ConstantCapture::g_no_shadow_last_frame[1]}, {"mv.no_shadow_b2", &ConstantCapture::g_no_shadow_last_frame[2]}, {"mv.no_shadow_b3", &ConstantCapture::g_no_shadow_last_frame[3]}, {"mv.cb_static_bound", &ConstantCapture::g_cb_static_bound_last_frame}, {"mv.map_write_only", &ConstantCapture::g_map_write_only_last_frame}, {"mv.map_discard", &ConstantCapture::g_map_discard_last_frame}});
      // Motion vectors stage b2 (see "motion_vectors.h"): the dev toggle, counters and the motion vector target for the MCP ("luma_read_resource" "batman.mv")
      Mcp::RegisterToggles({{"mv.enable", &BatmanMotionVectors::g_enable}, {"mv.fill", &BatmanMotionVectors::g_fill_enable}});
      Mcp::RegisterCounters({{"mv.fill_dispatches", &BatmanMotionVectors::g_fill_dispatches_last_frame}, {"mv.drawn", &BatmanMotionVectors::g_drawn_last_frame}, {"mv.refused_target", &BatmanMotionVectors::g_refused_target_last_frame}, {"mv.refused_blend", &BatmanMotionVectors::g_refused_blend_last_frame}, {"mv.refused_shader", &BatmanMotionVectors::g_refused_shader_last_frame}, {"mv.skinned_prev_bound", &BatmanMotionVectors::g_skinned_prev_bound_last_frame}});
      Mcp::RegisterTextures({{"batman.mv", [](DeviceData& device_data) -> ID3D11DeviceChild*
         { return GetGameDeviceData(device_data).batman_mv.texture.get(); }}});
      // Development-only CPU timers (see "perf_timers.h"): average microseconds per frame, and draw handler calls per frame
      Mcp::RegisterCounters({{"tex.samplers_replaced", &BatmanTexFilter::g_samplers_replaced}, {"tex.biased_draws", &BatmanTexFilter::g_biased_draws}});
      Mcp::RegisterCounters({{"rs.scene_draws_shrunk", &g_rs_scene_draws_shrunk}, {"rs.depth_only_shrunk", &g_rs_depth_only_shrunk}, {"rs.sprites_shrunk", &g_rs_sprites_shrunk}, {"rs.ao_draws", &g_rs_ao_draws}, {"rs.unknown_prepasses", &g_rs_unknown_prepasses}, {"rs.unknown_scene_rt_draws", &g_rs_unknown_scene_rt_draws}, {"rs.ao_not_replaced", &g_rs_ao_not_replaced}, {"rs.light_grid_patched", &g_rs_light_grid_patched}, {"rs.prepass_family_shaders", &BatmanMotionVectors::g_prepass_family_shaders}, {"rs.prepass_patched_draws", &g_rs_prepass_patched}, {"rs.offscreen_view_draws", &g_rs_offscreen_view_draws}});
      Mcp::RegisterCounters({{"perf.draw_total_us", &BatmanPerf::g_avg_us[BatmanPerf::DrawTotal]}, {"perf.capture_us", &BatmanPerf::g_avg_us[BatmanPerf::Capture]}, {"perf.mv_us", &BatmanPerf::g_avg_us[BatmanPerf::MotionVectors]}, {"perf.ui_us", &BatmanPerf::g_avg_us[BatmanPerf::UI]}, {"perf.draws", &BatmanPerf::g_draws_avg}});
      // Pixel shaders whose 4.0 light clamp was lifted at creation (see "light_cap_patch.h")
      Mcp::RegisterCounters({{"lightcap.patched_shaders", &BatmanLightCap::g_patched_shaders}});
#endif
      // The fill of the sentinel pixels before DLSS (see "Luma_Batman_MVFill.hlsl" and "BatmanMotionVectors::Fill()")
      native_shaders_definitions.emplace(BatmanMotionVectors::kFillShaderName, ShaderDefinition{"Luma_Batman_MVFill", reshade::api::pipeline_subobject_type::compute_shader});
      // The render scale's stretch of the render size buffers to full size after the upscaler (see "Luma_Batman_RenderScaleStretch.hlsl" and "StretchRenderScaleBuffers()")
      native_shaders_definitions.emplace(CompileTimeStringHash("Batman Render Scale Stretch Color"), ShaderDefinition{"Luma_Batman_RenderScaleStretch", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"STRETCH_DEPTH", "0"}}});
      native_shaders_definitions.emplace(CompileTimeStringHash("Batman Render Scale Stretch Depth"), ShaderDefinition{"Luma_Batman_RenderScaleStretch", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"STRETCH_DEPTH", "1"}}});
      // Motion vectors: the constant buffer shadows (see "constant_capture.h") and the input layouts' elements (see "motion_vectors.h"), in all builds.
      // Registered once (ReShade can init the addon more than once)
      static bool motion_vectors_registered = false;
      if (!std::exchange(motion_vectors_registered, true))
      {
         reshade::register_event<reshade::addon_event::map_buffer_region>(ConstantCapture::OnMapBufferRegion);
         reshade::register_event<reshade::addon_event::unmap_buffer_region>(ConstantCapture::OnUnmapBufferRegion);
         reshade::register_event<reshade::addon_event::update_buffer_region>(ConstantCapture::OnUpdateBufferRegion);
         reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipelineMotionVectors);
         reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipelineMotionVectors);
         reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResourceBatman);
      }

      // You can add shader defines that will end up in the advanced settings for users to modify here.
      // These will be defined in the shaders, so they can be used to do static branches in them.
      // Ideally they should also be defined in the game's Settings.hlsl file.
      std::vector<ShaderDefineData> game_shader_defines_data = {
         {"TONEMAP_TYPE", /*default value*/ '1', true, false, /*tooltip*/ "0 - Vanilla SDR\n1 - Luma HDR (Vanilla+)", /*max value*/ 1},
      };
      shader_defines_data.append_range(game_shader_defines_data);
      assert(shader_defines_data.size() < MAX_SHADER_DEFINES); // Make sure there's room for at least one extra custom define to add for development (this isn't really relevant outside of development)

      // Define these according to the game's original technical details and the mod's implementation (see their declarations for more).
      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('1'); // Linear: the game lights in linear and the vanilla swapchain is written through an sRGB view (hardware encode), so the post chain values are linear.
      GetShaderDefineData(EARLY_DISPLAY_ENCODING_HASH).SetDefaultValue('0');  // Whether we do gamma correction and paper white scaling during post processing or we delay them until the final display composition pass
      GetShaderDefineData(VANILLA_ENCODING_TYPE_HASH).SetDefaultValue('0');   // What SDR transfer curve was the game using? Most modern games used sRGB in SDR
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('1');   // What SDR transfer curve to we want to emulate? This is relevant even if we work in linear space, as there can be a gamma mismatch on it
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('3');            // Separate: the mod draws the UI into Luma's UI texture (see OnDrawOrDispatch), for an independent UI paper white

      // Customize the cbuffers indexes here. They should be between 0 and 13 ("D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT - 1"),
      // set them to invalid values (e.g. -1) to not set them (they won't be uploaded to the GPU, and thus not usable in shaders). All their values need to be different if they are valid.
      // These will be automatically sent to the GPU for every shader pass the mod overrides.
      // Off: the mod applies the anisotropic filtering and the render scale's texture mip bias to the samplers itself (see "texture_filtering.h")
      enable_samplers_upgrade = false;
      luma_settings_cbuffer_index = 13;
      luma_data_cbuffer_index = 12; // Needed for debugging textures and having custom per pass data (including handling the final pass properly).
      luma_ui_cbuffer_index = -1;   // Optional, see "UI_DRAW_TYPE" (this is for type 1)

      default_luma_global_game_settings.HighlightsRolloffStrength = cb_luma_global_settings.GameSettings.HighlightsRolloffStrength = 1.f;
      default_luma_global_game_settings.HighlightsRolloffMode = cb_luma_global_settings.GameSettings.HighlightsRolloffMode = 1;
      default_luma_global_game_settings.VanillaHueRestore = cb_luma_global_settings.GameSettings.VanillaHueRestore = 1.f;
      default_luma_global_game_settings.BloomHDRRange = cb_luma_global_settings.GameSettings.BloomHDRRange = 0.f;
      default_luma_global_game_settings.BloomStrength = cb_luma_global_settings.GameSettings.BloomStrength = 1.f;
      default_luma_global_game_settings.EmissiveBoost = cb_luma_global_settings.GameSettings.EmissiveBoost = 2.f;
      default_luma_global_game_settings.SkyHighlightBoost = cb_luma_global_settings.GameSettings.SkyHighlightBoost = 4.f;
      default_luma_global_game_settings.FXHighlightBoost = cb_luma_global_settings.GameSettings.FXHighlightBoost = 3.f;
      default_luma_global_game_settings.BloomWideBlur = cb_luma_global_settings.GameSettings.BloomWideBlur = 0u;
      default_luma_global_game_settings.Dithering = cb_luma_global_settings.GameSettings.Dithering = 1.f;
      default_luma_global_game_settings.SDRTonemap = cb_luma_global_settings.GameSettings.SDRTonemap = 0.f;

      // The display composition: scRGB and HDR10 variants kept separately so switching back and forth stays reversible
      native_shaders_definitions.erase(CompileTimeStringHash("Display Composition"));
      native_shaders_definitions.emplace(CompileTimeStringHash("Display Composition"), ShaderDefinition{"Luma_Batman_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"BATMAN_HDR10_OUTPUT", "0"}}});
      native_shaders_definitions.emplace(CompileTimeStringHash("Batman Display Composition scRGB"), ShaderDefinition{"Luma_Batman_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"BATMAN_HDR10_OUTPUT", "0"}}});
      native_shaders_definitions.emplace(CompileTimeStringHash("Batman Display Composition HDR10"), ShaderDefinition{"Luma_Batman_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"BATMAN_HDR10_OUTPUT", "1"}}});
   }

   // Keeps Core's "Display Composition" slot pointing at the active HDR10 or scRGB variant (survives shader reloads and swapchain recreations)
   static void SyncDisplayCompositionShader(DeviceData& device_data)
   {
      auto& native_pixel_shaders = device_data.native_pixel_shaders;
      const std::unique_lock lock(s_mutex_shader_objects);
      const uint32_t desired_key = g_output_hdr10_active ? CompileTimeStringHash("Batman Display Composition HDR10") : CompileTimeStringHash("Batman Display Composition scRGB");
      const auto desired = native_pixel_shaders.find(desired_key);
      const auto composition = native_pixel_shaders.find(CompileTimeStringHash("Display Composition"));
      if (desired != native_pixel_shaders.end() && desired->second && composition != native_pixel_shaders.end() && composition->second.get() != desired->second.get())
      {
         composition->second = desired->second;
      }
   }

   // This needs to be overridden with your own "GameDeviceData" sub-class (destruction is automatically handled)
   void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      device_data.game = new BatmanTheTelltaleSeriesGameDeviceData;
   }

   void OnDestroyDeviceData(DeviceData& device_data) override
   {
      ConstantCapture::OnDestroyDevice();
      Game::OnDestroyDeviceData(device_data);
   }

   // Before the game creates its swapchain: pick its format (the first device decides, the swapchain can't change format later)
   void OnInitDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
#if LUMA_HAS_RECIPE_PROVIDERS
      // Both recipes declare cb13[7] (112 bytes), which fits both Release (7 rows) and Development (9 rows).
      constexpr uint32_t kRecipeSettingsElements = 7;
      static_assert(sizeof(CB::LumaGlobalSettingsPadded) >= kRecipeSettingsElements * sizeof(float4));

      // The tonemap recipe reads DisplayMode (.x), GameSettings.VanillaHueRestore (.y) and GameSettings.SDRTonemap (.z).
      constexpr size_t display_mode_offset = offsetof(CB::LumaGlobalSettings, DisplayMode);
      static_assert(display_mode_offset % sizeof(float4) == 0); // Recipe selects the x component.
      constexpr size_t hue_restore_offset = offsetof(CB::LumaGlobalSettings, GameSettings) + offsetof(CB::LumaGameSettings, VanillaHueRestore);
      static_assert(hue_restore_offset % sizeof(float4) == 4); // Recipe selects the y component.
      static_assert(hue_restore_offset / sizeof(float4) < kRecipeSettingsElements);
      constexpr size_t sdr_tonemap_offset = offsetof(CB::LumaGlobalSettings, GameSettings) + offsetof(CB::LumaGameSettings, SDRTonemap);
      static_assert(sdr_tonemap_offset == hue_restore_offset + 4); // Same row as VanillaHueRestore, the recipe reads the z component.
      dxp::PatchOptions options;
      options.SetEnv("display_mode_element", uint32_t(display_mode_offset / sizeof(float4)));
      options.SetEnv("game_settings_element", uint32_t(hue_restore_offset / sizeof(float4)));
      Patch::SetOptions(device_data, CompileTimeStringHash(kTonemapClipHDRRecipe), std::move(options));

      // The FX recipe reads DisplayMode (.x) and GameSettings.FXHighlightBoost (.w, same row as VanillaHueRestore/SDRTonemap).
      constexpr size_t fx_boost_offset = offsetof(CB::LumaGlobalSettings, GameSettings) + offsetof(CB::LumaGameSettings, FXHighlightBoost);
      static_assert(fx_boost_offset % sizeof(float4) == 12); // Recipe selects the w component.
      static_assert(fx_boost_offset / sizeof(float4) < kRecipeSettingsElements);
      dxp::PatchOptions fx_options;
      fx_options.SetEnv("display_mode_element", uint32_t(display_mode_offset / sizeof(float4)));
      fx_options.SetEnv("fx_boost_element", uint32_t(fx_boost_offset / sizeof(float4)));
      Patch::SetOptions(device_data, CompileTimeStringHash(kFXHighlightsHDRRecipe), std::move(fx_options));
#endif

      g_output_hdr10_active = IsAdapterOutputInHDR(native_device);
      swapchain_upgrade_type = g_output_hdr10_active ? SwapchainUpgradeType::HDR10 : SwapchainUpgradeType::scRGB;
   }

   // The HDR10 handling follows the format the swapchain really got (in case it was created before "OnInitDevice()" picked it, or the upgrade failed)
   void OnInitSwapchain(reshade::api::swapchain* swapchain) override
   {
      reshade::api::device* const device = swapchain->get_device();
      const reshade::api::resource_desc desc = device->get_resource_desc(swapchain->get_current_back_buffer());
      g_output_hdr10_active = desc.texture.format == reshade::api::format::r10g10b10a2_unorm;
      if (DeviceData* const device_data = device->get_private_data<DeviceData>())
         SyncDisplayCompositionShader(*device_data);
   }

   // Bypass DXP recipe clones when TONEMAP_TYPE == 0 ("Vanilla SDR") so all shader patches match the original game
   DrawOrDispatchOverrideType OnDrawOrDispatchCustomPipeline(ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, std::function<void()>* original_draw_dispatch_func) override
   {
      (void)device_data;
      (void)original_shader_hashes;
      (void)original_draw_dispatch_func;
      if (GetShaderDefineCompiledNumericalValue(tonemap_type_hash) == 0 && Shader::GetShaderOrigin(cmd_list_data, reshade::api::shader_stage::pixel) == Shader::CloneOrigin::Patch)
      {
         Shader::UsePipelineVariant(cmd_list_data, native_device_context, reshade::api::shader_stage::pixel, Shader::PipelineVariant::Original);
      }
      return DrawOrDispatchOverrideType::None;
   }

   // HDR10 output: the swapchain is 10 bit UNORM, which clips at 1 (SDR white), while the game composes its scene on it before the display composition
   // (which encodes the output) runs. Its draws on the swapchain go to a float texture of the same size instead, which the display composition reads
   // (bound at "hdr10_scene_slot"). The UI isn't affected by this. The float scene is cleared after every present.
   // UI separation: the game's grade (tonemap, grade or passthrough) marks the start of its UI, whose draws (to the scene or the swapchain) are then drawn on Luma's UI texture,
   // which the display composition blends with its own paper white. Returns true if the draw was replaced (by the redirect).
   bool TryDrawUIOnUITexture(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, const CommandListData& cmd_list_data, DeviceData& device_data, BatmanMotionVectors::DrawTargets& draw_targets, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, std::function<void()>* original_draw_dispatch_func)
   {
      (void)is_custom_pass;
      BatmanMotionVectors::CreatingOwnObjects creating_own_objects;
      if ((stages & reshade::api::shader_stage::all_graphics) == 0)
         return false;
      auto& game_device_data = GetGameDeviceData(device_data);

      // The UI draws after these. Batman: the SMAA neighborhood blend (0xA2F34C2E), not the tonemap: 3D scene draws (e.g. the opaque episode select backdrop 0xB15DACF2) still follow the tonemap.
      static const uint32_t ui_phase_start_pixel_shader_hashes[] = {0x70F2E90E, 0xF0D113B3, 0xB4511668, 0x0855D3C9, 0xF3B2850E, 0x588F0A7D, 0x71E80209, 0x1AF00D20, 0x2A9397C5, 0xF51A688D, 0x0A252228, 0x50D40DD5, 0xA2F34C2E};
      if (original_shader_hashes.Contains(0xD502A098, reshade::api::shader_stage::pixel))
      {
         game_device_data.mask_composite_drawn = true;
      }
      // Check whether the currently bound pixel shader matched the tonemap DXP recipe right after the mask composite.
      // Inspecting recipe_results directly avoids misclassifying other custom shaders (Bloom_Blur, Moon, Sky, AO, FX recipe) as a tonemap,
      // and still detects the tonemap when TONEMAP_TYPE == 0 swapped the clone back to the original shader.
      bool starts_ui_phase = false;
#if LUMA_HAS_RECIPE_PROVIDERS
      if (game_device_data.mask_composite_drawn && !game_device_data.ui_phase && cmd_list_data.pipeline_state_custom_pixel_shader.handle != 0 && cmd_list_data.custom_pixel_pipeline.patch_data)
      {
         constexpr uint32_t tonemap_recipe_hash = CompileTimeStringHash(kTonemapClipHDRRecipe);
         for (const auto& result : cmd_list_data.custom_pixel_pipeline.patch_data->recipe_results)
         {
            if (result && result->recipe_hash == tonemap_recipe_hash)
            {
               starts_ui_phase = true;
               break;
            }
         }
      }
#endif
      if (!starts_ui_phase)
      {
         for (const uint32_t hash : ui_phase_start_pixel_shader_hashes)
         {
            if (original_shader_hashes.Contains(hash, reshade::api::shader_stage::pixel))
            {
               starts_ui_phase = true;
               break;
            }
         }
      }
      if (starts_ui_phase)
      {
         game_device_data.ui_scene_resource.reset();
         game_device_data.ui_scene_resource = draw_targets.Color0Resource(native_device_context); // a new reference (the struct owns its own)
         game_device_data.ui_phase = true;
         return false; // The grade itself isn't redirected
      }

      // The final pass (copies the scene to the swapchain) isn't UI
      if (!game_device_data.ui_phase || !original_draw_dispatch_func || !device_data.ui_texture_rtv || GetShaderDefineCompiledNumericalValue(UI_DRAW_TYPE_HASH) < 3 || original_shader_hashes.Contains(0xB63CFF4E, reshade::api::shader_stage::pixel))
         return false;

      // The game's targets (owned by "draw_targets")
      const auto& targets = draw_targets.Targets(native_device_context);
      if (!targets.rtvs[0])
         return false;

      // UI draws target the scene (the grade's target, or the float HDR10 scene) or the swapchain
      ID3D11Resource* const target_resource = draw_targets.Color0Resource(native_device_context);
      if (!target_resource)
         return false;
      bool is_ui_target = target_resource == game_device_data.ui_scene_resource.get();
      if (!is_ui_target && game_device_data.hdr10_scene_texture)
         is_ui_target = target_resource == static_cast<ID3D11Resource*>(game_device_data.hdr10_scene_texture.get());
      if (!is_ui_target)
         is_ui_target = IsBackBuffer(device_data, game_device_data, target_resource);
      if (!is_ui_target)
         return false;

      // Patched blend state (RT0 only): the UI texture gets its alpha from the blend, so it keeps the coverage of the UI
      ComPtr<ID3D11BlendState> blend_state;
      FLOAT blend_factor[4] = {};
      UINT sample_mask = 0;
      native_device_context->OMGetBlendState(blend_state.put(), blend_factor, &sample_mask);
      auto blend_it = game_device_data.ui_blend_states.find(blend_state.get());
      if (blend_it == game_device_data.ui_blend_states.end())
      {
         D3D11_BLEND_DESC desc = {};
         if (blend_state)
         {
            blend_state->GetDesc(&desc);
         }
         else
         {
            // The default blend state: no blending, all the channels written
            for (D3D11_RENDER_TARGET_BLEND_DESC& rt_desc : desc.RenderTarget)
               rt_desc.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
         }

         // Without independent blending D3D11 applies RT0's blend to every target, so the patch below would leak onto the other targets
         if (!desc.IndependentBlendEnable)
         {
            for (UINT i = 1; i < 8; i++)
               desc.RenderTarget[i] = desc.RenderTarget[0];
            desc.IndependentBlendEnable = TRUE;
         }

         D3D11_RENDER_TARGET_BLEND_DESC& rt = desc.RenderTarget[0];
         BatmanTheTelltaleSeriesGameDeviceData::UIBlendState entry;
         entry.original = blend_state;
         if (rt.BlendEnable)
         {
            // Additive UI keeps its alpha (so it doesn't leak into the coverage), the other blends write their alpha with the usual over operator
            if (rt.DestBlend == D3D11_BLEND_ONE)
            {
               rt.SrcBlendAlpha = D3D11_BLEND_ZERO;
               rt.DestBlendAlpha = D3D11_BLEND_ONE;
            }
            else
            {
               rt.SrcBlendAlpha = D3D11_BLEND_ONE;
               rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
            }
            rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
            if (rt.RenderTargetWriteMask & (D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE))
               rt.RenderTargetWriteMask = static_cast<UINT8>(rt.RenderTargetWriteMask | D3D11_COLOR_WRITE_ENABLE_ALPHA);
         }
         else if (rt.RenderTargetWriteMask & (D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE))
         {
            // Opaque UI with color writes: write alpha as one (from the blend factor) so depth/stencil-only UI draws don't stamp opaque alpha
            rt.BlendEnable = TRUE;
            rt.SrcBlend = D3D11_BLEND_ONE;
            rt.DestBlend = D3D11_BLEND_ZERO;
            rt.BlendOp = D3D11_BLEND_OP_ADD;
            rt.SrcBlendAlpha = D3D11_BLEND_BLEND_FACTOR;
            rt.DestBlendAlpha = D3D11_BLEND_ZERO;
            rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
            rt.RenderTargetWriteMask = static_cast<UINT8>(rt.RenderTargetWriteMask | D3D11_COLOR_WRITE_ENABLE_ALPHA);
            entry.sets_blend_factor = true;
         }
         if (FAILED(native_device->CreateBlendState(&desc, entry.patched.put())))
            return false;
         blend_it = game_device_data.ui_blend_states.emplace(blend_state.get(), std::move(entry)).first;
      }
      const BatmanTheTelltaleSeriesGameDeviceData::UIBlendState& ui_blend = blend_it->second;
      const FLOAT ui_blend_factor[4] = {1.f, 1.f, 1.f, 1.f};

      // Redirect RT0 to the UI texture (the other targets and the depth are kept as the game set them)
      ID3D11RenderTargetView* ui_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
      std::copy(std::begin(targets.rtvs), std::end(targets.rtvs), ui_rtvs);
      ui_rtvs[0] = device_data.ui_texture_rtv.get();
      native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, ui_rtvs, targets.dsv);
      native_device_context->OMSetBlendState(ui_blend.patched.get(), ui_blend.sets_blend_factor ? ui_blend_factor : blend_factor, sample_mask);

      (*original_draw_dispatch_func)();

      // Back to the game's state
      native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets.rtvs, targets.dsv);
      native_device_context->OMSetBlendState(blend_state.get(), blend_factor, sample_mask);
      return true;
   }

   // Copies the skinned vertices the skinning compute shader is about to overwrite (u0, still last frame's) into a buffer kept per u0
   void CopySkinnedPreviousVertices(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceData& device_data)
   {
      BatmanMotionVectors::CreatingOwnObjects creating_own_objects;
      auto& game_device_data = GetGameDeviceData(device_data);
      game_device_data.DrainDestroyedSkinnedBuffers();
      const uint32_t frame = cb_luma_global_settings.FrameIndex;
      g_skin_dispatches_frame++;

      ComPtr<ID3D11UnorderedAccessView> uav;
      ComPtr<ID3D11ShaderResourceView> srv;
      native_device_context->CSGetUnorderedAccessViews(0, 1, uav.put());
      native_device_context->CSGetShaderResources(1, 1, srv.put());
      ComPtr<ID3D11Resource> u0_resource;
      ComPtr<ID3D11Resource> t1_resource;
      if (uav)
         uav->GetResource(u0_resource.put());
      if (srv)
         srv->GetResource(t1_resource.put());
      ComPtr<ID3D11Buffer> u0_buffer;
      if (!u0_resource || FAILED(u0_resource->QueryInterface(IID_PPV_ARGS(u0_buffer.put()))) || !u0_buffer)
         return;

      D3D11_BUFFER_DESC desc = {};
      u0_buffer->GetDesc(&desc);

      auto [it, inserted] = game_device_data.skinned_previous.try_emplace(u0_buffer.get());
      BatmanTheTelltaleSeriesGameDeviceData::SkinnedPrevious& entry = it->second;
      if (!inserted && entry.previous && entry.source == t1_resource.get() && entry.byte_width == desc.ByteWidth && entry.last_frame == frame)
      {
         // Same buffer + source dispatched again this frame: keep the snapshot captured before the first dispatch
         if (entry.previous_valid)
            g_skin_prev_valid_frame++;
         else
            g_skin_prev_invalid_frame++;
         return;
      }
      bool valid = !inserted && entry.previous && entry.source == t1_resource.get() && entry.byte_width == desc.ByteWidth && entry.last_frame == frame - 1;

      if (!entry.previous || entry.byte_width != desc.ByteWidth)
      {
         D3D11_BUFFER_DESC previous_desc = desc;
         previous_desc.Usage = D3D11_USAGE_DEFAULT;
         previous_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_SHADER_RESOURCE;
         previous_desc.CPUAccessFlags = 0;
         previous_desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
         previous_desc.StructureByteStride = 0;
         entry.previous.reset();
         if (FAILED(native_device->CreateBuffer(&previous_desc, nullptr, entry.previous.put())))
            return;
         valid = false;
      }

      native_device_context->CopyResource(entry.previous.get(), u0_buffer.get());

      entry.previous_valid = valid;
      entry.source = t1_resource.get();
      entry.byte_width = desc.ByteWidth;
      entry.last_frame = frame;
      if (valid)
         g_skin_prev_valid_frame++;
      else
         g_skin_prev_invalid_frame++;
   }

   DrawOrDispatchOverrideType OnDrawOrDispatch(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func) override
   {
      const BatmanPerf::Scope perf_total(BatmanPerf::DrawTotal);
      BatmanPerf::CountDraw();
      // Motion vectors stage a: records the scene draws' vertex constants (reads only, see "constant_capture.h")
      {
         const BatmanPerf::Scope perf(BatmanPerf::Capture);
         ConstantCapture::OnDrawOrDispatch(original_shader_hashes);
      }
      // Moon & Sky Highlights: the bloom prefilter ran, so the draws after it are after the bloom (see "UpdateLumaInstanceDataCB()")
      if (original_shader_hashes.Contains(0x82CC606A, reshade::api::shader_stage::pixel))
         GetGameDeviceData(device_data).prefilter_ran_this_frame = true;
      // Before any early return below: the skinning dispatch's previous frame copy is taken before the dispatch runs (the dispatch itself isn't changed)
      if (original_shader_hashes.Contains(0xCA3E1CA3, reshade::api::shader_stage::compute))
         CopySkinnedPreviousVertices(native_device, native_device_context, device_data);

      // The game's output merger state of this draw: queried once, shared by the UI redirect, the HDR10 check and the motion vectors (until the targets change)
      BatmanMotionVectors::DrawTargets draw_targets;
      bool ui_drawn = false;
      {
         const BatmanPerf::Scope perf(BatmanPerf::UI);
         ui_drawn = TryDrawUIOnUITexture(native_device, native_device_context, cmd_list_data, device_data, draw_targets, stages, original_shader_hashes, is_custom_pass, original_draw_dispatch_func);
      }
      if (ui_drawn)
         return DrawOrDispatchOverrideType::Replaced;

      if (!g_output_hdr10_active || !original_draw_dispatch_func || (stages & reshade::api::shader_stage::all_graphics) == 0)
         return OnDrawOrDispatchBatman(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func, draw_targets);

      const auto& targets = draw_targets.Targets(native_device_context);
      bool targeting_swapchain = false;
      ComPtr<ID3D11Texture2D> back_buffer;
      if (targets.rtvs[0])
      {
         ID3D11Resource* const render_target = draw_targets.Color0Resource(native_device_context);
         targeting_swapchain = render_target && IsBackBuffer(device_data, GetGameDeviceData(device_data), render_target);
         if (targeting_swapchain)
            render_target->QueryInterface(IID_PPV_ARGS(back_buffer.put()));
      }

      DrawOrDispatchOverrideType result;
      ID3D11RenderTargetView* const scene_rtv = targeting_swapchain && back_buffer ? GetHDR10SceneRTV(native_device, device_data, back_buffer.get()) : nullptr;
      if (!scene_rtv)
      {
         result = OnDrawOrDispatchBatman(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func, draw_targets);
      }
      else
      {
         // The float scene can't be bound as a resource while it's drawn on
         ID3D11ShaderResourceView* const null_srv = nullptr;
         native_device_context->PSSetShaderResources(hdr10_scene_slot, 1, &null_srv);
         ID3D11RenderTargetView* redirected_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
         std::copy(std::begin(targets.rtvs), std::end(targets.rtvs), redirected_rtvs);
         redirected_rtvs[0] = scene_rtv;
         native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, redirected_rtvs, targets.dsv);

         // The bound targets are the redirected ones now: a new DrawTargets describes them (the shared one keeps the game's, for the restore below)
         BatmanMotionVectors::DrawTargets redirected_targets;
         result = OnDrawOrDispatchBatman(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func, redirected_targets);
         if (result == DrawOrDispatchOverrideType::None)
         {
            // What the core does before the draws it lets through (see "OnDraw_Custom()")
            if (is_custom_pass && !updated_cbuffers)
            {
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaSettings);
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaData);
               updated_cbuffers = true;
            }
            (*original_draw_dispatch_func)();
            result = DrawOrDispatchOverrideType::Replaced;
         }

         // Back to the game's render targets, and the float scene to the composition
         native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets.rtvs, targets.dsv);
         ID3D11ShaderResourceView* const scene_srv = GetGameDeviceData(device_data).hdr10_scene_srv.get();
         native_device_context->PSSetShaderResources(hdr10_scene_slot, 1, &scene_srv);

         // Keep the display composition shader synchronized after shader reloads
         SyncDisplayCompositionShader(device_data);
      }
      return result;
   }

   // The float scene for the HDR10 output (see "OnDrawOrDispatch()"), (re)created at the swapchain's size.
   // No lock is held across the D3D creations: they are made first, then stored under "resources_mutex".
   ID3D11RenderTargetView* GetHDR10SceneRTV(ID3D11Device* native_device, DeviceData& device_data, ID3D11Texture2D* back_buffer)
   {
      BatmanMotionVectors::CreatingOwnObjects creating_own_objects;
      auto& game_device_data = GetGameDeviceData(device_data);
      D3D11_TEXTURE2D_DESC back_buffer_desc;
      back_buffer->GetDesc(&back_buffer_desc);
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         if (game_device_data.hdr10_scene_texture)
         {
            D3D11_TEXTURE2D_DESC desc;
            game_device_data.hdr10_scene_texture->GetDesc(&desc);
            if (desc.Width == back_buffer_desc.Width && desc.Height == back_buffer_desc.Height)
               return game_device_data.hdr10_scene_rtv.get();
            game_device_data.hdr10_scene_rtv.reset();
            game_device_data.hdr10_scene_srv.reset();
            game_device_data.hdr10_scene_texture.reset();
         }
      }
      D3D11_TEXTURE2D_DESC desc = {};
      desc.Width = back_buffer_desc.Width;
      desc.Height = back_buffer_desc.Height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; // As the scRGB swapchain
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11RenderTargetView> rtv;
      ComPtr<ID3D11ShaderResourceView> srv;
      if (FAILED(native_device->CreateTexture2D(&desc, nullptr, texture.put())) || FAILED(native_device->CreateRenderTargetView(texture.get(), nullptr, rtv.put())) || FAILED(native_device->CreateShaderResourceView(texture.get(), nullptr, srv.put())))
         return nullptr;
      const std::lock_guard lock(game_device_data.resources_mutex);
      game_device_data.hdr10_scene_texture = texture;
      game_device_data.hdr10_scene_rtv = rtv;
      game_device_data.hdr10_scene_srv = srv;
      return game_device_data.hdr10_scene_rtv.get();
   }

   // RCAS's SRV-bindable copy of the scene, recreated on a size or format change. Returns false if it can't be created.
   bool PrepareRCASSource(ID3D11Device* native_device, BatmanTheTelltaleSeriesGameDeviceData& game_device_data, const D3D11_TEXTURE2D_DESC& scene_desc)
   {
      BatmanMotionVectors::CreatingOwnObjects creating_own_objects;
      if (game_device_data.rcas_source_texture && game_device_data.rcas_source_srv)
      {
         D3D11_TEXTURE2D_DESC copy_desc = {};
         game_device_data.rcas_source_texture->GetDesc(&copy_desc);
         if (copy_desc.Width == scene_desc.Width && copy_desc.Height == scene_desc.Height && copy_desc.Format == scene_desc.Format)
            return true;
      }
      game_device_data.rcas_source_srv.reset();
      game_device_data.rcas_source_texture.reset();
      D3D11_TEXTURE2D_DESC copy_desc = scene_desc;
      copy_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      copy_desc.MiscFlags = 0;
      copy_desc.CPUAccessFlags = 0;
      copy_desc.Usage = D3D11_USAGE_DEFAULT;
      if (FAILED(native_device->CreateTexture2D(&copy_desc, nullptr, game_device_data.rcas_source_texture.put())) || FAILED(native_device->CreateShaderResourceView(game_device_data.rcas_source_texture.get(), nullptr, game_device_data.rcas_source_srv.put())))
      {
         game_device_data.rcas_source_srv.reset();
         game_device_data.rcas_source_texture.reset();
         return false;
      }
      return true;
   }

   // Render scale: makes "buffer" ready to stretch: a same desc copy of "resource" (recreated when the resource's size or format change) with an SRV of "srv_format".
   // Returns false (logged once per buffer) if the resource can't be copied and read (multisampled, array, a format without that view).
   static bool PrepareRenderScaleStretchBuffer(ID3D11Device* native_device, ID3D11Resource* resource, DXGI_FORMAT srv_format, RenderScaleStretchBuffer& buffer, const char* name)
   {
      ComPtr<ID3D11Texture2D> texture;
      if (!resource || FAILED(resource->QueryInterface(IID_PPV_ARGS(texture.put()))))
         return false;
      D3D11_TEXTURE2D_DESC desc = {};
      texture->GetDesc(&desc);
      auto skip = [&](const char* why)
      {
         buffer.temp.reset();
         buffer.temp_srv.reset();
         if (!std::exchange(buffer.skip_logged, true))
            BatmanMotionVectors::LogOnce(reshade::log::level::warning, std::format("Batman: render scale, the {} buffer isn't stretched ({})", name, why));
         return false;
      };
      if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1)
         return skip("multisampled or an array");
      if (buffer.temp && buffer.temp_srv && buffer.temp_srv_format == srv_format)
      {
         const D3D11_TEXTURE2D_DESC& old_desc = buffer.temp_source_desc;
         if (old_desc.Width == desc.Width && old_desc.Height == desc.Height && old_desc.Format == desc.Format && old_desc.MipLevels == desc.MipLevels)
            return true;
      }
      buffer.temp.reset();
      buffer.temp_srv.reset();
      D3D11_TEXTURE2D_DESC temp_desc = desc;
      temp_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      temp_desc.MiscFlags = 0;
      temp_desc.CPUAccessFlags = 0;
      temp_desc.Usage = D3D11_USAGE_DEFAULT;
      D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
      srv_desc.Format = srv_format;
      srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      srv_desc.Texture2D.MostDetailedMip = 0;
      srv_desc.Texture2D.MipLevels = 1;
      if (FAILED(native_device->CreateTexture2D(&temp_desc, nullptr, buffer.temp.put())) || FAILED(native_device->CreateShaderResourceView(buffer.temp.get(), &srv_desc, buffer.temp_srv.put())))
         return skip("no copy or SRV for its format");
      buffer.temp_source_desc = desc;
      buffer.temp_srv_format = srv_format;
      return true;
   }

   // Render scale: after the upscaler, the render size buffers the later passes read (the bloom's glow mask, the depth of field's and the menu backdrop's linear depth and packed depth / AO,
   // the scene depth of the 3D UI) are stretched in place from their top left sub-rect to the full texture, point sampled: each is copied to a cached temp, then a full size pass draws the temp
   // back into it (the depth with the depth comparison "always", the stencil untouched). The sub-rect of an output size buffer is the render size, of the AO's own buffers the same ratio of its size.
   // A buffer that can't be stretched is skipped (logged once). Runs only with the render scale active.
   void StretchRenderScaleBuffers(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceData& device_data, BatmanTheTelltaleSeriesGameDeviceData& game_device_data)
   {
      // The draws below are not pre-upscaler ones (they must not be scaled or captured by "OnDrawOrDispatchBatman()")
      g_pre_upscaler_phase = false;
      ID3D11VertexShader* const copy_vs = device_data.native_vertex_shaders[CompileTimeStringHash("Copy VS")].get();
      ID3D11PixelShader* const color_ps = device_data.native_pixel_shaders[CompileTimeStringHash("Batman Render Scale Stretch Color")].get();
      ID3D11PixelShader* const depth_ps = device_data.native_pixel_shaders[CompileTimeStringHash("Batman Render Scale Stretch Depth")].get();
      if (!copy_vs || !color_ps || !depth_ps || !device_data.default_blend_state)
         return;
      if (!game_device_data.rs_stretch_constants)
      {
         D3D11_BUFFER_DESC cb_desc = {};
         cb_desc.ByteWidth = 16;
         cb_desc.Usage = D3D11_USAGE_DEFAULT;
         cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
         if (FAILED(native_device->CreateBuffer(&cb_desc, nullptr, game_device_data.rs_stretch_constants.put())))
            return;
      }
      if (!game_device_data.rs_stretch_depth_state)
      {
         D3D11_DEPTH_STENCIL_DESC dss_desc = {};
         dss_desc.DepthEnable = TRUE;
         dss_desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
         dss_desc.DepthFunc = D3D11_COMPARISON_ALWAYS;
         dss_desc.StencilEnable = FALSE;
         if (FAILED(native_device->CreateDepthStencilState(&dss_desc, game_device_data.rs_stretch_depth_state.put())))
            return;
      }

      struct Job
      {
         RenderScaleStretchBuffer* buffer;
         ComPtr<ID3D11Resource> resource;
         bool depth;
      };
      std::vector<Job> jobs;

      // The colour buffers drawn on the game's own RTVs: the linear depth and the AO blur's target (their RTV format is the SRV format of the copy)
      auto add_rtv_job = [&](ComPtr<ID3D11RenderTargetView>& rtv, RenderScaleStretchBuffer& buffer, const char* name)
      {
         if (!rtv)
            return;
         D3D11_RENDER_TARGET_VIEW_DESC rtv_desc = {};
         rtv->GetDesc(&rtv_desc);
         ComPtr<ID3D11Resource> resource;
         rtv->GetResource(resource.put());
         ComPtr<ID3D11Texture2D> texture;
         if (!resource || rtv_desc.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || FAILED(resource->QueryInterface(IID_PPV_ARGS(texture.put()))))
            return;
         D3D11_TEXTURE2D_DESC desc = {};
         texture->GetDesc(&desc);
         if (!PrepareRenderScaleStretchBuffer(native_device, resource.get(), rtv_desc.Format != DXGI_FORMAT_UNKNOWN ? rtv_desc.Format : desc.Format, buffer, name))
            return;
         buffer.source = resource;
         buffer.rtv = rtv;
         jobs.push_back({&buffer, resource, false});
      };
      add_rtv_job(game_device_data.rs_linear_depth_rtv, game_device_data.rs_stretch_linear_depth, "linear depth");
      add_rtv_job(game_device_data.rs_ao_rtv, game_device_data.rs_stretch_ao, "AO");
      add_rtv_job(game_device_data.rs_prepass_rtv, game_device_data.rs_stretch_prepass, "depth prepass");

      // The glow mask: the SRV the bloom prefilter reads, drawn on through an RTV of its resource
      if (game_device_data.emissive_mask_srv)
      {
         D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
         game_device_data.emissive_mask_srv->GetDesc(&srv_desc);
         ComPtr<ID3D11Resource> resource;
         game_device_data.emissive_mask_srv->GetResource(resource.put());
         RenderScaleStretchBuffer& buffer = game_device_data.rs_stretch_glow;
         if (resource && srv_desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D && PrepareRenderScaleStretchBuffer(native_device, resource.get(), srv_desc.Format, buffer, "glow mask"))
         {
            if (buffer.source.get() != resource.get() || !buffer.rtv)
            {
               buffer.rtv.reset();
               D3D11_RENDER_TARGET_VIEW_DESC rtv_desc = {};
               rtv_desc.Format = srv_desc.Format;
               rtv_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
               if (FAILED(native_device->CreateRenderTargetView(resource.get(), &rtv_desc, buffer.rtv.put())))
               {
                  buffer.temp.reset();
                  buffer.temp_srv.reset();
                  if (!std::exchange(buffer.skip_logged, true))
                     BatmanMotionVectors::LogOnce(reshade::log::level::warning, "Batman: render scale, the glow mask buffer isn't stretched (no RTV for its format)");
               }
            }
            if (buffer.rtv)
            {
               buffer.source = resource;
               jobs.push_back({&buffer, resource, false});
            }
         }
      }

      // The scene depth (this frame's, remembered above): read as depth or stencil-less colour through the copy, written through a DSV of the same family
      if (game_device_data.scene_depth_resource)
      {
         ComPtr<ID3D11Texture2D> texture;
         D3D11_TEXTURE2D_DESC desc = {};
         if (SUCCEEDED(game_device_data.scene_depth_resource->QueryInterface(IID_PPV_ARGS(texture.put()))))
            texture->GetDesc(&desc);
         DXGI_FORMAT dsv_format = DXGI_FORMAT_UNKNOWN;
         DXGI_FORMAT srv_format = DXGI_FORMAT_UNKNOWN;
         switch (desc.Format)
         {
         case DXGI_FORMAT_R32G8X24_TYPELESS:
         case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            dsv_format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
            srv_format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
            break;
         case DXGI_FORMAT_R24G8_TYPELESS:
         case DXGI_FORMAT_D24_UNORM_S8_UINT:
            dsv_format = DXGI_FORMAT_D24_UNORM_S8_UINT;
            srv_format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            break;
         case DXGI_FORMAT_R32_TYPELESS:
         case DXGI_FORMAT_D32_FLOAT:
            dsv_format = DXGI_FORMAT_D32_FLOAT;
            srv_format = DXGI_FORMAT_R32_FLOAT;
            break;
         case DXGI_FORMAT_R16_TYPELESS:
         case DXGI_FORMAT_D16_UNORM:
            dsv_format = DXGI_FORMAT_D16_UNORM;
            srv_format = DXGI_FORMAT_R16_UNORM;
            break;
         default:
            break;
         }
         RenderScaleStretchBuffer& buffer = game_device_data.rs_stretch_depth;
         if (dsv_format == DXGI_FORMAT_UNKNOWN)
         {
            if (!std::exchange(buffer.skip_logged, true))
               BatmanMotionVectors::LogOnce(reshade::log::level::warning, std::format("Batman: render scale, the scene depth isn't stretched (format {})", uint32_t(desc.Format)));
         }
         else if (PrepareRenderScaleStretchBuffer(native_device, game_device_data.scene_depth_resource.get(), srv_format, buffer, "scene depth"))
         {
            if (buffer.source.get() != game_device_data.scene_depth_resource.get() || !buffer.dsv)
            {
               buffer.dsv.reset();
               D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc = {};
               dsv_desc.Format = dsv_format;
               dsv_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
               if (FAILED(native_device->CreateDepthStencilView(game_device_data.scene_depth_resource.get(), &dsv_desc, buffer.dsv.put())))
               {
                  buffer.temp.reset();
                  buffer.temp_srv.reset();
                  if (!std::exchange(buffer.skip_logged, true))
                     BatmanMotionVectors::LogOnce(reshade::log::level::warning, "Batman: render scale, the scene depth isn't stretched (no DSV)");
               }
            }
            if (buffer.dsv)
            {
               buffer.source = game_device_data.scene_depth_resource;
               jobs.push_back({&buffer, game_device_data.scene_depth_resource, true});
            }
         }
      }
      if (jobs.empty())
         return;

      // The copies first (every pass below reads the buffers as they were), then the stretch passes
      for (const Job& job : jobs)
         native_device_context->CopyResource(job.buffer->temp.get(), job.resource.get());

      DrawStateStack<DrawStateStackType::FullGraphics> draw_state_stack;
      draw_state_stack.Cache(native_device_context, device_data.uav_max_count);

      native_device_context->RSSetScissorRects(0, nullptr);
      native_device_context->RSSetState(nullptr);
      native_device_context->IASetInputLayout(nullptr);
      native_device_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      const FLOAT blend_factor[4] = {1.f, 1.f, 1.f, 1.f};
      native_device_context->OMSetBlendState(device_data.default_blend_state.get(), blend_factor, 0xFFFFFFFF);
      native_device_context->VSSetShader(copy_vs, nullptr, 0);
      ID3D11Buffer* const constants = game_device_data.rs_stretch_constants.get();
      native_device_context->PSSetConstantBuffers(0, 1, &constants);

      for (const Job& job : jobs)
      {
         ComPtr<ID3D11Texture2D> texture;
         job.resource->QueryInterface(IID_PPV_ARGS(texture.put()));
         D3D11_TEXTURE2D_DESC desc = {};
         texture->GetDesc(&desc);
         const UINT extent_x = (std::min)(RenderScaledExtent(desc.Width, g_render_scale_x), desc.Width);
         const UINT extent_y = (std::min)(RenderScaledExtent(desc.Height, g_render_scale_y), desc.Height);
         const float values[4] = {float(extent_x) / float(desc.Width), float(extent_y) / float(desc.Height), float(extent_x), float(extent_y)};
         native_device_context->UpdateSubresource(constants, 0, nullptr, values, 0, 0);

         D3D11_VIEWPORT viewport = {};
         viewport.Width = float(desc.Width);
         viewport.Height = float(desc.Height);
         viewport.MinDepth = 0.f;
         viewport.MaxDepth = 1.f;
         native_device_context->RSSetViewports(1, &viewport);
         // The render target first: the game may still have this resource bound as an SRV (the runtime unbinds it), the stack puts it back
         if (job.depth)
         {
            native_device_context->OMSetDepthStencilState(game_device_data.rs_stretch_depth_state.get(), 0);
            native_device_context->OMSetRenderTargets(0, nullptr, job.buffer->dsv.get());
            native_device_context->PSSetShader(depth_ps, nullptr, 0);
         }
         else
         {
            native_device_context->OMSetDepthStencilState(device_data.default_depth_stencil_state.get(), 0);
            ID3D11RenderTargetView* const rtv = job.buffer->rtv.get();
            native_device_context->OMSetRenderTargets(1, &rtv, nullptr);
            native_device_context->PSSetShader(color_ps, nullptr, 0);
         }
         ID3D11ShaderResourceView* const srvs[2] = {job.buffer->temp_srv.get(), nullptr};
         native_device_context->PSSetShaderResources(0, 2, srvs);
         native_device_context->Draw(4, 0);
      }

      draw_state_stack.Restore(native_device_context);
   }

   // DLSS in place of the game's anti-aliasing, at the first bloom prefilter draw (0x82CC606A) of a frame, before it runs. The input is the scene the prefilter reads (its t0:
   // linear, R16G16B16A16_FLOAT, output size, single sampled), with the motion vectors of this frame's scene draws ("batman.mv": unjittered, UV space, see "motion_vectors.h")
   // and the depth of the scene draws (the scene DSV). The output is copied back into the scene, which the prefilter then reads, and RCAS sharpens it.
   // Returns false, with the scene left as it is, if SR isn't on, isn't ready, or didn't draw.
   bool TryDrawDLSS(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceData& device_data, BatmanTheTelltaleSeriesGameDeviceData& game_device_data, const char*& fail_reason)
   {
      fail_reason = "SR off, not ready or not usable";
      BatmanMotionVectors::CreatingOwnObjects creating_own_objects;
      if (device_data.sr_type == SR::Type::None || device_data.sr_suppressed)
         return false;
      const auto sr_implementation_it = sr_implementations.find(device_data.sr_type);
      if (sr_implementation_it == sr_implementations.end() || !sr_implementation_it->second)
         return false;
      SR::SuperResolutionImpl* sr_implementation = sr_implementation_it->second.get();
      auto* sr_instance_data = device_data.GetSRInstanceData();
      if (!sr_instance_data || !sr_implementation->IsReady(sr_instance_data))
         return false;

      // The motion vectors of this frame (none if no scene draw was drawn yet)
      if (BatmanMotionVectors::g_drawn_frame == 0 || !game_device_data.batman_mv.texture || !game_device_data.batman_mv.srv)
      {
         BatmanMotionVectors::LogOnce(reshade::log::level::warning, "Batman: DLSS skipped, no scene draw with mod motion vectors this frame");
         fail_reason = "no scene draw with motion vectors";
         return false;
      }

      // The scene: t0 of the bloom prefilter
      ComPtr<ID3D11ShaderResourceView> srv_scene;
      native_device_context->PSGetShaderResources(0, 1, srv_scene.put());
      fail_reason = "scene texture not found";
      if (!srv_scene)
         return false;
      ComPtr<ID3D11Resource> scene_resource;
      srv_scene->GetResource(scene_resource.put());
      ComPtr<ID3D11Texture2D> scene_texture;
      if (scene_resource)
         scene_resource->QueryInterface(IID_PPV_ARGS(scene_texture.put()));
      if (!scene_texture)
         return false;

      // The depth of this frame's scene draws (see "OnDrawOrDispatchBatman()")
      ComPtr<ID3D11Texture2D> depth_texture;
      // (the main view's; when no scene draw bound the kept main depth, the last scene draw's of any view: the main view changed its depth)
      {
         ID3D11Resource* const frame_depth = game_device_data.scene_depth_frame_resource ? game_device_data.scene_depth_frame_resource.get() : game_device_data.scene_depth_any_frame.get();
         if (frame_depth)
            frame_depth->QueryInterface(IID_PPV_ARGS(depth_texture.put()));
      }
      fail_reason = "scene depth not found";
      if (!depth_texture)
         return false;

      D3D11_TEXTURE2D_DESC scene_desc = {};
      scene_texture->GetDesc(&scene_desc);
      D3D11_TEXTURE2D_DESC depth_desc = {};
      depth_texture->GetDesc(&depth_desc);
      const UINT output_width = UINT(device_data.output_resolution.x + 0.5f);
      const UINT output_height = UINT(device_data.output_resolution.y + 0.5f);
      fail_reason = "scene or depth size / format mismatch";
      if (scene_desc.Width != output_width || scene_desc.Height != output_height || scene_desc.SampleDesc.Count != 1 || scene_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT)
         return false;
      if (depth_desc.Width != output_width || depth_desc.Height != output_height || depth_desc.SampleDesc.Count != 1)
         return false;
      if (output_width < sr_instance_data->min_resolution || output_height < sr_instance_data->min_resolution)
         return false;

      // Failed draws reset the history of the next one
      auto fail = [&game_device_data, &fail_reason](const char* reason)
      { game_device_data.dlss_reset = true; fail_reason = reason; return false; };

      // DLSS writes to a copy with UAV support (the scene is only a render target and a shader resource), copied back to the scene after
      bool recreate_output = !game_device_data.dlss_output_texture;
      if (!recreate_output)
      {
         D3D11_TEXTURE2D_DESC copy_desc = {};
         game_device_data.dlss_output_texture->GetDesc(&copy_desc);
         recreate_output = copy_desc.Width != scene_desc.Width || copy_desc.Height != scene_desc.Height || copy_desc.Format != scene_desc.Format;
      }
      if (recreate_output)
      {
         game_device_data.dlss_output_texture.reset();
         D3D11_TEXTURE2D_DESC copy_desc = scene_desc;
         copy_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
         copy_desc.MiscFlags = 0;
         copy_desc.CPUAccessFlags = 0;
         copy_desc.Usage = D3D11_USAGE_DEFAULT;
         if (FAILED(native_device->CreateTexture2D(&copy_desc, nullptr, game_device_data.dlss_output_texture.put())))
            return fail("output texture creation failed");
      }

      // The depth stays for the next frames: the render scale shrinks the depth only draws that bind it before this frame's scene draws (see "OnDrawOrDispatchBatman()")
      game_device_data.scene_depth_resource = game_device_data.scene_depth_frame_resource ? game_device_data.scene_depth_frame_resource : game_device_data.scene_depth_any_frame;

      // The scene's size: the render size while the render scale is active (see "OnPresent()"), else the output size. The textures stay at the output size.
      const bool render_scale_active = g_render_scale_active;
      const UINT render_width = render_scale_active ? (std::min)(g_render_width, scene_desc.Width) : scene_desc.Width;
      const UINT render_height = render_scale_active ? (std::min)(g_render_height, scene_desc.Height) : scene_desc.Height;

      const bool reset = game_device_data.dlss_reset || game_device_data.dlss_output_width != scene_desc.Width || game_device_data.dlss_output_height != scene_desc.Height || game_device_data.dlss_sr_type != device_data.sr_type || game_device_data.dlss_render_width != render_width || game_device_data.dlss_render_height != render_height;

      SR::SettingsData settings_data;
      settings_data.output_width = scene_desc.Width;
      settings_data.output_height = scene_desc.Height;
      settings_data.render_width = render_width;
      settings_data.render_height = render_height;
      settings_data.hdr = true;
      settings_data.inverted_depth = true; // Reversed Z (depth func GREATER_EQUAL)
      settings_data.mvs_jittered = g_dlss_mvs_jittered;
      settings_data.auto_exposure = device_data.sr_type == SR::Type::DLSS; // FSR's auto exposure dimmed its output by ~13% (measured); the game has no exposure, so FSR uses exposure 1
      // The motion vectors are the UV space delta from the current to the previous position: pixels = mv * size. Positive, unless the dev toggles flip them
      settings_data.mvs_x_scale = g_dlss_mv_flip_x ? -float(render_width) : float(render_width);
      settings_data.mvs_y_scale = g_dlss_mv_flip_y ? -float(render_height) : float(render_height);
      settings_data.render_preset = dlss_render_preset;
      sr_implementation->UpdateSettings(sr_instance_data, native_device_context, settings_data);

      DrawStateStack<DrawStateStackType::FullGraphics> draw_state_stack;
      DrawStateStack<DrawStateStackType::Compute> compute_state_stack;
      draw_state_stack.Cache(native_device_context, device_data.uav_max_count);
      compute_state_stack.Cache(native_device_context, device_data.uav_max_count);

      // The motion vectors' sentinel pixels (no scene draw wrote them) are filled from the scene depth first, so DLSS never reads the sentinel
      const auto fill_shader_it = device_data.native_compute_shaders.find(BatmanMotionVectors::kFillShaderName);
      ID3D11ComputeShader* const fill_shader = fill_shader_it != device_data.native_compute_shaders.end() ? fill_shader_it->second.get() : nullptr;
      if (!BatmanMotionVectors::Fill(native_device, native_device_context, game_device_data.batman_mv, depth_texture.get(), fill_shader, render_width, render_height))
      {
         draw_state_stack.Restore(native_device_context);
         compute_state_stack.Restore(native_device_context);
         BatmanMotionVectors::LogOnce(reshade::log::level::warning, "Batman: DLSS skipped, motion vectors fill refused");
         return fail("motion vectors fill refused");
      }

      // The jitter is the one picked in "OnPresent()" (Halton): the same values shift the scene draws' viewports
      SR::SuperResolutionImpl::DrawData draw_data;
      draw_data.source_color = scene_texture.get();
      draw_data.output_color = game_device_data.dlss_output_texture.get();
      draw_data.motion_vectors = game_device_data.batman_mv.texture.get();
      draw_data.depth_buffer = depth_texture.get();
      draw_data.render_width = render_width; // FSR doesn't default these to the settings'
      draw_data.render_height = render_height;
      draw_data.pre_exposure = 0.f;
      draw_data.jitter_x = g_dlss_jitter_x;
      draw_data.jitter_y = g_dlss_jitter_y;
      draw_data.reset = reset;
      draw_data.near_plane = 0.1; // Same as Just Cause 3 (not from the game's CPU projection)
      draw_data.far_plane = 40000.0;
      draw_data.vert_fov = 0.60894538;
      draw_data.frame_index = cb_luma_global_settings.FrameIndex;
      draw_data.time_delta = 1.0 / 60.0;
      // Without auto exposure, FSR 4 refuses a dispatch that has no exposure texture (FFX_API_RETURN_ERROR_PARAMETER)
      if (device_data.sr_type == SR::Type::FSR_4)
      {
         if (!device_data.sr_exposure)
         {
            const D3D11_TEXTURE2D_DESC exposure_desc = {
               .Width = 1,
               .Height = 1,
               .MipLevels = 1,
               .ArraySize = 1,
               .Format = DXGI_FORMAT_R32_FLOAT,
               .SampleDesc = {.Count = 1},
               .Usage = D3D11_USAGE_IMMUTABLE,
               .BindFlags = D3D11_BIND_SHADER_RESOURCE,
            };
            const D3D11_SUBRESOURCE_DATA exposure_data = {.pSysMem = &device_data.sr_exposure_texture_value, .SysMemPitch = sizeof(float)};
            native_device->CreateTexture2D(&exposure_desc, &exposure_data, &device_data.sr_exposure);
         }
         draw_data.exposure = device_data.sr_exposure.get();
      }

      const bool dlss_succeeded = sr_implementation->Draw(sr_instance_data, native_device_context, draw_data);

      draw_state_stack.Restore(native_device_context);
      compute_state_stack.Restore(native_device_context);

      if (!dlss_succeeded)
      {
         BatmanMotionVectors::LogOnce(reshade::log::level::warning, "Batman: DLSS skipped, the SR draw failed");
         return fail("the SR draw failed");
      }
      BatmanMotionVectors::LogOnce(reshade::log::level::info, "Batman: DLSS running with mod motion vectors");

      native_device_context->CopyResource(scene_texture.get(), game_device_data.dlss_output_texture.get());

      // Render scale: the buffers the passes after the upscaler read are at the render size, the stretch takes them to the output size
      if (render_scale_active)
         StretchRenderScaleBuffers(native_device, native_device_context, device_data, game_device_data);

      game_device_data.dlss_reset = false;
      game_device_data.dlss_output_width = scene_desc.Width;
      game_device_data.dlss_output_height = scene_desc.Height;
      game_device_data.dlss_render_width = render_width;
      game_device_data.dlss_render_height = render_height;
      game_device_data.dlss_sr_type = device_data.sr_type;
      device_data.has_drawn_sr = true;
      game_device_data.dlss_scene_frame = true;
      g_dlss_draws_frame++;

      // RCAS sharpens the DLSS output: a copy of the scene is the source, drawn back into the scene
      if (g_rcas_sharpness > 0.f && PrepareRCAS(native_device, device_data) && PrepareRCASSource(native_device, game_device_data, scene_desc))
      {
         ComPtr<ID3D11RenderTargetView> scene_rtv;
         if (SUCCEEDED(native_device->CreateRenderTargetView(scene_texture.get(), nullptr, scene_rtv.put())))
         {
            native_device_context->CopyResource(game_device_data.rcas_source_texture.get(), scene_texture.get());
            DrawRCAS(native_device_context, device_data, game_device_data.rcas_source_srv.get(), scene_rtv.get(), g_rcas_sharpness);
         }
      }
      return true;
   }

   DrawOrDispatchOverrideType OnDrawOrDispatchBatman(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func, BatmanMotionVectors::DrawTargets& draw_targets)
   {
      auto& game_device_data = GetGameDeviceData(device_data);

      // Render scale, the game's AO chain: before the upscaler its draws go to the render size sub-rect (viewport) and read the sources' sub-rects (shader UV scale), the values are set before
      // the cbuffers below are. Everything else about them is vanilla: after the upscaler, with the scale off or with a source that can't be read the values stay (1,1) / (1,1) and the viewport is kept.
      t_ao_uv_scale[0] = t_ao_uv_scale[1] = 1.f;
      t_ao_uv_max[0] = t_ao_uv_max[1] = kRenderUVNoClamp;
      const bool is_graphics_draw = original_draw_dispatch_func && (stages & reshade::api::shader_stage::all_graphics) != 0;
      const bool render_scale_pre_upscaler = g_render_scale_active && g_pre_upscaler_phase;
      // The main view: the render scale (viewport, jitter, motion vectors, constants rewrites, mip bias) only touches the draws of the view DLSS upscales. A draw that binds another depth buffer than the
      // main view's (known from the last frame, see "scene_depth_resource") belongs to another view (a monitor texture, a shadow map, ...): it stays vanilla. Draws without a depth buffer (the fullscreen passes) and an unknown main depth count as main.
      bool main_view_dsv = true;
      if (is_graphics_draw && game_device_data.scene_depth_resource)
      {
         const BatmanMotionVectors::NativeTargets& dsv_targets = draw_targets.Targets(native_device_context);
         if (dsv_targets.dsv)
         {
            ComPtr<ID3D11Resource> dsv_resource;
            dsv_targets.dsv->GetResource(dsv_resource.put());
            main_view_dsv = dsv_resource.get() == game_device_data.scene_depth_resource.get();
         }
      }
      // Anisotropic filtering and the render scale's mip bias on the pixel shader samplers (the bias only before the upscaler, and only for the main view)
      if (is_graphics_draw && (stages & reshade::api::shader_stage::pixel) != 0 && !BatmanMotionVectors::g_creating_own_objects)
         BatmanTexFilter::Apply(native_device, native_device_context, game_device_data.tex_filter, render_scale_pre_upscaler && main_view_dsv ? BatmanTexFilter::g_mip_bias : 0.f);
      // Render scale: the light grid builder runs with the render size constants (see "DispatchLightGridAtRenderSize()")
      if (original_draw_dispatch_func && g_pre_upscaler_phase && (stages & reshade::api::shader_stage::compute) != 0)
      {
         for (const uint32_t hash : kLightGridComputeShaders)
         {
            if (original_shader_hashes.Contains(hash, reshade::api::shader_stage::compute))
            {
               // Only the main view's grid (the last one of the frame, by last frame's count) runs at the render size
               const uint32_t grid_index = g_light_grid_dispatches_frame++;
               const bool main_view_grid = g_light_grid_dispatches_last == 0 || grid_index + 1 == g_light_grid_dispatches_last;
               if (render_scale_pre_upscaler && main_view_grid && DispatchLightGridAtRenderSize(native_device, native_device_context, game_device_data.rs_light_grid_row_patch, g_render_width, g_render_height, *original_draw_dispatch_func))
                  return DrawOrDispatchOverrideType::Replaced;
               break;
            }
         }
      }
      D3D11_VIEWPORT ao_viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
      D3D11_VIEWPORT ao_scaled_viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
      UINT ao_viewport_count = 0;
      bool ao_draw = false;
      bool is_ao_pass = false;
      if (is_graphics_draw && render_scale_pre_upscaler)
      {
         uint32_t ao_hash = 0;
         for (const uint32_t hash : kAOPixelShaders)
         {
            if (original_shader_hashes.Contains(hash, reshade::api::shader_stage::pixel))
            {
               ao_hash = hash;
               break;
            }
         }
         is_ao_pass = ao_hash != 0;
         if (ao_hash != 0 && !is_custom_pass)
         {
            // The replacement didn't run (it failed to compile / load): the vanilla shader would read unscaled UVs, so the draw stays at full size
            g_rs_ao_not_replaced_frame++;
            BatmanMotionVectors::LogOnce(reshade::log::level::warning, std::format("Batman: render scale, AO pass 0x{:08X} left at full size (its replacement isn't running)", ao_hash));
         }
         else if (ao_hash != 0)
         {
            // The source (t0) the pass reads: its size decides the last texel centre inside the sub-rect it was drawn in
            ComPtr<ID3D11ShaderResourceView> source_srv;
            native_device_context->PSGetShaderResources(0, 1, source_srv.put());
            ComPtr<ID3D11Resource> source_resource;
            ComPtr<ID3D11Texture2D> source_texture;
            D3D11_TEXTURE2D_DESC source_desc = {};
            if (source_srv)
               source_srv->GetResource(source_resource.put());
            if (source_resource && SUCCEEDED(source_resource->QueryInterface(IID_PPV_ARGS(source_texture.put()))))
               source_texture->GetDesc(&source_desc);
            ao_viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
            native_device_context->RSGetViewports(&ao_viewport_count, ao_viewports);
            // The chain starts with the linear depth pass: it reads the scene depth, whose identity says whose chain it is (the passes after it follow). Another view's chain stays vanilla.
            if (ao_hash == 0x218F07A1)
               game_device_data.ao_chain_main = !source_resource || !game_device_data.scene_depth_offscreen_frame || source_resource.get() != game_device_data.scene_depth_offscreen_frame.get();
            if (!game_device_data.ao_chain_main)
            {
               g_rs_offscreen_view_draws_frame++;
               ao_viewport_count = 0;
            }
            else if (source_desc.Width > 0 && source_desc.Height > 0 && ao_viewport_count > 0 && ao_viewports[0].Width >= 1.f && ao_viewports[0].Height >= 1.f)
            {
               const UINT scaled_width = RenderScaledExtent(UINT(ao_viewports[0].Width), g_render_scale_x);
               const UINT scaled_height = RenderScaledExtent(UINT(ao_viewports[0].Height), g_render_scale_y);
               // The scale is the viewport's own ratio (below), so pixel index math (floor(v0 * size)) lands on whole pixels
               bool last_pass = false;
               for (const uint32_t hash : kAOLastPixelShaders)
                  last_pass |= ao_hash == hash;
               // The last pass draws 1 texel more each way: its scale grows with it so the texel mapping stays 1:1 (RenderUVMax below stays at the sub-rect, the guard texel replicates the last one)
               const UINT guard = last_pass ? 1u : 0u;
               // The drawn size (never above the original viewport): used for both the viewport and the scale
               const float drawn_width = (std::min)(ao_viewports[0].Width, float(scaled_width + guard));
               const float drawn_height = (std::min)(ao_viewports[0].Height, float(scaled_height + guard));
               t_ao_uv_scale[0] = drawn_width / ao_viewports[0].Width;
               t_ao_uv_scale[1] = drawn_height / ao_viewports[0].Height;
               if (source_desc.Width > 0 && source_desc.Height > 0)
               {
                  t_ao_uv_max[0] = (float(RenderScaledExtent(source_desc.Width, g_render_scale_x)) - 0.5f) / float(source_desc.Width);
                  t_ao_uv_max[1] = (float(RenderScaledExtent(source_desc.Height, g_render_scale_y)) - 0.5f) / float(source_desc.Height);
               }
               // AO_0xDB98E602 reads both quarter-res depth (t0) and full-res normals (t1) with RenderUVMax:
               // clamp to the tighter of both sub-rects so t1 never samples past its last rendered texel.
               if (ao_hash == 0xDB98E602)
               {
                  ComPtr<ID3D11ShaderResourceView> t1_srv;
                  native_device_context->PSGetShaderResources(1, 1, t1_srv.put());
                  ComPtr<ID3D11Resource> t1_resource;
                  ComPtr<ID3D11Texture2D> t1_texture;
                  if (t1_srv)
                     t1_srv->GetResource(t1_resource.put());
                  if (t1_resource && SUCCEEDED(t1_resource->QueryInterface(IID_PPV_ARGS(t1_texture.put()))))
                  {
                     D3D11_TEXTURE2D_DESC t1_desc = {};
                     t1_texture->GetDesc(&t1_desc);
                     if (t1_desc.Width > 0 && t1_desc.Height > 0)
                     {
                        t_ao_uv_max[0] = (std::min)(t_ao_uv_max[0], (float(RenderScaledExtent(t1_desc.Width, g_render_scale_x)) - 0.5f) / float(t1_desc.Width));
                        t_ao_uv_max[1] = (std::min)(t_ao_uv_max[1], (float(RenderScaledExtent(t1_desc.Height, g_render_scale_y)) - 0.5f) / float(t1_desc.Height));
                     }
                  }
               }
               // The hole fill reads the tiled atlas, not a screen image: a sub-rect clamp of the whole atlas would be wrong
               if (ao_hash == 0xC2F42A51)
                  t_ao_uv_max[0] = t_ao_uv_max[1] = kRenderUVNoClamp;
               for (UINT i = 0; i < ao_viewport_count; i++)
               {
                  ao_scaled_viewports[i] = ao_viewports[i];
                  ao_scaled_viewports[i].Width = (std::min)(ao_viewports[i].Width, drawn_width);
                  ao_scaled_viewports[i].Height = (std::min)(ao_viewports[i].Height, drawn_height);
               }
               ao_draw = true;
               // The targets the stretch after the upscaler takes back to full size (the linear depth pass, and the last blur: the packed depth / AO)
               if (ao_hash == 0x218F07A1 || last_pass)
               {
                  ComPtr<ID3D11RenderTargetView> ao_rtv;
                  native_device_context->OMGetRenderTargets(1, ao_rtv.put(), nullptr);
                  (ao_hash == 0x218F07A1 ? game_device_data.rs_linear_depth_rtv : game_device_data.rs_ao_rtv) = ao_rtv;
               }
            }
            else
               BatmanMotionVectors::LogOnce(reshade::log::level::warning, std::format("Batman: render scale, AO pass 0x{:08X} left at full size (no source or viewport)", ao_hash));
         }
      }

      // The depth + normals prepass family (see "PrepassConstantsScope"): a scene draw (the scene viewport and jitter below), its PS reads the constants of the render size
      std::optional<PrepassConstantsScope> prepass_constants;
      if (is_graphics_draw && render_scale_pre_upscaler && main_view_dsv && g_render_width > 0 && g_render_height > 0 && BatmanMotionVectors::IsPrepassFamily(game_device_data.batman_mv, cmd_list_data.pipeline_state_original_pixel_shader.handle))
      {
         prepass_constants.emplace(native_device, native_device_context, game_device_data.rs_prepass_row_patch, g_render_width, g_render_height);
         if (!prepass_constants->bound)
            BatmanMotionVectors::LogOnce(reshade::log::level::warning, "Batman: render scale, a depth prepass draw couldn't get the render size constants (left unpatched)");
         // Its RT0 is taken back to full size after the upscaler (see "StretchRenderScaleBuffers()")
         if (!game_device_data.rs_prepass_rtv)
            native_device_context->OMGetRenderTargets(1, game_device_data.rs_prepass_rtv.put(), nullptr);
      }

      // Replaced shaders drawn by the mod itself (jitter, motion vectors) skip the core's cbuffer update: set Luma's cbuffers here (per draw LumaData, e.g. "SkyExpand")
      if (is_custom_pass && !updated_cbuffers)
      {
         SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaSettings);
         SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaData);
         updated_cbuffers = true;
      }

      if (ao_draw)
      {
         g_rs_ao_draws_frame++;
         native_device_context->RSSetViewports(ao_viewport_count, ao_scaled_viewports);
         (*original_draw_dispatch_func)();
         native_device_context->RSSetViewports(ao_viewport_count, ao_viewports);
         return DrawOrDispatchOverrideType::Replaced;
      }

      // Scene draws (the same target test as the motion vector draws, see "IsSceneDraw()" in "motion_vectors.h"): the scene's depth is remembered for DLSS
      const bool is_draw = is_graphics_draw;
      ComPtr<ID3D11Resource> scene_depth;
      const bool scene_shaped_draw = is_draw && BatmanMotionVectors::IsSceneDraw(native_device_context, draw_targets, device_data, scene_depth);
      if (scene_shaped_draw)
         game_device_data.scene_depth_any_frame = scene_depth;
      // Only the main view's scene draws are scene draws (see "main_view_dsv"): the same shaped draws of another view are counted and left vanilla (no viewport shrink, jitter or motion vectors:
      // the upscaler only reconstructs the main view, so a jitter on e.g. a monitor texture would only shimmer)
      const bool scene_draw = scene_shaped_draw && (!game_device_data.scene_depth_resource || scene_depth.get() == game_device_data.scene_depth_resource.get());
      const bool offscreen_view_draw = scene_shaped_draw && !scene_draw;
      if (offscreen_view_draw)
         game_device_data.scene_depth_offscreen_frame = scene_depth;
      if (offscreen_view_draw && g_pre_upscaler_phase)
         g_rs_offscreen_view_draws_frame++;
      if (scene_draw)
         game_device_data.scene_depth_frame_resource = scene_depth;

      // Render scale: before the upscaler, the scene draws (and the depth only ones, which have no colour target but write the scene depth) draw in the top left render size
      bool depth_only_draw = false;
      if (is_draw && g_render_scale_active && g_pre_upscaler_phase && !scene_draw && game_device_data.scene_depth_resource)
      {
         const BatmanMotionVectors::NativeTargets& targets = draw_targets.Targets(native_device_context);
         if (targets.dsv && !targets.rtvs[0])
         {
            ComPtr<ID3D11Resource> dsv_resource;
            targets.dsv->GetResource(dsv_resource.put());
            depth_only_draw = dsv_resource.get() == game_device_data.scene_depth_resource.get();
         }
      }
      // Scene geometry that isn't a scene draw: a draw into the scene's colour target (this frame's scene draws') without depth test, reading only static textures (see "ReadsOnlyStaticTextures()")
      if (scene_draw)
         game_device_data.scene_color_frame_resource = draw_targets.Color0Resource(native_device_context);
      bool scene_sprite_draw = false;
      if (is_draw && render_scale_pre_upscaler && !scene_draw && !depth_only_draw && game_device_data.scene_color_frame_resource && !original_shader_hashes.Contains(0x82CC606A, reshade::api::shader_stage::pixel) && !original_shader_hashes.Contains(0x1AD1137A, reshade::api::shader_stage::pixel) &&
          draw_targets.Color0Resource(native_device_context) == game_device_data.scene_color_frame_resource.get() && !draw_targets.Targets(native_device_context).rtvs[BatmanMotionVectors::kLayout.target_slot] && ReadsOnlyStaticTextures(native_device_context))
      {
         scene_sprite_draw = true;
         BatmanMotionVectors::LogOnce(reshade::log::level::info, std::format("Batman: render scale, pre-upscaler draw into the scene target without depth test, reading only static textures, PS 0x{:08X}: drawn in the render size like the scene draws", uint32_t(original_shader_hashes.pixel_shaders[0])));
      }
      const bool apply_render_scale = g_render_scale_active && g_pre_upscaler_phase && (scene_draw || depth_only_draw || scene_sprite_draw);
      // An unknown pre-upscaler pass: drawn into a target that isn't the output's size, and not a pass above. At full size it would cover the sub-rect (a dev counter and a one time log)
      if (is_draw && render_scale_pre_upscaler && !is_ao_pass && !scene_draw && !offscreen_view_draw && !depth_only_draw && !scene_sprite_draw && !original_shader_hashes.Contains(0x82CC606A, reshade::api::shader_stage::pixel) && !original_shader_hashes.Contains(0x1AD1137A, reshade::api::shader_stage::pixel))
      {
         const D3D11_TEXTURE2D_DESC* color_desc = draw_targets.Color0Desc(native_device_context);
         if (color_desc && (color_desc->Width != UINT(device_data.output_resolution.x + 0.5f) || color_desc->Height != UINT(device_data.output_resolution.y + 0.5f)))
         {
            g_rs_unknown_prepasses_frame++;
            BatmanMotionVectors::LogOnce(reshade::log::level::info, std::format("Batman: render scale, pre-upscaler draw into a {}x{} target with PS 0x{:08X} (not an AO pass)", color_desc->Width, color_desc->Height, uint32_t(original_shader_hashes.pixel_shaders[0])));
         }
         else if (color_desc)
         {
            g_rs_unknown_scene_rt_draws_frame++;
            BatmanMotionVectors::LogOnce(reshade::log::level::info, std::format("Batman: render scale, pre-upscaler draw into an output size target that isn't a scene / depth only / AO draw, PS 0x{:08X} (drawn full size over the sub-rect)", uint32_t(original_shader_hashes.pixel_shaders[0])));
         }
      }
      if (apply_render_scale)
      {
         if (scene_draw)
            g_rs_scene_draws_shrunk_frame++;
         else if (scene_sprite_draw)
            g_rs_sprites_shrunk_frame++;
         else
            g_rs_depth_only_shrunk_frame++;
      }

      // DLSS jitter: the scene draws are shifted by this frame's sub-pixel jitter (see "OnPresent()"), the motion vector draw included
      const bool apply_jitter = (scene_draw || scene_sprite_draw) && (g_dlss_jitter_x != 0.f || g_dlss_jitter_y != 0.f);
      D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
      UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
      bool jittered = false;
      if (apply_jitter || apply_render_scale)
      {
         native_device_context->RSGetViewports(&viewport_count, viewports);
         if (viewport_count > 0)
         {
            D3D11_VIEWPORT modified_viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
            for (UINT i = 0; i < viewport_count; i++)
            {
               modified_viewports[i] = viewports[i];
               if (apply_render_scale)
               {
                  // The original viewport scaled (a full target viewport gives exactly the render size)
                  modified_viewports[i].TopLeftX = viewports[i].TopLeftX * g_render_scale_x;
                  modified_viewports[i].TopLeftY = viewports[i].TopLeftY * g_render_scale_y;
                  modified_viewports[i].Width = (std::max)(1.f, std::round(viewports[i].Width * g_render_scale_x));
                  modified_viewports[i].Height = (std::max)(1.f, std::round(viewports[i].Height * g_render_scale_y));
               }
               if (apply_jitter)
               {
                  modified_viewports[i].TopLeftX += g_dlss_jitter_x;
                  modified_viewports[i].TopLeftY += g_dlss_jitter_y;
               }
            }
            native_device_context->RSSetViewports(viewport_count, modified_viewports);
            jittered = true;
         }
      }

      bool replaced = false;
      // Motion vectors: the scene draw is drawn again with the motion vector shaders (b9 stays zero: the motion vectors are unjittered)
      if (is_draw && !offscreen_view_draw)
      {
         game_device_data.DrainDestroyedSkinnedBuffers();
         const BatmanPerf::Scope perf(BatmanPerf::MotionVectors);
         if (BatmanMotionVectors::TryDraw(native_device, native_device_context, cmd_list_data, device_data, draw_targets, game_device_data.batman_mv, game_device_data.skinned_previous, original_shader_hashes, original_draw_dispatch_func))
            replaced = true;
      }
      // The bloom composite (0xECA88FA4) reads this frame's glow mask at PS slot 5 (captured at the bloom prefilter below). The draw runs through the original draw.
      // Slot 5's previous SRV is restored afterwards (null when nothing was bound).
      if (!replaced && is_draw && game_device_data.emissive_mask_srv && original_shader_hashes.Contains(0xECA88FA4, reshade::api::shader_stage::pixel))
      {
         ComPtr<ID3D11ShaderResourceView> previous_srv;
         native_device_context->PSGetShaderResources(5, 1, previous_srv.put());
         ID3D11ShaderResourceView* const mask_srv = game_device_data.emissive_mask_srv.get();
         native_device_context->PSSetShaderResources(5, 1, &mask_srv);
         (*original_draw_dispatch_func)();
         ID3D11ShaderResourceView* const restore_srv = previous_srv.get();
         native_device_context->PSSetShaderResources(5, 1, &restore_srv);
         replaced = true;
      }
      if (!replaced && jittered)
      {
         (*original_draw_dispatch_func)();
         replaced = true;
      }
      if (jittered)
         native_device_context->RSSetViewports(viewport_count, viewports);
      if (replaced)
         return DrawOrDispatchOverrideType::Replaced;

      // The bloom prefilter's glow mask (slot 1, the game's own binding before anything below runs): kept for this frame's bloom composite
      if (original_draw_dispatch_func && original_shader_hashes.Contains(0x82CC606A, reshade::api::shader_stage::pixel))
      {
         ComPtr<ID3D11ShaderResourceView> mask_srv;
         native_device_context->PSGetShaderResources(1, 1, mask_srv.put());
         game_device_data.emissive_mask_srv = mask_srv;
      }

      // The bloom prefilter, the first draw of a frame that reads the scene, takes the place of the anti-aliasing: DLSS runs on the scene before it
      if (original_draw_dispatch_func && original_shader_hashes.Contains(0x82CC606A, reshade::api::shader_stage::pixel) && !game_device_data.dlss_tried_frame)
      {
         game_device_data.dlss_tried_frame = true;
         device_data.taa_detected = true; // The overlay's SR tick: the anti-aliasing that DLSS replaces runs
         const bool scale_was_active = g_render_scale_active;
         const char* fail_reason = "";
         const bool dlss_ok = TryDrawDLSS(native_device, native_device_context, device_data, game_device_data, fail_reason);
         if (scale_was_active)
         {
            if (dlss_ok)
               g_render_scale_fail_streak = 0;
            else if (++g_render_scale_fail_streak >= 3)
            {
               // 3 failed frames in a row (among the active ones) drawn shrunk and not upscaled: the scale stays off until the percent, the SR type or the output size changes (see "OnPresent()")
               g_render_scale_blocked = true;
               g_render_scale_blocked_percent = g_render_scale_percent;
               g_render_scale_blocked_sr_type = device_data.sr_type;
               g_render_scale_blocked_output_x = device_data.output_resolution.x;
               g_render_scale_blocked_output_y = device_data.output_resolution.y;
               g_render_scale_fail_streak = 0;
               BatmanMotionVectors::LogOnce(reshade::log::level::warning, std::format("Batman: render scale blocked, the upscaler failed 3 frames in a row at the render size ({})", fail_reason));
            }
         }
         g_pre_upscaler_phase = false; // The draws after this are at the output size (DLSS ran, or the frame stays as it is)
      }

      // DLSS replaced the anti-aliasing this frame: the SMAA edge and weight passes are cancelled. The neighborhood blend (0xA2F34C2E, which also starts the UI phase,
      // see "TryDrawUIOnUITexture()") copies its input to its target when the formats match. Otherwise it is drawn normally, with the cancelled passes' weights stale.
      if (game_device_data.dlss_scene_frame && original_draw_dispatch_func)
      {
         if (original_shader_hashes.Contains(0x66C5E5A2, reshade::api::shader_stage::pixel) || original_shader_hashes.Contains(0x0D7BC861, reshade::api::shader_stage::pixel))
            return DrawOrDispatchOverrideType::Replaced;
         if (original_shader_hashes.Contains(0xA2F34C2E, reshade::api::shader_stage::pixel))
         {
            ComPtr<ID3D11RenderTargetView> rtv;
            native_device_context->OMGetRenderTargets(1, rtv.put(), nullptr);
            ComPtr<ID3D11ShaderResourceView> srv;
            native_device_context->PSGetShaderResources(0, 1, srv.put());
            ComPtr<ID3D11Resource> dst_resource;
            ComPtr<ID3D11Resource> src_resource;
            if (rtv)
               rtv->GetResource(dst_resource.put());
            if (srv)
               srv->GetResource(src_resource.put());
            ComPtr<ID3D11Texture2D> dst_texture;
            ComPtr<ID3D11Texture2D> src_texture;
            if (dst_resource)
               dst_resource->QueryInterface(IID_PPV_ARGS(dst_texture.put()));
            if (src_resource)
               src_resource->QueryInterface(IID_PPV_ARGS(src_texture.put()));
            if (dst_texture && src_texture && dst_resource.get() != src_resource.get())
            {
               D3D11_TEXTURE2D_DESC dst_desc = {};
               D3D11_TEXTURE2D_DESC src_desc = {};
               dst_texture->GetDesc(&dst_desc);
               src_texture->GetDesc(&src_desc);
               if (dst_desc.Width == src_desc.Width && dst_desc.Height == src_desc.Height && dst_desc.Format == src_desc.Format && dst_desc.SampleDesc.Count == src_desc.SampleDesc.Count && dst_desc.SampleDesc.Quality == src_desc.SampleDesc.Quality)
               {
                  native_device_context->CopyResource(dst_resource.get(), src_resource.get());
                  return DrawOrDispatchOverrideType::Replaced;
               }
            }
         }
      }

      return DrawOrDispatchOverrideType::None;
   }
   // The Emissive Boost the shaders use: the user's, or with Auto the one for this display's peak and scene paper white
   float GetAppliedEmissiveBoost()
   {
      if (!g_emissive_boost_auto)
         return g_emissive_boost_user;
      const double white_nits = double(cb_luma_global_settings.ScenePaperWhite); // Scene white only: UI brightness must not change material boosts
      const double strength = (std::max)(double(cb_luma_global_settings.GameSettings.HighlightsRolloffStrength), BatmanEmissiveAuto::min_rolloff_strength);
      return BatmanEmissiveAuto::AutoEmissiveBoost(cb_luma_global_settings.ScenePeakWhite, white_nits, strength);
   }

   // The Moon & Sky Highlights the shaders use: the user's, or with Auto the one for this display's peak and paper white
   float GetAppliedSkyHighlightBoost()
   {
      if (!g_sky_boost_auto)
         return g_sky_boost_user;
      const double white_nits = double(cb_luma_global_settings.ScenePaperWhite); // Scene white only: UI brightness must not change material boosts
      const double strength = (std::max)(double(cb_luma_global_settings.GameSettings.HighlightsRolloffStrength), BatmanEmissiveAuto::min_rolloff_strength);
      return BatmanEmissiveAuto::AutoSkyHighlightBoost(cb_luma_global_settings.ScenePeakWhite, white_nits, strength);
   }

   // The FX Highlights the FX recipe uses: the user's, or with Auto the one for this display's peak and paper white
   float GetAppliedFXHighlightBoost()
   {
      if (!g_fx_boost_auto)
         return g_fx_boost_user;
      const double white_nits = double(cb_luma_global_settings.ScenePaperWhite); // Scene white only: UI brightness must not change material boosts
      const double strength = (std::max)(double(cb_luma_global_settings.GameSettings.HighlightsRolloffStrength), BatmanEmissiveAuto::min_rolloff_strength);
      return BatmanEmissiveAuto::AutoFXHighlightBoost(cb_luma_global_settings.ScenePeakWhite, white_nits, strength);
   }

   // Per draw: the sky backdrops drawn before the bloom prefilter are part of the scene (expanded), the ones after it (menu backdrops) are not
   void UpdateLumaInstanceDataCB(CB::LumaInstanceDataPadded& data, CommandListData& cmd_list_data, DeviceData& device_data) override
   {
      data.GameData.SkyExpand = GetGameDeviceData(device_data).prefilter_ran_this_frame ? 0.f : 1.f;
      data.GameData.RenderUVScale = {t_ao_uv_scale[0], t_ao_uv_scale[1]};
      data.GameData.RenderUVPadding = 0.f;
      data.GameData.RenderUVMax = {t_ao_uv_max[0], t_ao_uv_max[1]};
   }

   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      ConstantCapture::OnPresent();
      BatmanPerf::OnPresent();
      auto& game_device_data = GetGameDeviceData(device_data);
      BatmanMotionVectors::OnPresent(game_device_data.batman_mv);
      // The main depth is lost track of if no scene draw of this frame bound it while others did (the main view changed its depth buffer): the next frame starts from the last scene draw's depth again
      if (game_device_data.scene_depth_resource && !game_device_data.scene_depth_frame_resource && game_device_data.scene_depth_any_frame)
         game_device_data.scene_depth_resource = game_device_data.scene_depth_any_frame;
      game_device_data.scene_depth_frame_resource.reset();
      game_device_data.scene_depth_any_frame.reset();
      game_device_data.scene_depth_offscreen_frame.reset();
      game_device_data.ao_chain_main = true;
      game_device_data.scene_color_frame_resource.reset();
      game_device_data.dlss_scene_frame = false;
      game_device_data.dlss_tried_frame = false;
      game_device_data.ui_phase = false;
      game_device_data.mask_composite_drawn = false;
      game_device_data.emissive_mask_srv.reset();
      game_device_data.rs_linear_depth_rtv.reset();
      game_device_data.rs_ao_rtv.reset();
      game_device_data.rs_prepass_rtv.reset();
      game_device_data.prefilter_ran_this_frame = false;
      game_device_data.ui_scene_resource.reset();
      game_device_data.back_buffer_tested = nullptr;
      game_device_data.back_buffer_tested_answer = false;

      // DLSS: this frame's sub-pixel jitter for the scene draws of the next frame (picked once per frame, only if DLSS drew this frame)
      g_dlss_jitter_x = 0.f;
      g_dlss_jitter_y = 0.f;
      const SR::Type sr_type = device_data.sr_type;
      const bool sr_drawn = device_data.has_drawn_sr && sr_type != SR::Type::None && !device_data.sr_suppressed;
      if (sr_drawn)
      {
         const auto sr_implementation_it = sr_implementations.find(sr_type);
         auto* sr_instance_data = device_data.GetSRInstanceData();
         if (sr_implementation_it != sr_implementations.end() && sr_implementation_it->second && sr_instance_data)
         {
            const unsigned int phase = cb_luma_global_settings.FrameIndex % unsigned int((std::max)(sr_implementation_it->second->GetJitterPhases(sr_instance_data), 1));
            g_dlss_jitter_x = SR::HaltonSequence(phase, 2);
            g_dlss_jitter_y = SR::HaltonSequence(phase, 3);
         }
      }

      // The kept scene depth is dropped on a size change (resize)
      if (game_device_data.scene_depth_resource)
      {
         ComPtr<ID3D11Texture2D> kept_depth;
         D3D11_TEXTURE2D_DESC kept_desc = {};
         if (SUCCEEDED(game_device_data.scene_depth_resource->QueryInterface(IID_PPV_ARGS(kept_depth.put()))))
            kept_depth->GetDesc(&kept_desc);
         if (kept_desc.Width != UINT(device_data.output_resolution.x + 0.5f) || kept_desc.Height != UINT(device_data.output_resolution.y + 0.5f))
            game_device_data.scene_depth_resource.reset();
      }

      // Render scale for the next frame's draws (like the jitter): active only if SR (DLSS / FSR) drew this frame and the scale is below 100%
      const float output_width = device_data.output_resolution.x;
      const float output_height = device_data.output_resolution.y;
      if (g_render_scale_blocked && (g_render_scale_percent != g_render_scale_blocked_percent || sr_type != g_render_scale_blocked_sr_type || device_data.output_resolution.x != g_render_scale_blocked_output_x || device_data.output_resolution.y != g_render_scale_blocked_output_y))
         g_render_scale_blocked = false;
      const bool render_scale_active = sr_drawn && !g_render_scale_blocked && (sr_type == SR::Type::DLSS || sr_type == SR::Type::FSR || sr_type == SR::Type::FSR_4) && g_render_scale_percent < default_render_scale_percent && output_width >= 1.f && output_height >= 1.f;
      UINT render_width = output_width >= 1.f ? UINT(output_width + 0.5f) : 1u;
      UINT render_height = output_height >= 1.f ? UINT(output_height + 0.5f) : 1u;
      if (render_scale_active)
      {
         const float scale = float(g_render_scale_percent) / 100.f;
         render_width = (std::max)(1u, UINT(std::round(output_width * scale)));
         render_height = (std::max)(1u, UINT(std::round(output_height * scale)));
      }
      g_render_scale_active = render_scale_active;
      if (!render_scale_active)
      {
         // The stretch's copies and views aren't needed (and hold the game's resources): dropped while the render scale is off
         game_device_data.rs_stretch_linear_depth = {};
         game_device_data.rs_stretch_ao = {};
         game_device_data.rs_stretch_glow = {};
         game_device_data.rs_stretch_depth = {};
         game_device_data.rs_stretch_prepass = {};
      }
      g_render_width = render_width;
      g_render_height = render_height;
      g_render_scale_x = render_scale_active ? float(render_width) / output_width : 1.f;
      g_render_scale_y = render_scale_active ? float(render_height) / output_height : 1.f;
      g_pre_upscaler_phase = true;
      g_light_grid_dispatches_last = g_light_grid_dispatches_frame;
      g_light_grid_dispatches_frame = 0;
      g_rs_offscreen_view_draws = g_rs_offscreen_view_draws_frame;
      g_rs_offscreen_view_draws_frame = 0;
      g_rs_scene_draws_shrunk = g_rs_scene_draws_shrunk_frame;
      g_rs_scene_draws_shrunk_frame = 0;
      g_rs_depth_only_shrunk = g_rs_depth_only_shrunk_frame;
      g_rs_depth_only_shrunk_frame = 0;
      g_rs_sprites_shrunk = g_rs_sprites_shrunk_frame;
      g_rs_sprites_shrunk_frame = 0;
      g_rs_ao_draws = g_rs_ao_draws_frame;
      g_rs_ao_draws_frame = 0;
      g_rs_unknown_prepasses = g_rs_unknown_prepasses_frame;
      g_rs_unknown_prepasses_frame = 0;
      g_rs_unknown_scene_rt_draws = g_rs_unknown_scene_rt_draws_frame;
      g_rs_unknown_scene_rt_draws_frame = 0;
      g_rs_ao_not_replaced = g_rs_ao_not_replaced_frame;
      g_rs_ao_not_replaced_frame = 0;
      g_rs_light_grid_patched = g_rs_light_grid_patched_frame;
      g_rs_light_grid_patched_frame = 0;
      g_rs_prepass_patched = g_rs_prepass_patched_frame;
      g_rs_prepass_patched_frame = 0;
      device_data.render_resolution.x = float(render_width);
      device_data.render_resolution.y = float(render_height);

      // Mip bias for the lower render resolution, applied by the mod to the pre-upscaler draws' samplers (see "texture_filtering.h")
      const float mip_lod_bias = render_scale_active ? BatmanTexFilter::QuantiseBias(SR::GetMipLODBias(sr_type, float(render_height), output_height)) : 0.f;
      if (BatmanTexFilter::g_mip_bias != mip_lod_bias)
      {
         reshade::log::message(reshade::log::level::info, std::format("Batman: texture mip bias {:.4f} -> {:.4f} (render scale {}%)", BatmanTexFilter::g_mip_bias, mip_lod_bias, g_render_scale_percent).c_str());
         BatmanTexFilter::g_mip_bias = mip_lod_bias;
      }
      BatmanTexFilter::g_samplers_replaced = BatmanTexFilter::g_samplers_replaced_frame;
      BatmanTexFilter::g_samplers_replaced_frame = 0;
      BatmanTexFilter::g_biased_draws = BatmanTexFilter::g_biased_draws_frame;
      BatmanTexFilter::g_biased_draws_frame = 0;

      // Lets the shaders know SR engaged this frame (like Just Cause 3)
      cb_luma_global_settings.SRType = sr_drawn ? static_cast<uint32_t>(sr_type) + 1 : 0;
      cb_luma_global_settings.GameSettings.EmissiveBoost = GetAppliedEmissiveBoost();
      cb_luma_global_settings.GameSettings.SkyHighlightBoost = GetAppliedSkyHighlightBoost();
      cb_luma_global_settings.GameSettings.FXHighlightBoost = GetAppliedFXHighlightBoost();
      device_data.cb_luma_global_settings_dirty = true;

      g_dlss_draws_last_frame = g_dlss_draws_frame;
      g_dlss_draws_frame = 0;
      device_data.has_drawn_sr = false;

      // Drop previous frame copies of destroyed skinning buffers or buffers not dispatched for 120 frames
      game_device_data.DrainDestroyedSkinnedBuffers();
      const uint32_t frame_now = cb_luma_global_settings.FrameIndex;
      for (auto skin_it = game_device_data.skinned_previous.begin(); skin_it != game_device_data.skinned_previous.end();)
      {
         if (frame_now - skin_it->second.last_frame > 120)
            skin_it = game_device_data.skinned_previous.erase(skin_it);
         else
            ++skin_it;
      }
      g_skin_dispatches_last_frame = g_skin_dispatches_frame;
      g_skin_dispatches_frame = 0;
      g_skin_prev_valid_last_frame = g_skin_prev_valid_frame;
      g_skin_prev_valid_frame = 0;
      g_skin_prev_invalid_last_frame = g_skin_prev_invalid_frame;
      g_skin_prev_invalid_frame = 0;
      g_skin_buffers = uint32_t(game_device_data.skinned_previous.size());

      // HDR10 output: keep the active display composition variant synced, and clear the float scene only while HDR10 output is active
      SyncDisplayCompositionShader(device_data);
      if (g_output_hdr10_active)
      {
         ID3D11RenderTargetView* scene_rtv = nullptr;
         {
            const std::lock_guard lock(game_device_data.resources_mutex);
            scene_rtv = game_device_data.hdr10_scene_rtv.get();
         }
         if (scene_rtv)
         {
            ComPtr<ID3D11DeviceContext> native_device_context;
            native_device->GetImmediateContext(native_device_context.put());
            const FLOAT black[4] = {0.f, 0.f, 0.f, 0.f};
            native_device_context->ClearRenderTargetView(scene_rtv, black);
         }
      }
      else
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         game_device_data.hdr10_scene_rtv.reset();
         game_device_data.hdr10_scene_srv.reset();
         game_device_data.hdr10_scene_texture.reset();
      }
      device_data.has_drawn_main_post_processing = true;
   }

   void LoadConfigs() override
   {
      reshade::api::effect_runtime* runtime = nullptr;

      // ReShade.ini is ready here, so load its values.
      reshade::get_config_value(runtime, NAME, "HighlightsRolloffStrength", cb_luma_global_settings.GameSettings.HighlightsRolloffStrength);
      cb_luma_global_settings.GameSettings.HighlightsRolloffStrength = std::clamp(cb_luma_global_settings.GameSettings.HighlightsRolloffStrength, float(BatmanEmissiveAuto::min_rolloff_strength), 4.f);
      reshade::get_config_value(runtime, NAME, "HighlightsRolloffMode", cb_luma_global_settings.GameSettings.HighlightsRolloffMode);
      if (cb_luma_global_settings.GameSettings.HighlightsRolloffMode > 1) cb_luma_global_settings.GameSettings.HighlightsRolloffMode = 1;
      reshade::get_config_value(runtime, NAME, "VanillaHueRestore", cb_luma_global_settings.GameSettings.VanillaHueRestore);
      cb_luma_global_settings.GameSettings.VanillaHueRestore = std::clamp(cb_luma_global_settings.GameSettings.VanillaHueRestore, 0.f, 1.f);
      reshade::get_config_value(runtime, NAME, "BloomHDRRange", cb_luma_global_settings.GameSettings.BloomHDRRange);
      cb_luma_global_settings.GameSettings.BloomHDRRange = std::clamp(cb_luma_global_settings.GameSettings.BloomHDRRange, 0.f, 1.f);
      reshade::get_config_value(runtime, NAME, "BloomStrength", cb_luma_global_settings.GameSettings.BloomStrength);
      cb_luma_global_settings.GameSettings.BloomStrength = std::clamp(cb_luma_global_settings.GameSettings.BloomStrength, 0.f, 2.f);
      reshade::get_config_value(runtime, NAME, "EmissiveBoost", g_emissive_boost_user);
      g_emissive_boost_user = std::clamp(g_emissive_boost_user, 1.f, 4.f);
      uint32_t emissive_boost_auto = 1u;
      reshade::get_config_value(runtime, NAME, "EmissiveBoostAuto", emissive_boost_auto);
      g_emissive_boost_auto = emissive_boost_auto != 0u;
      cb_luma_global_settings.GameSettings.EmissiveBoost = GetAppliedEmissiveBoost();
      reshade::get_config_value(runtime, NAME, "SkyHighlightBoost", g_sky_boost_user);
      g_sky_boost_user = std::clamp(g_sky_boost_user, 1.f, 8.f);
      uint32_t sky_boost_auto = 1u;
      reshade::get_config_value(runtime, NAME, "SkyHighlightBoostAuto", sky_boost_auto);
      g_sky_boost_auto = sky_boost_auto != 0u;
      cb_luma_global_settings.GameSettings.SkyHighlightBoost = GetAppliedSkyHighlightBoost();
      reshade::get_config_value(runtime, NAME, "FXHighlightBoost", g_fx_boost_user);
      g_fx_boost_user = std::clamp(g_fx_boost_user, 1.f, 8.f);
      uint32_t fx_boost_auto = 1u;
      reshade::get_config_value(runtime, NAME, "FXHighlightBoostAuto", fx_boost_auto);
      g_fx_boost_auto = fx_boost_auto != 0u;
      cb_luma_global_settings.GameSettings.FXHighlightBoost = GetAppliedFXHighlightBoost();
      reshade::get_config_value(runtime, NAME, "BloomWideBlur", cb_luma_global_settings.GameSettings.BloomWideBlur);
      cb_luma_global_settings.GameSettings.BloomWideBlur = cb_luma_global_settings.GameSettings.BloomWideBlur != 0u ? 1u : 0u;
      reshade::get_config_value(runtime, NAME, "Dithering", cb_luma_global_settings.GameSettings.Dithering);
      cb_luma_global_settings.GameSettings.Dithering = cb_luma_global_settings.GameSettings.Dithering > 0.f ? 1.f : 0.f;
      reshade::get_config_value(runtime, NAME, "SDRTonemap", cb_luma_global_settings.GameSettings.SDRTonemap);
      cb_luma_global_settings.GameSettings.SDRTonemap = cb_luma_global_settings.GameSettings.SDRTonemap > 0.f ? 1.f : 0.f;
      reshade::get_config_value(runtime, NAME, "RCASSharpness", g_rcas_sharpness);
      g_rcas_sharpness = std::clamp(g_rcas_sharpness, 0.f, 1.f);
      reshade::get_config_value(runtime, NAME, "RenderScale", g_render_scale_percent);
      g_render_scale_percent = std::clamp(g_render_scale_percent, min_render_scale_percent, default_render_scale_percent);
      reshade::get_config_value(runtime, NAME, "AnisotropicFiltering16x", BatmanTexFilter::g_anisotropic_16x);
      BatmanTexFilter::g_anisotropic_16x = BatmanTexFilter::g_anisotropic_16x != 0 ? 1u : 0u;
      reshade::get_config_value(runtime, NAME, "EnthusiastTooltips", g_enthusiast_tooltips);
   }

   void DrawImGuiSettings(DeviceData& device_data) override
   {
      reshade::api::effect_runtime* runtime = nullptr;

      const bool luma_tonemap = GetShaderDefineCompiledNumericalValue(tonemap_type_hash) >= 1;
      const bool hdr = cb_luma_global_settings.DisplayMode == DisplayModeType::HDR;

      // A titled section, greyed out (with the reason) when its settings can't apply. Close it with "ImGui::EndDisabled()".
      auto begin_section = [](const char* title, bool available, const char* unavailable_reason)
      {
         ImGui::SeparatorText(title);
         if (!available)
            ImGui::TextDisabled("%s", unavailable_reason);
         ImGui::BeginDisabled(!available);
      };
      const char* const needs_luma_tonemap = "Off: needs the Luma HDR (Vanilla+) tonemap type (Advanced Settings).";
      const char* const needs_hdr = luma_tonemap ? "Off: needs HDR output." : needs_luma_tonemap;
      // The plain tooltip, or the technical one with "Enthusiast Tooltips" on
      auto tooltip = [](const char* text, const char* enthusiast_text)
      {
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", g_enthusiast_tooltips ? enthusiast_text : text);
      };

      ImGui::TextDisabled("Hover over a setting to see what it does. Changes apply immediately.");

      // HDR Highlights: the boosts above SDR white
      begin_section("HDR Highlights", luma_tonemap && hdr, needs_hdr);
      if (ImGui::SliderFloat("Vanilla Hue Restore##VanillaHueRestore", &cb_luma_global_settings.GameSettings.VanillaHueRestore, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
      {
         reshade::set_config_value(runtime, NAME, "VanillaHueRestore", cb_luma_global_settings.GameSettings.VanillaHueRestore);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("How closely bright highlights keep the colors of the original game. 1 matches the vanilla hues, 0 shows the raw HDR colors. Default: 1.",
         "Restores hue (75%) and chroma toward the vanilla SDR tonemap of the same pixel. 1 = vanilla hues, 0 = raw HDR colors. Default: 1.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.VanillaHueRestore, default_luma_global_game_settings.VanillaHueRestore, "VanillaHueRestore", runtime))
         device_data.cb_luma_global_settings_dirty = true;
      if (ImGui::SliderFloat("Rolloff Strength##HighlightsRolloffStrength", &cb_luma_global_settings.GameSettings.HighlightsRolloffStrength, float(BatmanEmissiveAuto::min_rolloff_strength), 4.f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
      {
         reshade::set_config_value(runtime, NAME, "HighlightsRolloffStrength", cb_luma_global_settings.GameSettings.HighlightsRolloffStrength);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("How gently the brightest highlights are eased into your display's peak brightness. Higher is softer, lower keeps more punch near the peak. The curve starts rolling off at the scene paper white (or at 80% of the peak on dim displays, below about 250 nits). Default: 1.",
         "C-infinity rolloff of the scene in BT.2020, run in the display composition before the UI is composed, in units of the scene paper white (UI brightness does not affect it). Identity below the anchor = min(1, 0.8 x peak / paper white), asymptotic to peak / paper white above it. The value is the curve's compression strength (minimum 0.7 keeps the curve monotonic). Default: 1.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.HighlightsRolloffStrength, default_luma_global_game_settings.HighlightsRolloffStrength, "HighlightsRolloffStrength", runtime))
         device_data.cb_luma_global_settings_dirty = true;
      ImGui::EndDisabled();

      // Bloom: HDR Range is HDR only (SDR always uses the vanilla bloom range), Strength (and Wide Blur, in "Advanced") also work in SDR, with the Luma tonemap
      begin_section("Bloom", luma_tonemap, needs_luma_tonemap);
      ImGui::BeginDisabled(!hdr);
      if (ImGui::SliderFloat("HDR Range##BloomHDRRange", &cb_luma_global_settings.GameSettings.BloomHDRRange, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
      {
         reshade::set_config_value(runtime, NAME, "BloomHDRRange", cb_luma_global_settings.GameSettings.BloomHDRRange);
         device_data.cb_luma_global_settings_dirty = true;
      }
      if (!hdr && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("SDR always uses the vanilla bloom range");
      else
         tooltip("0 = vanilla bloom range (bright sources clamped like the original 8 bit buffers), 1 = uncapped HDR bloom. In between, a soft shoulder. Default: 0.",
            "Blends the bloom prefilter between the vanilla range at 0 (values clamped like the original 8 bit buffers) and uncapped float bloom at 1, through a soft shoulder. HDR only. Default: 0.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.BloomHDRRange, default_luma_global_game_settings.BloomHDRRange, "BloomHDRRange", runtime))
         device_data.cb_luma_global_settings_dirty = true;
      ImGui::EndDisabled();
      if (ImGui::SliderFloat("Strength##BloomStrength", &cb_luma_global_settings.GameSettings.BloomStrength, 0.f, 2.f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
      {
         reshade::set_config_value(runtime, NAME, "BloomStrength", cb_luma_global_settings.GameSettings.BloomStrength);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("Bloom intensity. 1 = vanilla. Default: 1.",
         "Multiplier on the bloom added to the scene in the bloom composite (vanilla bloom x Strength). Works in SDR and HDR. Default: 1.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.BloomStrength, default_luma_global_game_settings.BloomStrength, "BloomStrength", runtime))
         device_data.cb_luma_global_settings_dirty = true;
      ImGui::EndDisabled();

      // Material Highlights: HDR only. With Auto on, the slider is disabled and shows the applied (automatic) value; turning Auto off keeps that value as the user's.
      begin_section("Material Highlights", luma_tonemap && hdr, needs_hdr);
      auto draw_boost = [&](const char* slider_label, const char* auto_label, const char* key, const char* auto_key, float& user_value, bool& auto_on, float& applied_value, float min_value, float max_value, float default_value,
                           const std::function<float()>& get_applied, const char* slider_tooltip, const char* slider_tooltip_enthusiast, const char* auto_tooltip, const char* auto_tooltip_enthusiast)
      {
         float shown = auto_on ? applied_value : user_value;
         ImGui::BeginDisabled(auto_on);
         if (ImGui::SliderFloat(slider_label, &shown, min_value, max_value, "%.2f", ImGuiSliderFlags_AlwaysClamp))
         {
            user_value = shown;
            reshade::set_config_value(runtime, NAME, key, user_value);
            applied_value = get_applied();
            device_data.cb_luma_global_settings_dirty = true;
         }
         ImGui::EndDisabled();
         tooltip(slider_tooltip, slider_tooltip_enthusiast);
         ImGui::SameLine();
         const float applied_before = get_applied(); // What the user sees right now (the automatic value while Auto is on)
         if (ImGui::Checkbox(auto_label, &auto_on))
         {
            if (!auto_on) // Auto turned off: the slider continues from the value that was applied
            {
               user_value = std::clamp(applied_before, min_value, max_value);
               reshade::set_config_value(runtime, NAME, key, user_value);
            }
            reshade::set_config_value(runtime, NAME, auto_key, uint32_t(auto_on ? 1u : 0u));
            applied_value = get_applied();
            device_data.cb_luma_global_settings_dirty = true;
         }
         tooltip(auto_tooltip, auto_tooltip_enthusiast);
         // Reset: the default user value with Auto on
         if (!auto_on || user_value != default_value)
         {
            ImGui::SameLine();
            ImGui::PushID(key);
            if (ImGui::SmallButton(ICON_FK_UNDO))
            {
               user_value = default_value;
               auto_on = true;
               reshade::set_config_value(runtime, NAME, key, user_value);
               reshade::set_config_value(runtime, NAME, auto_key, uint32_t(1u));
               applied_value = get_applied();
               device_data.cb_luma_global_settings_dirty = true;
            }
            ImGui::PopID();
         }
      };
      draw_boost("Emissive Boost##EmissiveBoost", "Auto##EmissiveBoostAuto", "EmissiveBoost", "EmissiveBoostAuto", g_emissive_boost_user, g_emissive_boost_auto, cb_luma_global_settings.GameSettings.EmissiveBoost, 1.f, 4.f, 2.f, [this]
         { return GetAppliedEmissiveBoost(); }, "Brightens glowing materials (neon, signs, lamps) using the game's per material glow mask. The value is a multiplier on emissive surfaces. 1 = vanilla. Default: Auto.", "Multiplier on the emissive term of surfaces, masked by the game's per material glow mask (neon, signs, lamps), applied before the display rolloff. 1 = vanilla. Default: Auto.", "Auto follows your Peak Brightness, the scene Paper White and the Rolloff Strength, so glowing materials keep the same relative brightness on any display. The value is a multiplier on emissive surfaces (2.0 at 1000 nits). Default: On.", "Auto puts a reference neon (1.5 x paper white x boost 2.0 = 3.0 paper whites, after the rolloff, on a 1000 nit display with 203 nit paper white) at the same PQ position between paper white and peak on your display, inverting the rolloff for your Peak Brightness, scene Paper White and Rolloff Strength. Boost = result / 1.5, clamped to 1-4; 1 when the peak is at or below paper white. UI brightness is not involved. Default: On.");
      draw_boost("Moon & Sky Highlights##SkyHighlightBoost", "Auto##SkyHighlightBoostAuto", "SkyHighlightBoost", "SkyHighlightBoostAuto", g_sky_boost_user, g_sky_boost_auto, cb_luma_global_settings.GameSettings.SkyHighlightBoost, 1.f, 8.f, 4.f, [this]
         { return GetAppliedSkyHighlightBoost(); }, "Expands the brightest sky texels (the moon) above paper white and gives them a bloom glow. The value is the highlight peak in multiples of paper white. 1 = vanilla. Default: Auto.", "Expands the brightest sky texels (the moon) toward this many paper whites, before the display rolloff, and gives them a bloom glow. 1 = vanilla. Default: Auto.", "Auto follows your Peak Brightness, the scene Paper White and the Rolloff Strength. The value is the highlight peak in multiples of paper white (4x at 1000 nits). Default: On.", "Auto puts a reference moon highlight (4.0 paper whites, after the rolloff, on a 1000 nit display with 203 nit paper white) at the same PQ position between paper white and peak on your display, inverting the rolloff for your Peak Brightness, scene Paper White and Rolloff Strength. Clamped to 1-8; 1 when the peak is at or below paper white. UI brightness is not involved. Default: On.");
      draw_boost("FX Highlights##FXHighlightBoost", "Auto##FXHighlightBoostAuto", "FXHighlightBoost", "FXHighlightBoostAuto", g_fx_boost_user, g_fx_boost_auto, cb_luma_global_settings.GameSettings.FXHighlightBoost, 1.f, 8.f, 3.f, [this]
         { return GetAppliedFXHighlightBoost(); }, "Expands the brightest texels of particles and effects (fire, sparks, light glows) above paper white; dim smoke and dust stay as they are. The value is the highlight peak in multiples of paper white. 1 = vanilla. Default: Auto.", "Expands the brightest texels of particles and effects (fire, sparks, light glows) toward this many paper whites, before the display rolloff; dim smoke and dust stay as they are. 1 = vanilla. Default: Auto.", "Auto follows your Peak Brightness, the scene Paper White and the Rolloff Strength. The value is the highlight peak in multiples of paper white (3x at 1000 nits). Default: On.", "Auto puts a reference FX highlight (3.0 paper whites, after the rolloff, on a 1000 nit display with 203 nit paper white) at the same PQ position between paper white and peak on your display, inverting the rolloff for your Peak Brightness, scene Paper White and Rolloff Strength. Clamped to 1-8; 1 when the peak is at or below paper white. UI brightness is not involved. Default: On.");
      ImGui::EndDisabled();

      // Image Quality: the scene renders at the render scale and DLSS / FSR take it to the output size, sharpening runs after them
      ImGui::SeparatorText("Image Quality");
      const bool sr_available = device_data.sr_type == SR::Type::DLSS || device_data.sr_type == SR::Type::FSR || device_data.sr_type == SR::Type::FSR_4;
      if (!sr_available)
         ImGui::TextDisabled("%s", "Off: select DLSS or FSR in Super Resolution");
      ImGui::BeginDisabled(!sr_available);
      if (ImGui::SliderInt("Render Scale##RenderScale", &g_render_scale_percent, min_render_scale_percent, default_render_scale_percent, "%d%%", ImGuiSliderFlags_AlwaysClamp))
         reshade::set_config_value(runtime, NAME, "RenderScale", g_render_scale_percent);
      tooltip("Renders the 3D scene at this percentage of your resolution, then DLSS or FSR upscales it. Post-processing, bloom and UI stay at full resolution. 100% is native, 67% is about Quality, 50% is about Performance. Default: 100%.",
         "Renders the scene (and its ambient occlusion) at this percentage of the output size before DLSS/FSR upscaling. Post-processing, bloom and UI stay at full resolution. 100% is native (DLAA), 67% about Quality, 50% about Performance. Below 100% adds a negative texture mip bias. Default: 100%.");
      DrawResetButton(g_render_scale_percent, default_render_scale_percent, "RenderScale", runtime);
      ImGui::EndDisabled();

      bool anisotropic_16x = BatmanTexFilter::g_anisotropic_16x != 0;
      if (ImGui::Checkbox("16x Anisotropic Filtering##AnisotropicFiltering16x", &anisotropic_16x))
      {
         BatmanTexFilter::g_anisotropic_16x = anisotropic_16x ? 1u : 0u;
         reshade::set_config_value(runtime, NAME, "AnisotropicFiltering16x", BatmanTexFilter::g_anisotropic_16x);
      }
      tooltip("Sharper textures at a slant and in the distance (ground, walls, painted ink lines). Applies to the game's repeating textures. Default: On.",
         "Forces 16x anisotropic filtering on the game's trilinear / anisotropic pixel shader samplers with WRAP or MIRROR addressing (clamped screen and environment samplers are left alone). Off keeps the game's own filter. The render scale's negative mip bias is applied either way. Default: On.");
      DrawResetButton(BatmanTexFilter::g_anisotropic_16x, BatmanTexFilter::default_anisotropic_16x, "AnisotropicFiltering16x", runtime);

      ImGui::BeginDisabled(!sr_available);
      if (ImGui::SliderFloat("Sharpening##RCASSharpness", &g_rcas_sharpness, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp))
         reshade::set_config_value(runtime, NAME, "RCASSharpness", g_rcas_sharpness);
      tooltip("Sharpens the image after DLSS / FSR. 0 is off. Default: 0.",
         "AMD FidelityFX RCAS after DLSS / FSR (not applied without them). 0 = off. Default: 0.");
      DrawResetButton(g_rcas_sharpness, default_rcas_sharpness, "RCASSharpness", runtime);
      ImGui::EndDisabled();

      // SDR Output: requires Luma tonemap and SDR output
      begin_section("SDR Output", luma_tonemap && !hdr, luma_tonemap ? "Off: HDR output is already dithered." : needs_luma_tonemap);
      bool dithering = cb_luma_global_settings.GameSettings.Dithering > 0.f;
      if (ImGui::Checkbox("Dithering##Dithering", &dithering))
      {
         cb_luma_global_settings.GameSettings.Dithering = dithering ? 1.f : 0.f;
         reshade::set_config_value(runtime, NAME, "Dithering", cb_luma_global_settings.GameSettings.Dithering);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("Hides color banding in dark gradients. Default: On.",
         "Triangular noise of one 8 bit sRGB step on the final output, which the OS stores at 8 bits in SDR, varying every frame. The mod renders at 16 bits internally, so this removes the banding added by the last quantization. Default: On.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.Dithering, default_luma_global_game_settings.Dithering, "Dithering", runtime))
         device_data.cb_luma_global_settings_dirty = true;
      bool sdr_tonemap = cb_luma_global_settings.GameSettings.SDRTonemap > 0.f;
      if (ImGui::Checkbox("SDR Tonemap##SDRTonemap", &sdr_tonemap))
      {
         cb_luma_global_settings.GameSettings.SDRTonemap = sdr_tonemap ? 1.f : 0.f;
         reshade::set_config_value(runtime, NAME, "SDRTonemap", cb_luma_global_settings.GameSettings.SDRTonemap);
         device_data.cb_luma_global_settings_dirty = true;
      }
      tooltip("Keeps detail in bright highlights by easing them into white instead of clipping them like the original game. Default: Off (vanilla).",
         "SDR only. Runs the unclipped HDR tonemap path, then a per channel C-infinity rolloff to SDR white in the final pass (identity up to 0.8). Off = the original hard clip. Default: Off.");
      if (DrawResetButton(cb_luma_global_settings.GameSettings.SDRTonemap, default_luma_global_game_settings.SDRTonemap, "SDRTonemap", runtime))
         device_data.cb_luma_global_settings_dirty = true;
      ImGui::EndDisabled();

      // Advanced: rarely changed options, each keeping the conditions of what it affects
      if (ImGui::TreeNode("Advanced"))
      {
         if (!luma_tonemap)
            ImGui::TextDisabled("%s", needs_luma_tonemap);
         else if (!hdr)
            ImGui::TextDisabled("%s", "Rolloff Mode off: needs HDR output.");
         ImGui::BeginDisabled(!(luma_tonemap && hdr));
         const char* highlights_rolloff_mode_items[] = {"Max Channel (keeps hue)", "Per Channel (vanilla-like)"};
         int highlights_rolloff_mode = static_cast<int>(cb_luma_global_settings.GameSettings.HighlightsRolloffMode);
         if (ImGui::Combo("Rolloff Mode##HighlightsRolloffMode", &highlights_rolloff_mode, highlights_rolloff_mode_items, IM_ARRAYSIZE(highlights_rolloff_mode_items)))
         {
            cb_luma_global_settings.GameSettings.HighlightsRolloffMode = static_cast<uint32_t>(highlights_rolloff_mode);
            reshade::set_config_value(runtime, NAME, "HighlightsRolloffMode", cb_luma_global_settings.GameSettings.HighlightsRolloffMode);
            device_data.cb_luma_global_settings_dirty = true;
         }
         tooltip("Max Channel keeps the hue and saturation of bright colors. Per Channel desaturates very bright colors toward white, like film. Default: Per Channel.",
            "Max Channel scales RGB by the rolled off largest channel (CInfinityRollOff::MaxChannel), keeping ratios. Per Channel applies the same curve to each BT.2020 channel (CInfinityRollOff::Apply), desaturating very bright colors toward white. Default: Per Channel.");
         if (DrawResetButton(cb_luma_global_settings.GameSettings.HighlightsRolloffMode, default_luma_global_game_settings.HighlightsRolloffMode, "HighlightsRolloffMode", runtime))
            device_data.cb_luma_global_settings_dirty = true;
         ImGui::EndDisabled();

         ImGui::BeginDisabled(!luma_tonemap);
         bool bloom_wide_blur = cb_luma_global_settings.GameSettings.BloomWideBlur != 0;
         if (ImGui::Checkbox("Bloom Wide Blur##BloomWideBlur", &bloom_wide_blur))
         {
            cb_luma_global_settings.GameSettings.BloomWideBlur = bloom_wide_blur ? 1u : 0u;
            reshade::set_config_value(runtime, NAME, "BloomWideBlur", cb_luma_global_settings.GameSettings.BloomWideBlur);
            device_data.cb_luma_global_settings_dirty = true;
         }
         tooltip("Wider, softer 9 tap gaussian glow instead of the game's 5 tap blur. Works in SDR and HDR. Default: Off.",
            "Replaces the game's 5 tap bloom blur with a 9 tap gaussian (wider radius, softer falloff). Works in SDR and HDR. Default: Off.");
         if (DrawResetButton(cb_luma_global_settings.GameSettings.BloomWideBlur, default_luma_global_game_settings.BloomWideBlur, "BloomWideBlur", runtime))
            device_data.cb_luma_global_settings_dirty = true;
         ImGui::EndDisabled();
         ImGui::TreePop();
      }

      ImGui::NewLine();
      ImGui::Separator();
      if (ImGui::Checkbox("Enthusiast Tooltips##EnthusiastTooltips", &g_enthusiast_tooltips))
         reshade::set_config_value(runtime, NAME, "EnthusiastTooltips", g_enthusiast_tooltips);
      tooltip("Shows technical descriptions of how each option works instead of these short ones. Default: Off.",
         "Technical descriptions of how each option works. Off shows short, plain ones. Default: Off.");

      // Credits and links, at the bottom of the menu
      ImGui::NewLine();
      ImGui::Separator();
      ImGui::TextUnformatted("Luma For Batman The Telltale Series Made By Ostad");
      ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(255, 94, 91, 255)); // Ko-fi red
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(255, 116, 113, 255));
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(255, 138, 135, 255));
      ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
      if (ImGui::Button("Support me on Ko-fi"))
         ShellExecuteA(nullptr, "open", "https://ko-fi.com/ostadgaming", nullptr, nullptr, SW_SHOWNORMAL);
      ImGui::PopStyleColor(4);
      ImGui::SameLine();
      ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(88, 101, 242, 255)); // Discord blurple
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(110, 121, 245, 255));
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(132, 141, 247, 255));
      ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
      if (ImGui::Button("Join the HDR Den Discord"))
      {
         // Unique link for Luma's HDR Den (tracks the origin of people joining); do not share for other purposes.
         static const std::string discord_link = std::string("https://discord.gg/J9fM") + std::string("3EVuEZ");
         ShellExecuteA(nullptr, "open", discord_link.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      }
      ImGui::PopStyleColor(4);
   }

   void PrintImGuiAbout() override
   {
      // Remember to credit Luma developers, the game mod creators, and all third party code that is used (plus, optionally, testers too)
      ImGui::Text("Batman The Telltale Series Luma mod");
      ImGui::Text("Mod made by Ostad.");
      ImGui::Text("Upscaling: NVIDIA DLSS, AMD FidelityFX Super Resolution 3 and 4, and Intel XeSS.");
      ImGui::Text("Sharpening: AMD FidelityFX RCAS.");
      ImGui::Text("Built on the Luma framework by Pumbo (github.com/Filoppi/Luma-Framework).");
   }
};

// This is where everything starts from, the very first call to the dll.
BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
   if (ul_reason_for_call == DLL_PROCESS_ATTACH)
   {
      // Setup the globals (e.g. name etc). It's good to do this stuff before registering the ReShade addon, to make sure the names are up to date.
      const char* project_name = PROJECT_NAME;
      const char* cleared_project_name = (project_name[0] == '_') ? (project_name + 1) : project_name; // Remove the potential "_" at the beginning. This can include spaces!

      uint32_t mod_version = 1; // Increase this to reset the game settings and shader binaries after making large changes to your mod
      Globals::SetGlobals(cleared_project_name, "Batman The Telltale Series Luma mod", "", mod_version);

      // The following can be toggled in the dev settings (it generally only fully applies after changing the game's resolution).
      // Default these to "false" for the mod to not do "anything" that might cause issues with the game by default.
      swapchain_format_upgrade_type = TextureFormatUpgradesType::AllowedEnabled;
      force_vanilla_swapchain_linear = true; // The game writes the swapchain through an sRGB view: vanilla output was sRGB encoded by the hardware.
      use_os_reference_white_level = false;  // Explicit Scene and UI Paper White sliders (the OS reference white mode only shows one), as the UI is separated
      // UI separation: the UI draws are redirected by the mod itself (see "TryDrawUIOnUITexture()"), so "shader_hashes_UI" stays empty, which keeps Core from redirecting anything.
      enable_ui_separation = true;
      ui_separation_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      ui_separation_use_ui_hashes_only = true;
      texture_format_upgrades_type = TextureFormatUpgradesType::AllowedEnabled;
      // Texture upgrades (8 bit unorm and 11 bit float etc to 16 bit float)
      texture_upgrade_formats = {
         reshade::api::format::r8g8b8a8_unorm,
         reshade::api::format::r8g8b8a8_unorm_srgb,
         reshade::api::format::r8g8b8a8_typeless,
         reshade::api::format::r8g8b8x8_unorm,
         reshade::api::format::r8g8b8x8_unorm_srgb,
         reshade::api::format::b8g8r8a8_unorm,
         reshade::api::format::b8g8r8a8_unorm_srgb,
         reshade::api::format::b8g8r8a8_typeless,
         reshade::api::format::b8g8r8x8_unorm,
         reshade::api::format::b8g8r8x8_unorm_srgb,
         reshade::api::format::b8g8r8x8_typeless,

         reshade::api::format::r10g10b10a2_unorm,
         reshade::api::format::r10g10b10a2_typeless,

         // reshade::api::format::r16g16b16a16_unorm,

         reshade::api::format::r11g11b10_float,
      };
      // Set this to the size and type of the main color grading LUT you might want to upgrade (optional)
      texture_format_upgrades_lut_size = 32;
      texture_format_upgrades_lut_dimensions = LUTDimensions::_2D;
      // In case the textures failed to upgrade, tweak the filtering conditions to be more lenient (e.g. aspect ratio checks etc).
      texture_format_upgrades_2d_size_filters = 0 | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainResolution | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainAspectRatio;

#if DEVELOPMENT // If you want to track any shader names over time, you can hardcode them here by hash (they can be a useful reference in the pipeline)
      forced_shader_names.emplace(std::stoul("FD2925B4", nullptr, 16), "Tracked Shader Name");
#endif

#if !DEVELOPMENT // Put shaders that a previous version of the mod used but has ever since been deleted here, so that users updating the mod from an older version won't accidentally load them
      old_shader_file_names.emplace("Bloom_0xDC9373A8.ps_5_0.hlsl");
#endif

      // Create your game sub-class instance (it will be automatically destroyed on exit).
      // You do not need to do this if you have no custom data to store.
      game = new BatmanTheTelltaleSeries();
   }

   CoreMain(hModule, ul_reason_for_call, lpReserved);

   return TRUE;
}
