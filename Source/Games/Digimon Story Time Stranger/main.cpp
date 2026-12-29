// Specify a define with the name of the game here (GAME_*).
// This is optional but can be used to hardcode custom (per game) behaviours in the core library,
// or other reasons. We can't automate it through the project define system (based on the project name) because
// we need these defines to be upper case and space free.
#define GAME_DIGIMON_STORY_TIME_STRANGER 1

//// Define all the global "core" defines before including its files: ////

// Enable support for Geometry Shaders (GS), rather rare.
#define GEOMETRY_SHADER_SUPPORT 0

// Enable to stop "You can now attach the debugger" popup.
#define DISABLE_AUTO_DEBUGGER 0

// DLSS/FSR are toggled via the "Luma Properties" page in the project properties (UseLumaNGX/UseLumaFSR).

// We take over the TAA pass by calling the original draw ourselves and then running DLSS
// on its output. That requires the framework to hand us the original draw lambda, which
// is only wired up when this is enabled.
#define ENABLE_POST_DRAW_DISPATCH_CALLBACK 1

// Instead of "manually" including the "core" library, we simply include its main code file (which is a header).
#include "..\..\Core\core.hpp"
#include "../../External/reshade/deps/minhook/include/MinHook.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <intrin.h>
#include <mutex>
#include <set>

// RC-M2: conservative negative mip LOD bias for supersampled (render scale < 1) samplers.
// Restores texture crispness under DLSS while staying shallow enough to avoid distant moire.
static float ComputeConservativeSrMipLodBias(float render_scale)
{
   if (render_scale <= 0.05f || render_scale >= 0.99f)
      return 0.0f;
   const float raw = std::clamp(0.5f * std::log2f(render_scale), -0.5f, 0.0f);
   // Quantise to 0.05 so the sampler cache sees at most 11 discrete keys (never hits D3D11's 4096 limit).
   return std::roundf(raw * 20.0f) / 20.0f;
}

// Adopts a reference we already own (Get* returns +1) without adding another one.
template <typename T>
static com_ptr<T> AdoptComPtr(T* object)
{
   return com_ptr<T>(object, true);
}

// HDR display parameters (headers include order below depends on these).
static float s_hdr_paper_white = 250.f;
static float s_hdr_peak_white = 1000.f;
static float s_hdr_contrast = 1.f;
static float s_hdr_gamma = 1.f;
static int s_hdr_tonemap = 0;
static float s_fsr_sharpness = 0.5f;
static const char* const s_hdr_config_section = "Luma HDR";
static const char* const s_hdr_tonemap_names = "Off\0Reinhard\0ACES\0Hable\0GT\0";

// Shared camera/TAA/sticky state required before the subsystem headers are included.
constexpr int kTaaCbMax = 256;
static float g_taa_cb[kTaaCbMax] = {};
static volatile LONG g_taa_cb_len = 0;
constexpr int kRefWindow = 60;
static float g_taa_cam[16] = {};
static volatile LONG g_taa_cam_valid = 0;
static volatile LONG g_pass_frame_id = 0;
constexpr int kSlotProbeMax = 14;
static volatile LONG g_matjit_mode = 38;

#include "hdr_swapchain.h"
#include "sampler_upgrade.h"
#include "render_scale_hook.h"
#include "camera_jitter.h"
#include "sticky_cb_delivery.h"

static bool ReadIniString(const char* key, char* out, size_t out_size)
{
   if (out == nullptr || out_size == 0)
      return false;
   char buf[128] = {};
   size_t len = sizeof(buf);
   if (!reshade::get_config_value(nullptr, s_sr_config_section, key, buf, &len))
      return false;
   buf[sizeof(buf) - 1] = '\0';
   char* start = buf;
   while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n')
      ++start;
   char* end = start + strlen(start);
   while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n'))
      --end;
   *end = '\0';
   if (*start == '\0')
      return false;
   strncpy_s(out, out_size, start, _TRUNCATE);
   return true;
}

static bool ReadIniInt(const char* key, int& out)
{
   char text[128] = {};
   if (!ReadIniString(key, text, sizeof(text)))
      return false;
   char* end = nullptr;
   const long value = strtol(text, &end, 10);
   if (end == text)
      return false;
   out = (int)value;
   return true;
}

struct DigimonSTTSGameDeviceData final : public GameDeviceData
{
   bool has_drawn_tonemap = false;

   // Super resolution state
   com_ptr<ID3D11ShaderResourceView> depth_srv;  // R32_FLOAT view over the TAA depth output
   ID3D11Resource* depth_srv_owner = nullptr;
   bool sr_failure_logged = false;

   // Stage 2 "upscale at the end" state: the TAA pass is the last place that knows the
   // depth and motion vectors, so they are mirrored here and consumed by the final
   // 1600x900 -> 2560x1440 composite pass.
   struct UpscaleState
   {
      com_ptr<ID3D11Texture2D> depth_copy;
      com_ptr<ID3D11Texture2D> mv_copy;
      com_ptr<ID3D11Texture2D> upscale_out;
      com_ptr<ID3D11ShaderResourceView> upscale_srv;
      ID3D11Resource* upscale_srv_owner = nullptr;

      // Camera history kept entirely on the GPU: the TAA pass' constant buffer segment is
      // copied into this buffer right after its draw, and next frame's shader reads it as
      // the previous camera. Replaces a blocking GPU -> CPU readback that cost ~4 ms.
      com_ptr<ID3D11Buffer> cam_persist;
      com_ptr<ID3D11ShaderResourceView> cam_persist_srv;
      bool cam_ready = false;
      UINT scene_w = 0;
      UINT scene_h = 0;
      bool captured = false;
      bool logged = false;

      // DIAG (HDR): the target the replacement composite PS writes into (the upgraded
      // back buffer), kept so OnPresent can mirror it back and log what really landed there.
      com_ptr<ID3D11Texture2D> composite_target;
      com_ptr<ID3D11Texture2D> composite_readback;

      // Display parameters for the replacement composite shader. The Luma settings cbuffer
      // (b13) reads as zero at that draw, so the numbers travel in a 2x1 texture bound at
      // t1 instead (the engine's own composite shader only ever used t0).
      com_ptr<ID3D11Texture2D> composite_params;
      com_ptr<ID3D11ShaderResourceView> composite_params_srv;

      // Pre-linearized composite source (R16G16B16A16_FLOAT) + UAV + lazily compiled CS.
      com_ptr<ID3D11Texture2D> linear_in;
      com_ptr<ID3D11UnorderedAccessView> linear_in_uav;
      ID3D11Texture2D* linear_in_uav_owner = nullptr;
      com_ptr<ID3D11ComputeShader> linearize_cs;
      bool linearize_cs_failed = false;

      // Fallback depth + camera capture for maps/cutscenes that skip TAA (0xC80536B1).
      // Captures full-res linear depth and camera cb0 from 0xA7BA72E0 (plus near/far from
      // 0x60F2C502) and synthesizes camera-only MVs + normalized inverted depth via CS.
      com_ptr<ID3D11Texture2D> fallback_depth_raw;
      com_ptr<ID3D11ShaderResourceView> fallback_depth_srv;
      ID3D11Texture2D* fallback_depth_srv_owner = nullptr;
      com_ptr<ID3D11Buffer> fallback_cam_curr;
      com_ptr<ID3D11ShaderResourceView> fallback_cam_curr_srv;
      com_ptr<ID3D11Buffer> fallback_cam_prev;
      com_ptr<ID3D11ShaderResourceView> fallback_cam_prev_srv;
      com_ptr<ID3D11Buffer> fallback_cb;
      com_ptr<ID3D11ComputeShader> fallback_mv_cs;
      bool fallback_mv_cs_failed = false;
      com_ptr<ID3D11UnorderedAccessView> mv_copy_uav;
      ID3D11Texture2D* mv_copy_uav_owner = nullptr;
      com_ptr<ID3D11UnorderedAccessView> depth_copy_uav;
      ID3D11Texture2D* depth_copy_uav_owner = nullptr;
      UINT fallback_w = 0;
      UINT fallback_h = 0;
      bool fallback_depth_ready = false;
      bool fallback_cam_prev_ready = false;
      LONG last_taa_frame = -1000;
      float fallback_near = 0.2f;
      float fallback_far = 100000.0f;
   };
   UpscaleState upscale;

   // Camera state, needed to build camera motion vectors
   struct CameraState
   {
      float right[4] = {};
      float up[4] = {};
      float front[4] = {};
      float pos[4] = {};
      bool valid = false;
   };
   CameraState cam_current;
   CameraState cam_previous;

   // Jitter injection state
   bool vp_offset_applied = false;
   bool jitter_used_this_frame = false;
   D3D11_VIEWPORT vp_original = {};
   D3D11_VIEWPORT vp_jittered = {};
   float jitter_px[2] = { 0.f, 0.f };
   uint32_t jitter_frame = 0;
};

// --- Production scene CB collection state -------------------------------------------
// Serialises SR upscale state accesses between the render thread (Capture*/RunFinalUpscale)
// and the present thread (live render-scale rebuilds / backend switches). Never held while
// calling apply_view_res().
static std::mutex s_sr_upscale_mutex;

// Releases the transient SR textures that depend on the render size. Size-independent objects
// (linearize_cs, fallback_mv_cs, composite_params) are kept.
static void ResetUpscaleTransientState(DigimonSTTSGameDeviceData& game_device_data)
{
   auto& state = game_device_data.upscale;
   state.captured = false;
   state.scene_w = 0;
   state.scene_h = 0;
   state.mv_copy.reset();
   state.depth_copy.reset();
   state.mv_copy_uav.reset();
   state.mv_copy_uav_owner = nullptr;
   state.depth_copy_uav.reset();
   state.depth_copy_uav_owner = nullptr;
   state.fallback_depth_raw.reset();
   state.fallback_depth_srv.reset();
   state.fallback_depth_srv_owner = nullptr;
   state.fallback_w = 0;
   state.fallback_h = 0;
   state.fallback_depth_ready = false;
   state.fallback_cam_prev_ready = false;
   state.upscale_out.reset();
   state.upscale_srv.reset();
   state.upscale_srv_owner = nullptr;
   state.linear_in.reset();
   state.linear_in_uav.reset();
   state.linear_in_uav_owner = nullptr;
   state.logged = false;
}

// Wait for the GPU to finish all queued work on the immediate context, with a hard 200 ms cap
// so a stuck GPU can never freeze the present thread.
static void DrainGpuImmediateContext(ID3D11Device* native_device)
{
   if (native_device == nullptr)
      return;
   com_ptr<ID3D11DeviceContext> imm_ctx;
   native_device->GetImmediateContext(&imm_ctx);
   if (imm_ctx.get() == nullptr)
      return;
   imm_ctx->Flush();
   D3D11_QUERY_DESC qd = {};
   qd.Query = D3D11_QUERY_EVENT;
   com_ptr<ID3D11Query> event_query;
   if (FAILED(native_device->CreateQuery(&qd, &event_query)) || event_query.get() == nullptr)
      return;
   imm_ctx->End(event_query.get());
   const DWORD start = GetTickCount();
   BOOL done = FALSE;
   while (GetTickCount() - start < 200)
   {
      if (imm_ctx->GetData(event_query.get(), &done, sizeof(done), 0) == S_OK && done)
         break;
      SwitchToThread();
   }
   if (!done)
      imm_ctx->Flush();
}

static volatile LONG g_patch_draw_index = 0;
static volatile LONG g_sweep_sole = 0;
static volatile LONG g_force_sweep_map = 0;
static volatile LONG g_rescan_store = 0;

// Reads PS slot 0 respecting D3D11.1 constant buffer offsetting (the engine binds a
// huge shared pool and offsets into it, so PSGetConstantBuffers alone gives zeros).
static bool DiagReadPSConstantBuffer(ID3D11DeviceContext* ctx, std::vector<float>& out, UINT& first_out, UINT& num_out)
{
   out.clear();
   first_out = num_out = 0;

   com_ptr<ID3D11Buffer> cb;
   com_ptr<ID3D11DeviceContext1> ctx1;
   ctx->QueryInterface(&ctx1);
   if (ctx1.get() != nullptr)
      ctx1->PSGetConstantBuffers1(0, 1, &cb, &first_out, &num_out);
   else
      ctx->PSGetConstantBuffers(0, 1, &cb);

   if (cb.get() == nullptr)
      return false;

   D3D11_BUFFER_DESC desc = {};
   cb->GetDesc(&desc);

   UINT byte_offset = first_out * 16;
   UINT byte_width = 0;
   if (num_out == 0 || num_out == 0xFFFFFFFFu)
   {
      first_out = 0;
      num_out = desc.ByteWidth / 16;
      byte_offset = 0;
      byte_width = desc.ByteWidth;
   }
   else
   {
      byte_width = num_out * 16;
      if (byte_offset + byte_width > desc.ByteWidth)
         byte_width = desc.ByteWidth - byte_offset;
   }
   if (byte_width < 16 || byte_width > 65536)
      return false;

   D3D11_BUFFER_DESC staging_desc = desc;
   staging_desc.Usage = D3D11_USAGE_STAGING;
   staging_desc.BindFlags = 0;
   staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   staging_desc.MiscFlags = 0;
   staging_desc.StructureByteStride = 0;
   staging_desc.ByteWidth = byte_width;

   com_ptr<ID3D11Device> device;
   ctx->GetDevice(&device);
   com_ptr<ID3D11Buffer> staging;
   if (FAILED(device->CreateBuffer(&staging_desc, nullptr, &staging)))
      return false;

   D3D11_BOX box = { byte_offset, 0, 0, byte_offset + byte_width, 1, 1 };
   ctx->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, cb.get(), 0, &box);

   D3D11_MAPPED_SUBRESOURCE mapped = {};
   if (FAILED(ctx->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)))
      return false;

   out.resize(byte_width / 4);
   memcpy(out.data(), mapped.pData, byte_width);
   ctx->Unmap(staging.get(), 0);
   return true;
}

// Per-draw scene CB collection: captures the VS slot 0 binding plus the render target and
// has_dsv flag (Build 110) for the scene passes.
static void LearnExactCbBindingNocache(ID3D11DeviceContext* ctx)
{
   if (g_graph_width <= 0 || g_graph_height <= 0)
      return;

   if (g_scene_bind_ctx.ctx != ctx)
   {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() == nullptr)
      return;

   UINT vp_count = 1;
   D3D11_VIEWPORT vp = {};
   ctx->RSGetViewports(&vp_count, &vp);
   if (vp_count != 1 ||
       (unsigned int)vp.Width != (unsigned int)g_graph_width ||
       (unsigned int)vp.Height != (unsigned int)g_graph_height)
      return;

   ID3D11Buffer* cb = nullptr;
   UINT first = 0;
   UINT num = 0;
   g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, 1, &cb, &first, &num);
   if (cb == nullptr || num == 0)
      return;
   cb->Release();
   AddSceneCbBinding((uint64_t)(uintptr_t)cb, first, num, vp.Width, vp.Height);
}

// Probes every vertex CB slot, remembers the pass each bind feeds (rt0) and whether the
// pass binds a depth-stencil view (has_dsv).
static void LearnExactCbBindingSlots(ID3D11DeviceContext* ctx)
{
   if (g_graph_width <= 0 || g_graph_height <= 0)
      return;

   if (g_scene_bind_ctx.ctx != ctx)
   {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() == nullptr)
      return;

   UINT vp_count = 1;
   D3D11_VIEWPORT vp = {};
   ctx->RSGetViewports(&vp_count, &vp);
   if (vp_count != 1 ||
       (unsigned int)vp.Width != (unsigned int)g_graph_width ||
       (unsigned int)vp.Height != (unsigned int)g_graph_height)
      return;

   ID3D11Buffer* cbs[kSlotProbeMax] = {};
   UINT firsts[kSlotProbeMax] = {};
   UINT nums[kSlotProbeMax] = {};
   g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, kSlotProbeMax, cbs, firsts, nums);

   uint64_t rt0 = 0;
   uint8_t has_dsv = 0;
   {
      com_ptr<ID3D11RenderTargetView> rtv;
      com_ptr<ID3D11DepthStencilView> dsv;
      ctx->OMGetRenderTargets(1, &rtv, &dsv);
      if (rtv.get() != nullptr)
      {
         com_ptr<ID3D11Resource> res;
         rtv->GetResource(&res);
         rt0 = (uint64_t)(uintptr_t)res.get();
      }
      has_dsv = (dsv.get() != nullptr) ? 1 : 0;
   }

   for (int slot = 0; slot < kSlotProbeMax; ++slot)
   {
      ID3D11Buffer* cb = cbs[slot];
      if (cb == nullptr)
         continue;
      if (nums[slot] != 0)
         AddSceneCbBinding((uint64_t)(uintptr_t)cb, firsts[slot], nums[slot], vp.Width, vp.Height,
            slot, rt0, has_dsv);
      cb->Release();
   }
}

class DigimonSTTSGame final : public Game
{
   // Optional helper to hide ugly casts
   static DigimonSTTSGameDeviceData& GetGameDeviceData(DeviceData& device_data)
   {
      return *static_cast<DigimonSTTSGameDeviceData*>(device_data.game);
   }

public:
   // You can define any data to initialize once here
   void OnInit(bool async) override
   {
      std::vector<ShaderDefineData> game_shader_defines_data = {
         {"TONEMAP_TYPE", /*default value*/ '1', true, false, /*tooltip*/ "0 - Vanilla SDR\n1 - Luma HDR (Vanilla+)", /*max value*/ 1},
      };
      shader_defines_data.append_range(game_shader_defines_data);
      assert(shader_defines_data.size() < MAX_SHADER_DEFINES);

      // HDR: the engine's final composite is an identity at its default settings, so what Luma
      // receives is the raw linear scene colour (mid grey 0.18), not a gamma encoded image.
      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('1');
      GetShaderDefineData(EARLY_DISPLAY_ENCODING_HASH).SetDefaultValue('0');
      GetShaderDefineData(VANILLA_ENCODING_TYPE_HASH).SetDefaultValue('1');
      GetShaderDefineData(GAMUT_MAPPING_TYPE_HASH).SetDefaultValue('0');
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('1');
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('0');

      luma_settings_cbuffer_index = 13;
      luma_data_cbuffer_index = 12;
      luma_ui_cbuffer_index = -1;

      default_luma_global_game_settings.GameSetting01 = cb_luma_global_settings.GameSettings.GameSetting01 = 0.5f;
      default_luma_global_game_settings.GameSetting02 = cb_luma_global_settings.GameSettings.GameSetting02 = 33;
   }

   // Only [Luma SR] in ReShade.ini is read. Production defaults are fixed to Ref38 + Sticky + P42.
   static void LoadLumaSrConfig()
   {
      g_inject_jitter = true;
      g_jitter_force_zero = false;
      g_jitter_via_matrix = true;
      g_sticky_enable = 2;
      g_sticky_motion_mode = 1;
      g_ref_swap_axes = false;
      g_ref_column_shift = true;
      g_ref_only_rt = true;
      g_p42_pair_big = true;
      g_p42_all = false;
      g_patch_every_map = true;
      InterlockedExchange(&g_matjit_mode, 38);

      int int_value = 0;
      if (ReadIniInt("EnableSR", int_value))
         g_enable_sr = (int_value != 0);

      float float_value = 0.0f;
      if (ReadIniFloat("RenderScale", float_value) && float_value > 0.05f && float_value <= 1.0f)
      {
         s_view_scale = float_value;
         s_pending_scale = float_value;
         s_applied_scale = float_value;
      }

      if (ReadIniInt("JitterMode", int_value) && int_value >= 0 && int_value <= 3)
      {
         g_inject_jitter = (int_value != 0);
         g_jitter_force_zero = (int_value == 2);
         g_jitter_via_matrix = (int_value == 3);
      }

      char summary[192];
      sprintf_s(summary,
         "SR: config scale=%.4f sr=%d jit=%d sticky=%ld mode=%ld",
         (double)s_view_scale, g_enable_sr ? 1 : 0,
         g_jitter_via_matrix ? 3 : (g_jitter_force_zero ? 2 : (g_inject_jitter ? 1 : 0)),
         (long)g_sticky_enable, (long)g_matjit_mode);
      reshade::log::message(reshade::log::level::info, summary);
   }

   // Called right after the addon is registered with ReShade and before the core
   // registers its own events, which is the only safe moment to add one of our own
   // (registering during device creation or present dispatch crashes this game).
   void OnLoad(std::filesystem::path& file_path, bool failed) override
   {
      // Stage 2: intercept the frame graph build so the passes can render below the
      // swapchain size. Installed here because this is the only safe registration
      // point for this game.
      InstallViewSizeHook();
      LoadLumaSrConfig();
      // Map/Unmap events are registered by DllMain after CoreMain returns.
   }

   // This needs to be overridden with your own "GameDeviceData" sub-class (destruction is automatically handled)
   void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      device_data.game = new DigimonSTTSGameDeviceData;
   }

   void OnDestroyDeviceData(DeviceData& device_data) override
   {
      DestroyDigimonDeviceSamplers(device_data.reshade_device);
      delete device_data.game;
      device_data.game = nullptr;
   }

   void OnInitDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      // RC-M2: seed the sampler mip LOD bias for the current render scale;
      // OnPresent keeps it in sync afterwards.
      const bool sr_active = (device_data.sr_type != SR::Type::None) && (s_applied_scale > 0.05f) && (s_applied_scale < 0.99f);
      device_data.texture_mip_lod_bias_offset = sr_active ? ComputeConservativeSrMipLodBias(s_applied_scale) : 0.0f;
   }

   void OnInitSwapchain(reshade::api::swapchain* swapchain) override
   {
      SyncSwapchainColorSpaceOnInit(swapchain);
   }

   // Sends the previous frame's camera to the TAA replacement shader through Luma's
   // per pass cbuffer (the shader reads "current" from the engine's own b0).
   void UpdateLumaInstanceDataCB(CB::LumaInstanceDataPadded& data, CommandListData& cmd_list_data, DeviceData& device_data) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      const auto& cam = game_device_data.cam_previous;

      data.GameData.PrevCamRight = { cam.right[0], cam.right[1], cam.right[2], cam.right[3] };
      data.GameData.PrevCamUp = { cam.up[0], cam.up[1], cam.up[2], cam.up[3] };
      data.GameData.PrevCamFront = { cam.front[0], cam.front[1], cam.front[2], cam.front[3] };
      data.GameData.PrevCamPos = { cam.pos[0], cam.pos[1], cam.pos[2], cam.pos[3] };
      data.GameData.OutputSize = { device_data.output_resolution.x, device_data.output_resolution.y };
      // DLSS convention (+x right, +y up), render pixels. The motion vectors reconstruct the
      // world from the depth of the jittered render, so they carry the jitter as if it were
      // camera motion; the shader subtracts this again to avoid compensating it twice.
      const LONG cur_frame = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
      if (JitterForcedOff() ||
          (g_jitter_via_matrix && InterlockedCompareExchange(&g_frame_geom_jit_writes[(uint32_t)cur_frame & 15u], 0, 0) == 0))
         data.GameData.JitterPx = { 0.0f, 0.0f };
      else
      {
         float jx = game_device_data.jitter_px[0];
         float jy = game_device_data.jitter_px[1];
         float fjx = 0.0f, fjy = 0.0f;
         if (GetFrameJitterPx((uint32_t)cur_frame, fjx, fjy))
         {
            jx = fjx;
            jy = fjy;
         }
         data.GameData.JitterPx = { jx * g_mv_jitter_factor,
                                    jy * g_mv_jitter_factor };
      }
      const float mv_w = (game_device_data.upscale.scene_w >= 32) ? (float)game_device_data.upscale.scene_w : device_data.render_resolution.x;
      const float mv_h = (game_device_data.upscale.scene_h >= 32) ? (float)game_device_data.upscale.scene_h : device_data.render_resolution.y;
      data.GameData.MvSize = { mv_w, mv_h };
      data.GameData.PrevCamValid = cam.valid ? 1.f : 0.f;
      // Pad0 doubles as "the GPU side camera history holds a usable previous frame", which
      // is the readback free path the shader prefers.
      data.GameData.Pad0 = game_device_data.upscale.cam_ready ? 1.f : 0.f;
   }

#if ENABLE_SR
   // Takes over the engine TAA pass with DLSS/FSR.
   // -------------------------------------------------------------------------
   // Stage 2: render below the swapchain size, upscale at the very end.
   // -------------------------------------------------------------------------
   static bool EnsureTexture(ID3D11Device* device, com_ptr<ID3D11Texture2D>& texture,
                             DXGI_FORMAT format, UINT width, UINT height, UINT bind_flags)
   {
      if (texture.get() != nullptr)
      {
         D3D11_TEXTURE2D_DESC existing = {};
         texture->GetDesc(&existing);
         if (existing.Width == width && existing.Height == height && existing.Format == format &&
             (existing.BindFlags & bind_flags) == bind_flags)
            return true;
      }

      D3D11_TEXTURE2D_DESC desc = {};
      desc.Width = width;
      desc.Height = height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = format;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = bind_flags;
      texture.reset();
      return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture));
   }

   // 2x1 RGBA32F holding the display parameters the replacement composite shader needs.
   // Returns false when it cannot be created; the shader then falls back to its defaults.
   static bool EnsureCompositeParams(ID3D11Device* device, DigimonSTTSGameDeviceData::UpscaleState& state)
   {
      // 2x1 now: pixel 0 carries display mode / paper white / peak white, pixel 1 the picture
      // parameters (contrast, gamma). EnsureTexture validates the size, so an older 1x1 texture
      // is replaced rather than silently reused, and the view follows it.
      ID3D11Texture2D* const previous = state.composite_params.get();
      if (!EnsureTexture(device, state.composite_params, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 1, D3D11_BIND_SHADER_RESOURCE))
         return false;
      if (state.composite_params.get() == previous && state.composite_params_srv.get() != nullptr)
         return true;

      D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
      srv_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
      srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      srv_desc.Texture2D.MipLevels = 1;
      state.composite_params_srv.reset();
      if (FAILED(device->CreateShaderResourceView(state.composite_params.get(), &srv_desc, &state.composite_params_srv)))
         return false;
      return true;
   }

   // Updates the 2x1 RGBA32F display/picture parameter texture for Composite_0xC0858664 and returns its SRV.
   static ID3D11ShaderResourceView* UpdateAndGetCompositeParamsSRV(
      ID3D11Device* native_device, ID3D11DeviceContext* native_device_context,
      DigimonSTTSGameDeviceData::UpscaleState& state, bool input_already_linear)
   {
      if (!EnsureCompositeParams(native_device, state))
         return nullptr;
      // tDisplay pixel 0 x: 0 = SDR (gamma 2.2 out, G22_NONE_P709), 1 = HDR10 BT.2020 PQ,
      // 2 = scRGB linear. SDR wins whenever the swapchain was not upgraded, the game/panel
      // is in SDR or the desktop is not in HDR.
      float composite_display_mode = 0.0f;
      if (!g_no_swapchain_upgrade && hdr_enabled_display &&
          cb_luma_global_settings.DisplayMode != DisplayModeType::SDR)
      {
         if (swapchain_upgrade_type == SwapchainUpgradeType::HDR10)
            composite_display_mode = 1.0f;
         else if (swapchain_upgrade_type == SwapchainUpgradeType::scRGB)
            composite_display_mode = 2.0f;
      }
      const float display_params[8] = {
         composite_display_mode,
         s_hdr_paper_white,
         s_hdr_peak_white,
         12345.f,
         s_hdr_contrast,
         s_hdr_gamma,
         (float)s_hdr_tonemap,
         input_already_linear ? 12346.f : 12345.f };
      native_device_context->UpdateSubresource(state.composite_params.get(), 0, nullptr, display_params, 0, 0);
      return state.composite_params_srv.get();
   }

   // Copies the TAA pass' constant buffer segment into the persistent camera buffer, on the
   // GPU. No readback, no stall: the shader consumes it next frame through t2.
   static void CaptureCameraHistory(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DigimonSTTSGameDeviceData::UpscaleState& state)
   {
      const UINT kCameraBytes = 4096;

      if (state.cam_persist.get() == nullptr)
      {
         D3D11_BUFFER_DESC buffer_desc = {};
         buffer_desc.ByteWidth = kCameraBytes;
         buffer_desc.Usage = D3D11_USAGE_DEFAULT;
         buffer_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
         if (FAILED(native_device->CreateBuffer(&buffer_desc, nullptr, &state.cam_persist)))
            return;

         D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
         srv_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
         srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
         srv_desc.Buffer.FirstElement = 0;
         srv_desc.Buffer.NumElements = kCameraBytes / 16;
         if (FAILED(native_device->CreateShaderResourceView(state.cam_persist.get(), &srv_desc, &state.cam_persist_srv)))
         {
            state.cam_persist.reset();
            return;
         }
      }

      com_ptr<ID3D11Buffer> cam_cb;
      UINT first = 0;
      UINT num = 0;
      com_ptr<ID3D11DeviceContext1> ctx1;
      native_device_context->QueryInterface(&ctx1);
      if (ctx1.get() != nullptr)
         ctx1->PSGetConstantBuffers1(0, 1, &cam_cb, &first, &num);
      else
         native_device_context->PSGetConstantBuffers(0, 1, &cam_cb);
      if (cam_cb.get() == nullptr)
         return;

      UINT bytes = 0;
      if (num == 0 || num == 0xFFFFFFFFu)
      {
         D3D11_BUFFER_DESC cb_desc = {};
         cam_cb->GetDesc(&cb_desc);
         first = 0;
         bytes = cb_desc.ByteWidth;
      }
      else
      {
         bytes = num * 16;
      }
      if (bytes > kCameraBytes)
         bytes = kCameraBytes;
      if (bytes < 128)
         return;

      D3D11_BOX box = { first * 16, 0, 0, first * 16 + bytes, 1, 1 };
      native_device_context->CopySubresourceRegion(state.cam_persist.get(), 0, 0, 0, 0, cam_cb.get(), 0, &box);
      state.cam_ready = true;
   }

   bool CaptureUpscaleInputs(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context,
                             DigimonSTTSGameDeviceData& game_device_data,
                             CommandListData& cmd_list_data, DeviceData& device_data,
                             bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func)
   {
      if (InterlockedCompareExchange(&s_sr_cooldown_frames, 0, 0) > 0)
         return false; // graph just rebuilt: let the engine draw untouched first
      std::lock_guard<std::mutex> sr_lock(s_sr_upscale_mutex);
      if (InterlockedCompareExchange(&s_sr_cooldown_frames, 0, 0) > 0)
         return false;

      com_ptr<ID3D11RenderTargetView> rtvs[3];
      native_device_context->OMGetRenderTargets(3, &rtvs[0], nullptr);

      com_ptr<ID3D11Resource> mv_resource;
      com_ptr<ID3D11Resource> depth_resource;
      if (rtvs[1].get() != nullptr) rtvs[1]->GetResource(&mv_resource);
      if (rtvs[2].get() != nullptr) rtvs[2]->GetResource(&depth_resource);

      auto& state = game_device_data.upscale;

      // Resolve the TAA targets before the draw so the instance cbuffer and the
      // replacement shader both see this frame's real render size.
      com_ptr<ID3D11Texture2D> mv_texture;
      com_ptr<ID3D11Texture2D> depth_texture;
      D3D11_TEXTURE2D_DESC mv_desc = {};
      D3D11_TEXTURE2D_DESC depth_desc = {};
      if (mv_resource.get() != nullptr && SUCCEEDED(mv_resource->QueryInterface(&mv_texture)))
         mv_texture->GetDesc(&mv_desc);
      if (depth_resource.get() != nullptr && SUCCEEDED(depth_resource->QueryInterface(&depth_texture)))
         depth_texture->GetDesc(&depth_desc);
      if (mv_desc.Width >= 32 && mv_desc.Height >= 32)
      {
         state.scene_w = mv_desc.Width;
         state.scene_h = mv_desc.Height;
      }

      // Camera history, GPU side: hand last frame's copy to the replacement shader (t2) so
      // it can reproject against the previous camera without any CPU readback.
      com_ptr<ID3D11ShaderResourceView> saved_prev_cam_srv;
      {
         ID3D11ShaderResourceView* raw_prev = nullptr;
         native_device_context->PSGetShaderResources(2, 1, &raw_prev);
         saved_prev_cam_srv = AdoptComPtr(raw_prev);
      }
      if (state.cam_ready && state.cam_persist_srv.get() != nullptr)
      {
         ID3D11ShaderResourceView* bind = state.cam_persist_srv.get();
         native_device_context->PSSetShaderResources(2, 1, &bind);
      }

      // Replacing the draw skips core's SetLumaConstantBuffers (core returns early on
      // DrawOrDispatchOverrideType::Replaced), so bind cb12 LumaData explicitly here.
      SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data,
                             reshade::api::shader_stage::pixel, LumaConstantBufferType::LumaData);
      updated_cbuffers = true;

      if (original_draw_dispatch_func != nullptr)
         (*original_draw_dispatch_func)();

      // Mirror this frame's camera cbuffer segment on the GPU; it is consumed next frame.
      // The SRV has to come off the slot first so the copy is not a read/write hazard.
      {
         ID3D11ShaderResourceView* unbind = nullptr;
         native_device_context->PSSetShaderResources(2, 1, &unbind);
         CaptureCameraHistory(native_device, native_device_context, state);
      }
      {
         ID3D11ShaderResourceView* restore_prev = saved_prev_cam_srv.get();
         native_device_context->PSSetShaderResources(2, 1, &restore_prev);
      }

      if (mv_resource.get() == nullptr || depth_resource.get() == nullptr)
         return false;

      if (mv_texture.get() == nullptr || depth_texture.get() == nullptr)
         return false;

      if (mv_desc.Width < 32 || mv_desc.Height < 32)
         return false;

      if (!EnsureTexture(native_device, state.mv_copy, DXGI_FORMAT_R16G16B16A16_FLOAT, mv_desc.Width, mv_desc.Height, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS) ||
          !EnsureTexture(native_device, state.depth_copy, DXGI_FORMAT_R32_FLOAT, depth_desc.Width, depth_desc.Height, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS))
         return false;

      native_device_context->CopyResource(state.mv_copy.get(), mv_resource.get());
      native_device_context->CopyResource(state.depth_copy.get(), depth_resource.get());

      state.scene_w = mv_desc.Width;
      state.scene_h = mv_desc.Height;
      state.captured = true;
      state.last_taa_frame = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
      state.fallback_cam_prev_ready = false;
      return true;
   }

   static bool SynthesizeViewProjFromCamera(const float cam[16], float near_z, float far_z, float out_vp[16])
   {
      const float tan_x = cam[7];
      const float tan_y = cam[11];
      if (!std::isfinite(tan_x) || !std::isfinite(tan_y) ||
          fabsf(tan_x) <= 1e-4f || fabsf(tan_y) <= 1e-4f ||
          near_z <= 1e-4f || far_z <= near_z + 1.0f)
         return false;

      const float px = cam[0], py = cam[1], pz = cam[2];
      const float rx = cam[4] / tan_x, ry = cam[5] / tan_x, rz = cam[6] / tan_x;
      const float ux = cam[8] / tan_y, uy = cam[9] / tan_y, uz = cam[10] / tan_y;
      const float fx = cam[12], fy = cam[13], fz = cam[14];

      const float a = far_z / (far_z - near_z);
      const float b = -(near_z * far_z) / (far_z - near_z);
      const float afx = a * fx, afy = a * fy, afz = a * fz;

      // Canonical row-major (v * M) layout matching MATJIT p42 can:
      out_vp[0] = rx;  out_vp[1] = ux;  out_vp[2] = afx;  out_vp[3] = fx;
      out_vp[4] = ry;  out_vp[5] = uy;  out_vp[6] = afy;  out_vp[7] = fy;
      out_vp[8] = rz;  out_vp[9] = uz;  out_vp[10] = afz; out_vp[11] = fz;
      out_vp[12] = -(px * rx + py * ry + pz * rz);
      out_vp[13] = -(px * ux + py * uy + pz * uz);
      out_vp[14] = -(px * afx + py * afy + pz * afz) + b;
      out_vp[15] = -(px * fx + py * fy + pz * fz);
      return true;
   }

   static bool EnsureFallbackCamBuffer(ID3D11Device* device, com_ptr<ID3D11Buffer>& buf, com_ptr<ID3D11ShaderResourceView>& srv)
   {
      if (buf.get() != nullptr && srv.get() != nullptr)
         return true;
      buf.reset();
      srv.reset();
      D3D11_BUFFER_DESC bd = {};
      bd.ByteWidth = 80; // 5 x float4: pos, right+tanX, up+tanY, front, jitter
      bd.Usage = D3D11_USAGE_DEFAULT;
      bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      if (FAILED(device->CreateBuffer(&bd, nullptr, &buf)))
         return false;
      D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
      sd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
      sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
      sd.Buffer.FirstElement = 0;
      sd.Buffer.NumElements = 5;
      if (FAILED(device->CreateShaderResourceView(buf.get(), &sd, &srv)))
      {
         buf.reset();
         return false;
      }
      return true;
   }

   static void CaptureFallbackDepthAndCamera(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context,
                                             DigimonSTTSGameDeviceData& game_device_data, bool want_cam_ref)
   {
      if (InterlockedCompareExchange(&s_sr_cooldown_frames, 0, 0) > 0)
         return;
      std::lock_guard<std::mutex> sr_lock(s_sr_upscale_mutex);
      if (InterlockedCompareExchange(&s_sr_cooldown_frames, 0, 0) > 0)
         return;
      auto& state = game_device_data.upscale;
      ID3D11ShaderResourceView* raw_srv = nullptr;
      native_device_context->PSGetShaderResources(0, 1, &raw_srv);
      com_ptr<ID3D11ShaderResourceView> depth_srv_in = AdoptComPtr(raw_srv);
      if (depth_srv_in.get() == nullptr)
         return;

      com_ptr<ID3D11Resource> depth_res;
      depth_srv_in->GetResource(&depth_res);
      com_ptr<ID3D11Texture2D> depth_tex;
      if (depth_res.get() == nullptr || FAILED(depth_res->QueryInterface(&depth_tex)) || depth_tex.get() == nullptr)
         return;

      D3D11_TEXTURE2D_DESC td = {};
      depth_tex->GetDesc(&td);
      if (td.SampleDesc.Count != 1 || td.MipLevels != 1 || td.ArraySize != 1 || td.Width < 32 || td.Height < 32)
         return;
      if (g_graph_width > 0 && g_graph_height > 0 &&
          (td.Width != (UINT)g_graph_width || td.Height != (UINT)g_graph_height))
         return;

      if (!EnsureTexture(native_device, state.fallback_depth_raw, td.Format, td.Width, td.Height, D3D11_BIND_SHADER_RESOURCE))
         return;
      if (state.fallback_depth_srv.get() == nullptr || state.fallback_depth_srv_owner != state.fallback_depth_raw.get())
      {
         state.fallback_depth_srv.reset();
         D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
         sd.Format = (td.Format == DXGI_FORMAT_R32_TYPELESS) ? DXGI_FORMAT_R32_FLOAT : td.Format;
         sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
         sd.Texture2D.MipLevels = 1;
         if (FAILED(native_device->CreateShaderResourceView(state.fallback_depth_raw.get(), &sd, &state.fallback_depth_srv)))
            return;
         state.fallback_depth_srv_owner = state.fallback_depth_raw.get();
      }
      native_device_context->CopyResource(state.fallback_depth_raw.get(), depth_tex.get());

      if (!EnsureFallbackCamBuffer(native_device, state.fallback_cam_curr, state.fallback_cam_curr_srv) ||
          !EnsureFallbackCamBuffer(native_device, state.fallback_cam_prev, state.fallback_cam_prev_srv))
         return;

      // Copy first 80 bytes of PS cb0 (wCameraPosition/Right/Up/Front/ProjJitter) on GPU.
      com_ptr<ID3D11Buffer> cam_cb;
      UINT first = 0, num = 0;
      com_ptr<ID3D11DeviceContext1> ctx1;
      native_device_context->QueryInterface(&ctx1);
      if (ctx1.get() != nullptr)
         ctx1->PSGetConstantBuffers1(0, 1, &cam_cb, &first, &num);
      else
         native_device_context->PSGetConstantBuffers(0, 1, &cam_cb);
      if (cam_cb.get() == nullptr)
         return;
      D3D11_BUFFER_DESC cbd = {};
      cam_cb->GetDesc(&cbd);
      const UINT src_off = (num == 0 || num == 0xFFFFFFFFu) ? 0u : (first * 16u);
      if (src_off + 80u > cbd.ByteWidth)
         return;
      D3D11_BOX box = { src_off, 0, 0, src_off + 80u, 1, 1 };
      native_device_context->CopySubresourceRegion(state.fallback_cam_curr.get(), 0, 0, 0, 0, cam_cb.get(), 0, &box);

      state.fallback_w = td.Width;
      state.fallback_h = td.Height;
      state.fallback_depth_ready = true;

      if (want_cam_ref)
      {
         std::vector<float> cam_data;
         UINT cb_first = 0, cb_num = 0;
         if (DiagReadPSConstantBuffer(native_device_context, cam_data, cb_first, cb_num) && cam_data.size() >= 16)
         {
            memcpy(game_device_data.cam_current.pos, &cam_data[0], sizeof(float) * 4);
            memcpy(game_device_data.cam_current.right, &cam_data[4], sizeof(float) * 4);
            memcpy(game_device_data.cam_current.up, &cam_data[8], sizeof(float) * 4);
            memcpy(game_device_data.cam_current.front, &cam_data[12], sizeof(float) * 4);
            game_device_data.cam_current.valid = true;
            memcpy(g_taa_cam, &cam_data[0], sizeof(float) * 16);
            InterlockedExchange(&g_taa_cam_valid, 1);

            float pub[16];
            if (SynthesizeViewProjFromCamera(cam_data.data(), state.fallback_near, state.fallback_far, pub) &&
                IsValidViewProj(pub))
            {
               UnjitterViewProj(pub);
               memcpy(g_taa_cb + kRefWindow, pub, sizeof(pub));
               RecordJitHist(pub);
               PublishJitRef(pub);
               InterlockedExchange(&g_taa_cb_len, kRefWindow + 16);
            }
         }
      }
   }

   static bool SynthesizeFallbackUpscaleInputs(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context,
                                               DigimonSTTSGameDeviceData& game_device_data)
   {
      auto& state = game_device_data.upscale;
      if (!state.fallback_depth_ready || state.fallback_w < 32 || state.fallback_h < 32 ||
          state.fallback_depth_srv.get() == nullptr ||
          state.fallback_cam_curr_srv.get() == nullptr ||
          state.fallback_cam_prev_srv.get() == nullptr)
         return false;

      if (state.fallback_mv_cs.get() == nullptr && !state.fallback_mv_cs_failed)
      {
         static const char* const kFallbackMvCsSource =
            "cbuffer FallbackParams : register(b0) {\n"
            "    float2 JitterPx;\n"
            "    float  HasPrev;\n"
            "    float  Pad0;\n"
            "};\n"
            "Texture2D<float>    tDepth   : register(t0);\n"
            "Buffer<float4>      tCurrCam : register(t1);\n"
            "Buffer<float4>      tPrevCam : register(t2);\n"
            "RWTexture2D<float4> uMv      : register(u0);\n"
            "RWTexture2D<float>  uDepth   : register(u1);\n"
            "static const float DEPTH_NEAR = 0.5;\n"
            "float2 ProjectToUv(float3 world, float4 cr, float4 cu, float4 cf, float4 cp) {\n"
            "    float3 v = world - cp.xyz;\n"
            "    float z = dot(v, cf.xyz);\n"
            "    if (z <= 1e-4) return float2(-1.0, -1.0);\n"
            "    float x = dot(v, cr.xyz);\n"
            "    float y = dot(v, cu.xyz);\n"
            "    float2 ndc = float2(x / (z * cr.w), y / (z * cu.w));\n"
            "    return ndc * float2(0.5, -0.5) + 0.5;\n"
            "}\n"
            "[numthreads(8,8,1)]\n"
            "void main(uint3 id : SV_DispatchThreadID) {\n"
            "    uint w, h; uDepth.GetDimensions(w, h);\n"
            "    if (id.x >= w || id.y >= h) return;\n"
            "    float linear_z = tDepth.Load(int3(id.xy, 0));\n"
            "    uDepth[id.xy] = saturate(DEPTH_NEAR / max(linear_z, 1e-4));\n"
            "    float2 mv_pixels = float2(0.0, 0.0);\n"
            "    if (HasPrev > 0.5) {\n"
            "        float2 uv = (float2(id.xy) + 0.5) / float2(w, h);\n"
            "        float2 ray = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);\n"
            "        float4 cp = tCurrCam[0];\n"
            "        float4 cr = tCurrCam[1];\n"
            "        float4 cu = tCurrCam[2];\n"
            "        float4 cf = tCurrCam[3];\n"
            "        float4 pp = tPrevCam[0];\n"
            "        float4 pr = tPrevCam[1];\n"
            "        float4 pu = tPrevCam[2];\n"
            "        float4 pf = tPrevCam[3];\n"
            "        float2 p = ray * float2(cr.w, cu.w);\n"
            "        float3 dir = cf.xyz + p.x * cr.xyz + p.y * cu.xyz;\n"
            "        float3 world = cp.xyz + dir * linear_z;\n"
            "        float2 uv_prev = ProjectToUv(world, pr, pu, pf, pp);\n"
            "        if (uv_prev.x >= 0.0 || uv_prev.y >= 0.0) {\n"
            "            mv_pixels = (uv_prev - uv) * float2(w, h) - JitterPx;\n"
            "        }\n"
            "    }\n"
            "    uMv[id.xy] = float4(mv_pixels, 0.0, 1.0);\n"
            "}\n";
         HMODULE compiler = LoadLibraryA("d3dcompiler_47.dll");
         if (compiler != nullptr)
         {
            typedef HRESULT (WINAPI *D3DCompileFn)(LPCVOID, SIZE_T, LPCSTR,
               const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT,
               ID3DBlob**, ID3DBlob**);
            D3DCompileFn compile_fn = (D3DCompileFn)(void*)GetProcAddress(compiler, "D3DCompile");
            ID3DBlob* blob = nullptr;
            ID3DBlob* errs = nullptr;
            if (compile_fn != nullptr &&
                SUCCEEDED(compile_fn(kFallbackMvCsSource, strlen(kFallbackMvCsSource), "fallback_mv.cs",
                   nullptr, nullptr, "main", "cs_5_0", 0, 0, &blob, &errs)) &&
                blob != nullptr)
            {
               com_ptr<ID3DBlob> holder = AdoptComPtr(blob);
               if (FAILED(native_device->CreateComputeShader(blob->GetBufferPointer(),
                  blob->GetBufferSize(), nullptr, &state.fallback_mv_cs)))
                  state.fallback_mv_cs.reset();
            }
            if (errs != nullptr)
               errs->Release();
            if (state.fallback_mv_cs.get() == nullptr)
               state.fallback_mv_cs_failed = true;
         }
         else
         {
            state.fallback_mv_cs_failed = true;
         }
      }
      if (state.fallback_mv_cs.get() == nullptr)
         return false;

      if (!EnsureTexture(native_device, state.mv_copy, DXGI_FORMAT_R16G16B16A16_FLOAT, state.fallback_w, state.fallback_h,
             D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS) ||
          !EnsureTexture(native_device, state.depth_copy, DXGI_FORMAT_R32_FLOAT, state.fallback_w, state.fallback_h,
             D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS))
         return false;

      if (state.mv_copy_uav.get() == nullptr || state.mv_copy_uav_owner != state.mv_copy.get())
      {
         state.mv_copy_uav.reset();
         D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {};
         ud.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
         ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
         if (FAILED(native_device->CreateUnorderedAccessView(state.mv_copy.get(), &ud, &state.mv_copy_uav)))
            return false;
         state.mv_copy_uav_owner = state.mv_copy.get();
      }
      if (state.depth_copy_uav.get() == nullptr || state.depth_copy_uav_owner != state.depth_copy.get())
      {
         state.depth_copy_uav.reset();
         D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {};
         ud.Format = DXGI_FORMAT_R32_FLOAT;
         ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
         if (FAILED(native_device->CreateUnorderedAccessView(state.depth_copy.get(), &ud, &state.depth_copy_uav)))
            return false;
         state.depth_copy_uav_owner = state.depth_copy.get();
      }
      if (state.fallback_cb.get() == nullptr)
      {
         D3D11_BUFFER_DESC cbd = {};
         cbd.ByteWidth = 16;
         cbd.Usage = D3D11_USAGE_DEFAULT;
         cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
         if (FAILED(native_device->CreateBuffer(&cbd, nullptr, &state.fallback_cb)))
            return false;
      }

      const LONG cur_frame = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
      float jx_mv = 0.0f, jy_mv = 0.0f;
      if (!JitterForcedOff() &&
          (!g_jitter_via_matrix || InterlockedCompareExchange(&g_frame_geom_jit_writes[(uint32_t)cur_frame & 15u], 0, 0) != 0))
      {
         float jx = game_device_data.jitter_px[0];
         float jy = game_device_data.jitter_px[1];
         float fjx = 0.0f, fjy = 0.0f;
         if (GetFrameJitterPx((uint32_t)cur_frame, fjx, fjy))
         {
            jx = fjx;
            jy = fjy;
         }
         jx_mv = jx * g_mv_jitter_factor;
         jy_mv = jy * g_mv_jitter_factor;
      }
      const float params[4] = { jx_mv, jy_mv, state.fallback_cam_prev_ready ? 1.0f : 0.0f, 0.0f };
      native_device_context->UpdateSubresource(state.fallback_cb.get(), 0, nullptr, params, 0, 0);

      ID3D11ComputeShader* saved_cs = nullptr;
      ID3D11Buffer* saved_cb = nullptr;
      ID3D11ShaderResourceView* saved_srvs[3] = {};
      ID3D11UnorderedAccessView* saved_uavs[2] = {};
      native_device_context->CSGetShader(&saved_cs, nullptr, nullptr);
      native_device_context->CSGetConstantBuffers(0, 1, &saved_cb);
      native_device_context->CSGetShaderResources(0, 3, saved_srvs);
      native_device_context->CSGetUnorderedAccessViews(0, 2, saved_uavs);

      ID3D11Buffer* cb_bind = state.fallback_cb.get();
      ID3D11ShaderResourceView* srv_binds[3] = {
         state.fallback_depth_srv.get(),
         state.fallback_cam_curr_srv.get(),
         state.fallback_cam_prev_srv.get()
      };
      ID3D11UnorderedAccessView* uav_binds[2] = {
         state.mv_copy_uav.get(),
         state.depth_copy_uav.get()
      };
      ID3D11ShaderResourceView* null_srvs[3] = {};
      ID3D11UnorderedAccessView* null_uavs[2] = {};

      native_device_context->CSSetShader(state.fallback_mv_cs.get(), nullptr, 0);
      native_device_context->CSSetConstantBuffers(0, 1, &cb_bind);
      native_device_context->CSSetShaderResources(0, 3, srv_binds);
      native_device_context->CSSetUnorderedAccessViews(0, 2, uav_binds, nullptr);
      native_device_context->Dispatch((state.fallback_w + 7) / 8, (state.fallback_h + 7) / 8, 1);

      // Unbind UAVs/SRVs before DLSS/FSR3 reads them as SRVs.
      native_device_context->CSSetUnorderedAccessViews(0, 2, null_uavs, nullptr);
      native_device_context->CSSetShaderResources(0, 3, null_srvs);
      native_device_context->CSSetShader(saved_cs, nullptr, 0);
      native_device_context->CSSetConstantBuffers(0, 1, &saved_cb);
      native_device_context->CSSetShaderResources(0, 3, saved_srvs);
      native_device_context->CSSetUnorderedAccessViews(0, 2, saved_uavs, nullptr);
      if (saved_cs != nullptr) saved_cs->Release();
      if (saved_cb != nullptr) saved_cb->Release();
      for (int i = 0; i < 3; ++i) if (saved_srvs[i] != nullptr) saved_srvs[i]->Release();
      for (int i = 0; i < 2; ++i) if (saved_uavs[i] != nullptr) saved_uavs[i]->Release();

      native_device_context->CopyResource(state.fallback_cam_prev.get(), state.fallback_cam_curr.get());
      state.fallback_cam_prev_ready = true;
      state.scene_w = state.fallback_w;
      state.scene_h = state.fallback_h;
      state.captured = true;
      return true;
   }

   // NOTE: the old RecreateSrInstance() called DLSS Deinit (NGX Shutdown1) + Init on every
   // render-scale change, which permanently leaked ~319 MiB VRAM per back-and-forth. The
   // feature/context is now rebuilt by core's UpdateSettings() (which releases the old feature
   // first) on the first frame after the cooldown, so no backend teardown is needed here.

   bool RunFinalUpscale(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context,
                        DeviceData& device_data, DigimonSTTSGameDeviceData& game_device_data,
                        std::function<void()>* original_draw_dispatch_func)
   {
      InterlockedIncrement(&g_up_calls);
      if (!g_enable_sr || device_data.sr_type == SR::Type::None || original_draw_dispatch_func == nullptr)
         return false;
      if (InterlockedCompareExchange(&s_sr_cooldown_frames, 0, 0) > 0)
      {
         InterlockedIncrement(&g_up_cooldown);
         return false; // graph was just rebuilt in place; let the engine settle first
      }
      std::lock_guard<std::mutex> sr_lock(s_sr_upscale_mutex);
      if (InterlockedCompareExchange(&s_sr_cooldown_frames, 0, 0) > 0)
      {
         InterlockedIncrement(&g_up_cooldown);
         return false;
      }
      auto& state = game_device_data.upscale;
      if (!state.captured && state.fallback_depth_ready)
         SynthesizeFallbackUpscaleInputs(native_device, native_device_context, game_device_data);
      if (!state.captured)
      {
         InterlockedIncrement(&g_up_no_capture);
         return false;
      }

      com_ptr<ID3D11RenderTargetView> rtv;
      native_device_context->OMGetRenderTargets(1, &rtv, nullptr);
      if (rtv.get() == nullptr)
      {
         InterlockedIncrement(&g_up_no_rtv);
         return false;
      }

      com_ptr<ID3D11Resource> out_resource;
      rtv->GetResource(&out_resource);
      com_ptr<ID3D11Texture2D> out_texture;
      if (out_resource.get() == nullptr || FAILED(out_resource->QueryInterface(&out_texture)))
         return false;

      D3D11_TEXTURE2D_DESC out_desc = {};
      out_texture->GetDesc(&out_desc);
      state.composite_target = out_texture.get(); // DIAG (HDR): sample it back in OnPresent
      // 86: a 4K output is not an exact multiple of the view size, so a 1-2 px shortfall is
      // rounding, not "this pass is not the final composite" (noCapture was 82% of the frames
      // on the 4K machine). Keep a 2 px tolerance and count the near misses apart, so a run can
      // tell a rounding miss from a real one.
      if (out_desc.Width + 2 <= state.scene_w || out_desc.Height + 2 <= state.scene_h)
      {
         InterlockedIncrement(&g_up_size);
         return false;
      }
      if (out_desc.Width <= state.scene_w || out_desc.Height <= state.scene_h)
         InterlockedIncrement(&g_up_size_tol);

      ID3D11ShaderResourceView* raw_source_srv = nullptr;
      native_device_context->PSGetShaderResources(0, 1, &raw_source_srv);
      com_ptr<ID3D11ShaderResourceView> source_srv = AdoptComPtr(raw_source_srv);
      if (source_srv.get() == nullptr)
         return false;

      com_ptr<ID3D11Resource> source_resource;
      source_srv->GetResource(&source_resource);
      if (source_resource.get() == nullptr)
         return false;

      // Transition frames can have a source texture whose size does not match the captured scene
      // size; never feed such a mismatch to DLSS/FSR3 (it would read out of bounds).
      UINT source_tex_w = 0;
      UINT source_tex_h = 0;
      {
         com_ptr<ID3D11Texture2D> source_tex;
         if (SUCCEEDED(source_resource->QueryInterface(&source_tex)) && source_tex.get() != nullptr)
         {
            D3D11_TEXTURE2D_DESC source_tex_desc = {};
            source_tex->GetDesc(&source_tex_desc);
            source_tex_w = source_tex_desc.Width;
            source_tex_h = source_tex_desc.Height;
         }
      }

      // Reject inconsistent transition frames before the linearize pass so a mismatched source
      // never triggers EnsureTexture(linear_in) reallocation or a compute dispatch.
      const UINT out_w = out_desc.Width;
      const UINT out_h = out_desc.Height;
      if (state.scene_w < 64 || state.scene_h < 64 || out_w < 64 || out_h < 64 ||
          state.scene_w > out_w || state.scene_h > out_h ||
          source_tex_w != state.scene_w || source_tex_h != state.scene_h)
      {
         InterlockedIncrement(&g_up_size);
         return false; // inconsistent transition frame: fall back to the original composite
      }

      // Linearize the gamma 2.2 composite source into an R16G16B16A16_FLOAT texture with a
      // tiny lazily compiled compute shader so DLSS consumes linear HDR input. The composite
      // shader is then told the input is already linear via the magic value 12346 in
      // display_params[7]. Any failure keeps the original source.
      bool linearized_ok = false;
      if (state.linearize_cs.get() == nullptr && !state.linearize_cs_failed)
      {
         static const char* const kLinearizeCsSource =
            "Texture2D<float4> tSrc : register(t0);\n"
            "RWTexture2D<float4> uDst : register(u0);\n"
            "[numthreads(8,8,1)]\n"
            "void main(uint3 id : SV_DispatchThreadID) {\n"
            "    uint w, h; uDst.GetDimensions(w, h);\n"
            "    if (id.x >= w || id.y >= h) return;\n"
            "    float4 c = tSrc.Load(int3(id.xy, 0));\n"
            "    uDst[id.xy] = float4(pow(max(c.rgb, 0.0), 2.2), c.a);\n"
            "}\n";
         HMODULE linearize_compiler = LoadLibraryA("d3dcompiler_47.dll");
         if (linearize_compiler != nullptr)
         {
            typedef HRESULT (WINAPI *LinearizeD3DCompileFn)(LPCVOID, SIZE_T, LPCSTR,
               const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT,
               ID3DBlob**, ID3DBlob**);
            LinearizeD3DCompileFn linearize_compile = (LinearizeD3DCompileFn)(void*)GetProcAddress(linearize_compiler, "D3DCompile");
            ID3DBlob* linearize_blob = nullptr;
            ID3DBlob* linearize_errs = nullptr;
            if (linearize_compile != nullptr &&
                SUCCEEDED(linearize_compile(kLinearizeCsSource, strlen(kLinearizeCsSource), "linearize.cs",
                   nullptr, nullptr, "main", "cs_5_0", 0, 0, &linearize_blob, &linearize_errs)) &&
                linearize_blob != nullptr)
            {
               com_ptr<ID3DBlob> linearize_blob_holder = AdoptComPtr(linearize_blob);
               if (FAILED(native_device->CreateComputeShader(linearize_blob->GetBufferPointer(),
                  linearize_blob->GetBufferSize(), nullptr, &state.linearize_cs)))
                  state.linearize_cs.reset();
            }
            if (linearize_errs != nullptr)
               linearize_errs->Release();
            if (state.linearize_cs.get() == nullptr)
               state.linearize_cs_failed = true;
         }
         else
         {
            state.linearize_cs_failed = true;
         }
      }
      if (state.linearize_cs.get() != nullptr)
      {
         D3D11_TEXTURE2D_DESC linearize_src_desc = {};
         com_ptr<ID3D11Texture2D> linearize_src_tex;
         if (SUCCEEDED(source_resource->QueryInterface(&linearize_src_tex)) && linearize_src_tex.get() != nullptr)
         {
            linearize_src_tex->GetDesc(&linearize_src_desc);
            const UINT linearize_src_w = linearize_src_desc.Width;
            const UINT linearize_src_h = linearize_src_desc.Height;
            if (linearize_src_w > 0 && linearize_src_h > 0 &&
                EnsureTexture(native_device, state.linear_in, DXGI_FORMAT_R16G16B16A16_FLOAT, linearize_src_w, linearize_src_h,
                   D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS))
            {
               if (state.linear_in_uav.get() == nullptr || state.linear_in_uav_owner != state.linear_in.get())
               {
                  state.linear_in_uav.reset();
                  D3D11_UNORDERED_ACCESS_VIEW_DESC linearize_uav_desc = {};
                  linearize_uav_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                  linearize_uav_desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
                  linearize_uav_desc.Texture2D.MipSlice = 0;
                  if (SUCCEEDED(native_device->CreateUnorderedAccessView(state.linear_in.get(),
                     &linearize_uav_desc, &state.linear_in_uav)))
                     state.linear_in_uav_owner = state.linear_in.get();
               }
               if (state.linear_in_uav.get() != nullptr)
               {
                  ID3D11ComputeShader* linearize_saved_cs = nullptr;
                  ID3D11ShaderResourceView* linearize_saved_cs_srv = nullptr;
                  ID3D11UnorderedAccessView* linearize_saved_cs_uav = nullptr;
                  native_device_context->CSGetShader(&linearize_saved_cs, nullptr, nullptr);
                  native_device_context->CSGetShaderResources(0, 1, &linearize_saved_cs_srv);
                  native_device_context->CSGetUnorderedAccessViews(0, 1, &linearize_saved_cs_uav);
                  ID3D11ShaderResourceView* linearize_src_raw = source_srv.get();
                  ID3D11UnorderedAccessView* linearize_uav_raw = state.linear_in_uav.get();
                  ID3D11ShaderResourceView* linearize_null_srv = nullptr;
                  ID3D11UnorderedAccessView* linearize_null_uav = nullptr;
                  native_device_context->CSSetShader(state.linearize_cs.get(), nullptr, 0);
                  native_device_context->CSSetShaderResources(0, 1, &linearize_src_raw);
                  native_device_context->CSSetUnorderedAccessViews(0, 1, &linearize_uav_raw, nullptr);
                  native_device_context->Dispatch((linearize_src_w + 7) / 8, (linearize_src_h + 7) / 8, 1);
                  // Unbind both before DLSS reads linear_in as an SRV: D3D11 silently refuses a
                  // resource that is still bound as a UAV.
                  native_device_context->CSSetUnorderedAccessViews(0, 1, &linearize_null_uav, nullptr);
                  native_device_context->CSSetShaderResources(0, 1, &linearize_null_srv);
                  native_device_context->CSSetShader(linearize_saved_cs, nullptr, 0);
                  native_device_context->CSSetShaderResources(0, 1, &linearize_saved_cs_srv);
                  native_device_context->CSSetUnorderedAccessViews(0, 1, &linearize_saved_cs_uav, nullptr);
                  if (linearize_saved_cs != nullptr)
                     linearize_saved_cs->Release();
                  if (linearize_saved_cs_srv != nullptr)
                     linearize_saved_cs_srv->Release();
                  if (linearize_saved_cs_uav != nullptr)
                     linearize_saved_cs_uav->Release();
                  linearized_ok = true;
               }
            }
         }
      }

      if (!EnsureTexture(native_device, state.upscale_out, DXGI_FORMAT_R16G16B16A16_FLOAT, out_w, out_h,
                         D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS))
         return false;

      if (state.upscale_srv.get() == nullptr || state.upscale_srv_owner != state.upscale_out.get())
      {
         state.upscale_srv.reset();
         D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
         srv_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
         srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
         srv_desc.Texture2D.MipLevels = 1;
         if (FAILED(native_device->CreateShaderResourceView(state.upscale_out.get(), &srv_desc, &state.upscale_srv)))
            return false;
         state.upscale_srv_owner = state.upscale_out.get();
      }

      if (state.mv_copy.get() == nullptr || state.depth_copy.get() == nullptr ||
          state.upscale_out.get() == nullptr)
         return false;

      auto sr_it = sr_implementations.find(device_data.sr_type);
      if (sr_it == sr_implementations.end() || sr_it->second.get() == nullptr)
         return false;
      SR::InstanceData* instance_data = device_data.GetSRInstanceData();
      if (instance_data == nullptr || !sr_it->second->HasInit(instance_data))
         return false;

      SR::SettingsData settings_data;
      settings_data.output_width = out_w;
      settings_data.output_height = out_h;
      settings_data.render_width = state.scene_w;
      settings_data.render_height = state.scene_h;
      settings_data.dynamic_resolution = false;
      // The composite input is linear scene colour (1.0 == SDR white, highlights up to ~3.2),
      // i.e. real HDR data, not tonemapped SDR. DLSS switches to its HDR feature flags and
      // FSR 3 to FFX_FSR3_ENABLE_HIGH_DYNAMIC_RANGE. Paper white scaling happens afterwards,
      // in the replacement composite shader.
      settings_data.hdr = true;
      settings_data.inverted_depth = true; // the replacement shader writes 1 = near
      settings_data.mvs_jittered = false;
      settings_data.mvs_x_scale = 1.f;
      settings_data.mvs_y_scale = 1.f;
      settings_data.auto_exposure = true;
      settings_data.render_preset = dlss_render_preset;

      if (!sr_it->second->UpdateSettings(instance_data, native_device_context, settings_data))
      {
         InterlockedIncrement(&g_up_settings);
         return false;
      }

      ID3D11RenderTargetView* no_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, no_rtvs, nullptr);

      SR::SuperResolutionImpl::DrawData draw_data;
      draw_data.source_color = linearized_ok ? state.linear_in.get() : source_resource.get();
      draw_data.output_color = state.upscale_out.get();
      draw_data.motion_vectors = state.mv_copy.get();
      draw_data.depth_buffer = state.depth_copy.get();
      draw_data.render_width = state.scene_w;
      draw_data.render_height = state.scene_h;
      draw_data.near_plane = 0.2f;
      draw_data.far_plane = 100000.f;
      // FSR RCAS strength, from the Luma panel "FSR Sharpness" slider (DLSS ignores it).
      draw_data.user_sharpness = s_fsr_sharpness;
      const LONG cur_frame = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
      if (JitterForcedOff() ||
          (g_jitter_via_matrix && InterlockedCompareExchange(&g_frame_geom_jit_writes[(uint32_t)cur_frame & 15u], 0, 0) == 0))
      {
         draw_data.jitter_x = 0.0f;
         draw_data.jitter_y = 0.0f;
      }
      else
      {
         float jx = game_device_data.jitter_px[0];
         float jy = game_device_data.jitter_px[1];
         float fjx = 0.0f, fjy = 0.0f;
         if (GetFrameJitterPx((uint32_t)cur_frame, fjx, fjy))
         {
            jx = fjx;
            jy = fjy;
         }
         draw_data.jitter_x = jx * g_dlss_jitter_factor;
         draw_data.jitter_y = jy * g_dlss_jitter_factor_y;
      }
      // One frame of history reset right after an in-place graph rebuild, otherwise the
      // first upscaled frame blends across two different render sizes.
      draw_data.reset = InterlockedCompareExchange(&s_sr_reset_pending, 0, 0) != 0;
      if (draw_data.reset)
         InterlockedExchange(&s_sr_reset_pending, 0);

      const bool drawn = sr_it->second->Draw(instance_data, native_device_context, draw_data);

      ID3D11RenderTargetView* restore_rtv = rtv.get();
      native_device_context->OMSetRenderTargets(1, &restore_rtv, nullptr);
      if (!drawn)
      {
         if (!state.logged)
         {
            state.logged = true;
            reshade::log::message(reshade::log::level::info, "SR: Draw() failed on final composite");
         }
         InterlockedIncrement(&g_up_draw_fail);
         return false;
      }


      // Hand the full size result to the engine: its composite now reads a 2560x1440
      // texture and writes it 1:1, so its "upscale" degenerates into a plain copy.
      ID3D11ShaderResourceView* replacement_srv = state.upscale_srv.get();
      native_device_context->PSSetShaderResources(0, 1, &replacement_srv);
      // Display mode / paper white / peak white (pixel 0) and contrast / gamma (pixel 1) for the
      // replacement composite shader. Magic value in w of both pixels so the shader can tell our
      // texture from unrelated state. Refresh costs one UpdateSubresource per frame, which is why
      // a slider change is visible immediately.
      ID3D11ShaderResourceView* params_srv = UpdateAndGetCompositeParamsSRV(native_device, native_device_context, state, linearized_ok);
      ID3D11ShaderResourceView* prev_srv1 = nullptr;
      if (params_srv != nullptr)
      {
         native_device_context->PSGetShaderResources(1, 1, &prev_srv1);
         native_device_context->PSSetShaderResources(1, 1, &params_srv);
      }
      (*original_draw_dispatch_func)();
      if (params_srv != nullptr)
      {
         native_device_context->PSSetShaderResources(1, 1, &prev_srv1);
         if (prev_srv1 != nullptr)
            prev_srv1->Release();
      }
      ID3D11ShaderResourceView* restore_srv = source_srv.get();
      native_device_context->PSSetShaderResources(0, 1, &restore_srv);

      state.captured = false;
      state.fallback_depth_ready = false;
      InterlockedIncrement(&g_up_drawn);

      if (!state.logged)
      {
         state.logged = true;
         const char* composite_sr_name = (sr_it->first == SR::Type::FSR) ? "FSR 3" : (sr_it->first == SR::Type::DLSS ? "DLSS" : "SR");
         char sr_buffer[192];
         sprintf_s(sr_buffer, "SR: %s upscaling the final composite (%ux%u -> %ux%u)",
            composite_sr_name, state.scene_w, state.scene_h, out_w, out_h);
         reshade::log::message(reshade::log::level::info, sr_buffer);
      }
      return true;
   }

   // The replaced TAA shader has already been written to leave normalised depth in SV_Target2,
   // so all this needs to do is run the original draw and then hand the result to NGX.
   // Returns true when everything ran, in which case the caller must not let the draw happen again.
   bool RunSuperResolution(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context,
                           DeviceData& device_data, DigimonSTTSGameDeviceData& game_device_data,
                           std::function<void()>* original_draw_dispatch_func)
   {
      if (!g_enable_sr || device_data.sr_type == SR::Type::None)
         return false;
      if (s_sr_cooldown_frames > 0)
         return false; // graph was just rebuilt in place; let the engine settle first

      if (original_draw_dispatch_func == nullptr)
      {
         reshade::log::message(reshade::log::level::info, "SR: takeover aborted, no original draw callback");
         return false;
      }

      auto sr_it = sr_implementations.find(device_data.sr_type);
      if (sr_it == sr_implementations.end() || sr_it->second.get() == nullptr)
      {
         char impl_buffer[128];
         sprintf_s(impl_buffer, "SR: no implementation registered for sr_type %d", (int)device_data.sr_type);
         reshade::log::message(reshade::log::level::info, impl_buffer);
         return false;
      }

      SR::InstanceData* instance_data = device_data.GetSRInstanceData();
      if (instance_data == nullptr || !sr_it->second->HasInit(instance_data))
      {
         char init_buffer[128];
         sprintf_s(init_buffer, "SR: the SR instance never initialised (sr_type %d)", (int)device_data.sr_type);
         reshade::log::message(reshade::log::level::info, init_buffer);
         return false;
      }

      const UINT scene_w = (UINT)device_data.render_resolution.x;
      const UINT scene_h = (UINT)device_data.render_resolution.y;
      if (scene_w == 0 || scene_h == 0)
         return false;

      // Snapshot the pass state (Get* hands us a reference each, AdoptComPtr avoids double counting).
      ID3D11ShaderResourceView* raw_srvs[5] = {};
      native_device_context->PSGetShaderResources(0, 5, raw_srvs);
      com_ptr<ID3D11ShaderResourceView> srvs[5];
      for (int i = 0; i < 5; ++i)
         srvs[i] = AdoptComPtr(raw_srvs[i]);

      ID3D11RenderTargetView* raw_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      ID3D11DepthStencilView* raw_dsv = nullptr;
      native_device_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, raw_rtvs, &raw_dsv);
      com_ptr<ID3D11RenderTargetView> rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
      for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
         rtvs[i] = AdoptComPtr(raw_rtvs[i]);
      com_ptr<ID3D11DepthStencilView> dsv = AdoptComPtr(raw_dsv);

      com_ptr<ID3D11Resource> source_color;
      com_ptr<ID3D11Resource> output_color;
      com_ptr<ID3D11Resource> depth_target;
      com_ptr<ID3D11Resource> mvs_target;
      if (srvs[0].get() != nullptr) srvs[0]->GetResource(&source_color);
      if (rtvs[0].get() != nullptr) rtvs[0]->GetResource(&output_color);
      if (rtvs[1].get() != nullptr) rtvs[1]->GetResource(&mvs_target);
      if (rtvs[2].get() != nullptr) rtvs[2]->GetResource(&depth_target);
      if (source_color.get() == nullptr || output_color.get() == nullptr ||
          mvs_target.get() == nullptr || depth_target.get() == nullptr)
         return false;

      // A plain R32_FLOAT view over the (typeless) depth history target.
      if (game_device_data.depth_srv.get() == nullptr || game_device_data.depth_srv_owner != depth_target.get())
      {
         game_device_data.depth_srv.reset();
         D3D11_SHADER_RESOURCE_VIEW_DESC depth_srv_desc = {};
         depth_srv_desc.Format = DXGI_FORMAT_R32_FLOAT;
         depth_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
         depth_srv_desc.Texture2D.MipLevels = 1;
         if (FAILED(native_device->CreateShaderResourceView(depth_target.get(), &depth_srv_desc, &game_device_data.depth_srv)))
         {
            if (!game_device_data.sr_failure_logged)
            {
               game_device_data.sr_failure_logged = true;
               reshade::log::message(reshade::log::level::info, "SR: failed to create the depth SRV");
            }
            return false;
         }
         game_device_data.depth_srv_owner = depth_target.get();
      }

      // The replacement shader writes motion vectors into SV_Target1 (the old TAA history
      // colour target), so that resource is reused as the DLSS motion vector input.

      // Stage 2: the engine renders the scene at "resolution_type" (1600x900 for the
      // Quality-like preset) and presents into a 2560x1440 window, so DLSS has to
      // upscale from the scene size to the output size.
      const UINT out_w = (UINT)device_data.output_resolution.x;
      const UINT out_h = (UINT)device_data.output_resolution.y;

      SR::SettingsData settings_data;
      settings_data.output_width = (out_w != 0) ? out_w : scene_w;
      settings_data.output_height = (out_h != 0) ? out_h : scene_h;
      settings_data.render_width = scene_w;
      settings_data.render_height = scene_h;
      settings_data.dynamic_resolution = false;
      settings_data.hdr = true;
      settings_data.inverted_depth = true;    // the replacement shader outputs 1 = near
      settings_data.mvs_jittered = false;
      settings_data.mvs_x_scale = 1.f;        // MVs are already in pixels
      settings_data.mvs_y_scale = 1.f;
      settings_data.auto_exposure = false;
      // Must be forwarded explicitly: leaving it at 0 means "Default", which on a DLSS 4
      // runtime library resolves to preset K and silently ignores the user's panel choice.
      settings_data.render_preset = dlss_render_preset;

      if (!sr_it->second->UpdateSettings(instance_data, native_device_context, settings_data))
      {
         if (!game_device_data.sr_failure_logged)
         {
            game_device_data.sr_failure_logged = true;
            char fail_settings_buffer[128];
            sprintf_s(fail_settings_buffer, "SR: UpdateSettings failed (sr_type %d)", (int)device_data.sr_type);
            reshade::log::message(reshade::log::level::info, fail_settings_buffer);
         }
         return false;
      }

      // Run the engine's draw with our replacement shader: it writes the passthrough colour,
      // the untouched history and the normalised depth.
      (*original_draw_dispatch_func)();

      // The output can't be bound while NGX writes to it.
      ID3D11RenderTargetView* no_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, no_rtvs, nullptr);

      SR::SuperResolutionImpl::DrawData draw_data;
      draw_data.source_color = source_color.get();
      draw_data.output_color = output_color.get();
      draw_data.motion_vectors = mvs_target.get();
      draw_data.depth_buffer = depth_target.get();
      draw_data.render_width = scene_w;
      draw_data.render_height = scene_h;
      // Camera planes (DLSS ignores them, FSR 3 linearises depth with them). The engine
      // uses reverse-Z with an effectively infinite far plane (clip.z - clip.w is a
      // constant -0.2 in the TAA pass), so near = 0.2 and far is "very far".
      // FSR.cpp swaps these when inverted_depth is set, so they are given normal semantics.
      draw_data.near_plane = 0.2f;
      draw_data.far_plane = 100000.f;
      // FSR RCAS strength, from the Luma panel "FSR Sharpness" slider (DLSS ignores it).
      draw_data.user_sharpness = s_fsr_sharpness;
      const LONG cur_frame = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
      if (JitterForcedOff() ||
          (g_jitter_via_matrix && InterlockedCompareExchange(&g_frame_geom_jit_writes[(uint32_t)cur_frame & 15u], 0, 0) == 0))
      {
         draw_data.jitter_x = 0.0f;
         draw_data.jitter_y = 0.0f;
      }
      else
      {
         float jx = game_device_data.jitter_px[0];
         float jy = game_device_data.jitter_px[1];
         float fjx = 0.0f, fjy = 0.0f;
         if (GetFrameJitterPx((uint32_t)cur_frame, fjx, fjy))
         {
            jx = fjx;
            jy = fjy;
         }
         draw_data.jitter_x = jx * g_dlss_jitter_factor;
         draw_data.jitter_y = jy * g_dlss_jitter_factor_y;
      }
      // One frame of history reset right after an in-place graph rebuild (see above).
      draw_data.reset = InterlockedCompareExchange(&s_sr_reset_pending, 0, 0) != 0;
      if (draw_data.reset)
         InterlockedExchange(&s_sr_reset_pending, 0);

      {
         static unsigned int s_logged_preset = ~0u;
         if (s_logged_preset != settings_data.render_preset)
         {
            s_logged_preset = settings_data.render_preset;
            char preset_buffer[256];
            sprintf_s(preset_buffer, "SR: DLSS render preset = %u (0 = Default, 5 = E, 6 = F, 10 = J, 11 = K, 12 = L, 13 = M)",
               settings_data.render_preset);
            reshade::log::message(reshade::log::level::info, preset_buffer);
         }
      }

      const bool drawn = sr_it->second->Draw(instance_data, native_device_context, draw_data);
      const char* sr_name = (sr_it->first == SR::Type::FSR) ? "FSR 3" : (sr_it->first == SR::Type::DLSS ? "DLSS" : "SR");
      if (drawn)
      {
         static UINT s_logged_run_w = 0, s_logged_run_h = 0;
         if (s_logged_run_w != scene_w || s_logged_run_h != scene_h)
         {
            s_logged_run_w = scene_w;
            s_logged_run_h = scene_h;
            char run_buffer[160];
            sprintf_s(run_buffer, "SR: %s is running (%ux%u -> %ux%u)", sr_name, scene_w, scene_h,
               settings_data.output_width, settings_data.output_height);
            reshade::log::message(reshade::log::level::info, run_buffer);
         }
      }
      else if (!game_device_data.sr_failure_logged)
      {
         game_device_data.sr_failure_logged = true;
         char fail_draw_buffer[128];
         sprintf_s(fail_draw_buffer, "SR: %s Draw() failed", sr_name);
         reshade::log::message(reshade::log::level::info, fail_draw_buffer);
      }

      ID3D11RenderTargetView* restore_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
         restore_rtvs[i] = rtvs[i].get();
      native_device_context->OMSetRenderTargets(3, restore_rtvs, dsv.get());

      ID3D11ShaderResourceView* restore_srvs[5] = {};
      for (int i = 0; i < 5; ++i)
         restore_srvs[i] = srvs[i].get();
      native_device_context->PSSetShaderResources(0, 5, restore_srvs);

      // The original draw has already ran, so the pass is consumed even if NGX failed:
      // returning false here would make the framework draw it a second time.
      return true;
   }

#endif // ENABLE_SR

   DrawOrDispatchOverrideType OnDrawOrDispatch(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);

      // ---------------------------------------------------------------------
      // Sub-pixel jitter injection (see the comment above HaltonSeq).
      // D3D11 is a state machine, so the viewport we offset for the previous draw has
      // to be restored before anything else happens.
      // ---------------------------------------------------------------------
      if (game_device_data.vp_offset_applied)
      {
         // Only undo our own offset. The engine may well have set a different viewport
         // in between (character passes use their own), and restoring a stale one would
         // clobber it and break that pass.
         UINT current_count = 1;
         D3D11_VIEWPORT current_vp = {};
         native_device_context->RSGetViewports(&current_count, &current_vp);
         if (current_count == 1 &&
             current_vp.TopLeftX == game_device_data.vp_jittered.TopLeftX &&
             current_vp.TopLeftY == game_device_data.vp_jittered.TopLeftY &&
             current_vp.Width == game_device_data.vp_jittered.Width &&
             current_vp.Height == game_device_data.vp_jittered.Height)
         {
            native_device_context->RSSetViewports(1, &game_device_data.vp_original);
         }
         game_device_data.vp_offset_applied = false;
      }

      const bool is_graphics_draw = original_shader_hashes.HasAny(reshade::api::shader_stage::pixel) || original_shader_hashes.HasAny(reshade::api::shader_stage::vertex);
      // Stage 2: the graph renders below the swapchain size, so every pass that runs at the
      // graph size has to get the same sub-pixel offset (not just the first one), otherwise
      // the buffers stop lining up and DLSS receives jitter it can't undo.
      // NOTE: no depth stencil check on purpose. Every pass that writes at the graph size has
      // to move by the same sub pixel offset, otherwise geometry shifts but the fullscreen
      // post passes that sample it do not, which reads as flicker/misalignment. A uniform
      // shift of the whole frame is exactly what DLSS' jitter compensation undoes.
      if (g_inject_jitter && !g_jitter_via_matrix && is_graphics_draw && !is_custom_pass)
      {
         {
            UINT vp_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
            D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
            native_device_context->RSGetViewports(&vp_count, viewports);

            const unsigned int scene_w = (g_graph_width > 0) ? (unsigned int)g_graph_width : (unsigned int)device_data.render_resolution.x;
            const unsigned int scene_h = (g_graph_height > 0) ? (unsigned int)g_graph_height : (unsigned int)device_data.render_resolution.y;

            if (vp_count == 1 &&
                (unsigned int)viewports[0].Width == scene_w &&
                (unsigned int)viewports[0].Height == scene_h)
            {
               game_device_data.vp_original = viewports[0];
               D3D11_VIEWPORT jittered = viewports[0];
               jittered.TopLeftX += game_device_data.jitter_px[0];
               jittered.TopLeftY += game_device_data.jitter_px[1];
               native_device_context->RSSetViewports(1, &jittered);
               game_device_data.vp_jittered = jittered;
               game_device_data.vp_offset_applied = true;
               game_device_data.jitter_used_this_frame = true;
            }
         }
      }

      // Random pixel shader hash as an example
      static uint32_t pixel_shader_hash_tonemap = Shader::Hash_StrToNum("8B2321A2");

      // Here you can track and customize shader passes by hash, you can do whatever you want in it
      if (!game_device_data.has_drawn_tonemap && original_shader_hashes.Contains(pixel_shader_hash_tonemap, reshade::api::shader_stage::pixel))
      {
         game_device_data.has_drawn_tonemap = true;

         device_data.has_drawn_main_post_processing = true;
      }

      static const uint32_t taa_ps_hash = 0xC80536B1;
      const bool diag_has_ps = original_shader_hashes.HasAny(reshade::api::shader_stage::pixel);

      // Release scene CB collection: unified production path (no #if !DEVELOPMENT), so
      // Development-Release and Publishing-Release behave identically.
      {
         const bool need_scene_binds = (g_sticky_enable != 2) ||
            (StickyTableLive() == nullptr) || (g_shit_scanning != 0) ||
            (g_sticky_identify != 0) || (g_sweep_sole != 0) ||
            (g_force_sweep_map != 0) || (g_ref_only_rt && g_p42_big_n == 0);
         if (need_scene_binds)
         {
            const LONG draw_index = InterlockedIncrement(&g_patch_draw_index) - 1;
            if (draw_index == 0)
               ResetScenePlan();
            LearnExactCbBindingSlots(native_device_context);
         }
         else if (g_sticky_enable == 2)
         {
            StickyTable* lt = StickyTableLive();
            if (lt != nullptr && lt->handle_count > 0 &&
                InterlockedCompareExchange(&g_pass_frame_id, 0, 0) <=
                  InterlockedCompareExchange(&g_ovf_watch_until, 0, 0))
               WatchOverflowCbBindings(native_device_context, lt);
         }
      }

      // Cache this frame's camera basis. The shader reads the "current" camera straight
      // from the engine's own cbuffer, but the previous frame can't be recovered from the
      // GPU, so it is carried over to the next frame through Luma's instance cbuffer.
      // The reference matrix is the only thing mode 38 needs that the engine does not hand over
      // for free, so the readback is on whenever the matrix carries the jitter - no file needed.
      // Taking it every frame is what makes the patch independent of Binaries/camread.txt; the
      // cost (4-7 ms) only appears while the jitter is enabled.
      // Once the sticky path has identified a block it supplies the reference itself, so the
      // readback can stop - that is the whole point of the jitsticky.txt experiment: same
      // coverage as the readback path, without paying 4-7 ms per frame for it.
      const bool sticky_supplies_ref = (g_sticky_enable == 1 && g_sticky_n > 0) ||
         (g_sticky_enable == 2 && g_matjit_mode == 38 && StickyTableLive() != nullptr);
      // 98: double guard - if HandleRefreshRef already latched this frame's VP(frame), skip the
      // 1-frame-lag TAA GPU readback so it does not overwrite the fresh reference matrix.
      const bool ref_latched_this_frame = sticky_supplies_ref && g_rescan_store == 0 &&
         !g_cam_readback &&
         InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == g_pass_frame_id;
      if (!ref_latched_this_frame &&
          (g_cam_readback || g_cam_readback_forced != 0 ||
           ((g_jitter_via_matrix && g_inject_jitter) && !sticky_supplies_ref)) &&
          diag_has_ps && original_shader_hashes.Contains(taa_ps_hash, reshade::api::shader_stage::pixel))
      {
         std::vector<float> cam_data;
         UINT cam_first = 0, cam_num = 0;
         if (DiagReadPSConstantBuffer(native_device_context, cam_data, cam_first, cam_num) && cam_data.size() >= 20)
         {
            memcpy(game_device_data.cam_current.pos, &cam_data[4], sizeof(float) * 4);
            memcpy(game_device_data.cam_current.right, &cam_data[8], sizeof(float) * 4);
            memcpy(game_device_data.cam_current.up, &cam_data[12], sizeof(float) * 4);
            memcpy(game_device_data.cam_current.front, &cam_data[16], sizeof(float) * 4);
            game_device_data.cam_current.valid = true;
            memcpy(g_taa_cam, &cam_data[4], sizeof(float) * 16);
            InterlockedExchange(&g_taa_cam_valid, 1);
            {
               int n = (int)cam_data.size();
               if (n > kTaaCbMax)
                  n = kTaaCbMax;
               memcpy(g_taa_cb, cam_data.data(), sizeof(float) * (size_t)n);
               // 65: the readback overwrites window 60 too, so publish it before the length that
               // makes the patch paths use it.
               // 89: unjitter a local copy so TAA readback and StickyTableRefreshRef produce
               // bit-consistent unjittered refs.
               // 92: cb0[23..26] (float 92..107) holds current-frame wCameraViewProj stored
               // transposed (M*v); prefer it over float 60 (TemporalAAPrevViewProj) when valid
               // so TAA readback lag drops from 2 frames to 1 frame.
               if (n >= kRefWindow + 16)
               {
                  float pub[16];
                  bool got_cur_vp = false;
                  if (n >= 108)
                  {
                     float cur_vp[16];
                     for (int r = 0; r < 4; ++r)
                        for (int c = 0; c < 4; ++c)
                           cur_vp[r * 4 + c] = g_taa_cb[92 + c * 4 + r];
                     if (IsValidViewProj(cur_vp))
                     {
                        memcpy(pub, cur_vp, sizeof(pub));
                        got_cur_vp = true;
                     }
                  }
                  if (!got_cur_vp)
                     memcpy(pub, g_taa_cb + kRefWindow, sizeof(pub));
                  if (IsValidViewProj(pub))
                  {
                     UnjitterViewProj(pub);
                     memcpy(g_taa_cb + kRefWindow, pub, sizeof(pub));
                     RecordJitHist(pub);
                  }
                  PublishJitRef(pub);
               }
               InterlockedExchange(&g_taa_cb_len, n);
            }
         }
      }

      // ---------------------------------------------------------------------
      // Stage 2: the TAA pass now only feeds the final upscale.
      // ---------------------------------------------------------------------
      if (diag_has_ps && original_shader_hashes.Contains(taa_ps_hash, reshade::api::shader_stage::pixel))
      {
         // Runs the engine's draw with the replacement shader (colour + MVs + depth) and
         // mirrors the two auxiliary targets before the render target pool recycles them.
         if (CaptureUpscaleInputs(native_device, native_device_context, game_device_data, cmd_list_data, device_data, updated_cbuffers, original_draw_dispatch_func))
            return DrawOrDispatchOverrideType::Replaced;
      }

      // Stage 2b: fallback depth + camera capture for maps/cutscenes that skip 0xC80536B1.
      static const uint32_t fallback_linear_depth_ps_hash = 0x60F2C502u;
      static const uint32_t fallback_depth_cam_ps_hash = 0xA7BA72E0u;
      if (g_enable_sr && device_data.sr_type != SR::Type::None && cmd_list_data.is_primary && diag_has_ps)
      {
         const LONG cur_f_fb = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
         const bool taa_recent = (cur_f_fb - game_device_data.upscale.last_taa_frame) <= 2;
         if (!taa_recent)
         {
            const bool want_fb_ref = !ref_latched_this_frame &&
               (g_cam_readback || g_cam_readback_forced != 0 ||
                ((g_jitter_via_matrix && g_inject_jitter) && !sticky_supplies_ref));
            if (want_fb_ref && original_shader_hashes.Contains(fallback_linear_depth_ps_hash, reshade::api::shader_stage::pixel))
            {
               std::vector<float> ld_data;
               UINT ld_first = 0, ld_num = 0;
               if (DiagReadPSConstantBuffer(native_device_context, ld_data, ld_first, ld_num) && ld_data.size() >= 2 &&
                   ld_data[0] > 1e-3f && ld_data[1] > ld_data[0] + 1.0f && ld_data[1] < 1e7f)
               {
                  game_device_data.upscale.fallback_near = ld_data[0];
                  game_device_data.upscale.fallback_far = ld_data[1];
               }
            }
            if (original_shader_hashes.Contains(fallback_depth_cam_ps_hash, reshade::api::shader_stage::pixel))
            {
               CaptureFallbackDepthAndCamera(native_device, native_device_context, game_device_data, want_fb_ref);
            }
         }
      }

      // Skip the 0x7E26891A hard-threshold 4-neighbour filter while SR is active and the scene
      // is captured: copies s0 onto rt0 when the two textures match in size and format,
      // otherwise the original draw runs untouched.
      static const uint32_t post_taa_firefly_ps_hash = 0x7E26891Au;
      if (g_enable_sr && device_data.sr_type != SR::Type::None &&
          (game_device_data.upscale.captured ||
           (game_device_data.upscale.fallback_depth_ready && s_sr_cooldown_frames <= 0 && !game_device_data.upscale.fallback_mv_cs_failed)) &&
          diag_has_ps && original_shader_hashes.Contains(post_taa_firefly_ps_hash, reshade::api::shader_stage::pixel))
      {
         ID3D11ShaderResourceView* raw_post_taa_src = nullptr;
         native_device_context->PSGetShaderResources(0, 1, &raw_post_taa_src);
         com_ptr<ID3D11ShaderResourceView> post_taa_src_srv = AdoptComPtr(raw_post_taa_src);
         com_ptr<ID3D11RenderTargetView> post_taa_rtv;
         native_device_context->OMGetRenderTargets(1, &post_taa_rtv, nullptr);
         if (post_taa_src_srv.get() != nullptr && post_taa_rtv.get() != nullptr)
         {
            com_ptr<ID3D11Resource> post_taa_src_res;
            com_ptr<ID3D11Resource> post_taa_rt_res;
            post_taa_src_srv->GetResource(&post_taa_src_res);
            post_taa_rtv->GetResource(&post_taa_rt_res);
            com_ptr<ID3D11Texture2D> s0_tex;
            com_ptr<ID3D11Texture2D> rt0_tex;
            if (post_taa_src_res.get() != nullptr && post_taa_rt_res.get() != nullptr &&
                SUCCEEDED(post_taa_src_res->QueryInterface(&s0_tex)) &&
                SUCCEEDED(post_taa_rt_res->QueryInterface(&rt0_tex)))
            {
               D3D11_TEXTURE2D_DESC s0_desc = {};
               D3D11_TEXTURE2D_DESC rt0_desc = {};
               s0_tex->GetDesc(&s0_desc);
               rt0_tex->GetDesc(&rt0_desc);
               if (s0_desc.Width == rt0_desc.Width &&
                   s0_desc.Height == rt0_desc.Height &&
                   s0_desc.Format == rt0_desc.Format)
               {
                  native_device_context->CopyResource(rt0_tex.get(), s0_tex.get());
                  return DrawOrDispatchOverrideType::Replaced;
               }
            }
         }
      }

      // The engine's own "graph size -> swapchain size" blit, hijacked to run DLSS instead.
      static const uint32_t final_composite_ps_hash = 0xC0858664;
      if (diag_has_ps && original_shader_hashes.Contains(final_composite_ps_hash, reshade::api::shader_stage::pixel))
      {
         if (RunFinalUpscale(native_device, native_device_context, device_data, game_device_data, original_draw_dispatch_func))
            return DrawOrDispatchOverrideType::Replaced;
         // When SR is skipped (e.g. EnableSR=0 Native 4K HDR, cooldown, or menu), still bind tDisplay
         // so Composite_0xC0858664 applies the exact same [Luma HDR] PaperWhite/PeakWhite/Contrast/Gamma/Tonemap.
         // Input here is the game's gamma 2.2 surface (not linearized by RunFinalUpscale).
         if (original_draw_dispatch_func != nullptr)
         {
            ID3D11ShaderResourceView* params_srv = UpdateAndGetCompositeParamsSRV(
               native_device, native_device_context, game_device_data.upscale, false);
            if (params_srv != nullptr)
            {
               ID3D11ShaderResourceView* prev_srv1 = nullptr;
               native_device_context->PSGetShaderResources(1, 1, &prev_srv1);
               native_device_context->PSSetShaderResources(1, 1, &params_srv);
               (*original_draw_dispatch_func)();
               native_device_context->PSSetShaderResources(1, 1, &prev_srv1);
               if (prev_srv1 != nullptr)
                  prev_srv1->Release();
               return DrawOrDispatchOverrideType::Replaced;
            }
         }
      }

      return DrawOrDispatchOverrideType::None; // Don't cancel the original draw call
   }

   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      // Re-assert the HDR10 swapchain color space/metadata before the frame is presented.
      EnforceHdr10SwapchainState(device_data, false);
      // RC-M2: keep the sampler mip LOD bias in sync with the active render scale (steady state:
      // one float compare; switching SR off or changing the render scale resets/adapts).
      {
         const bool sr_active = (device_data.sr_type != SR::Type::None) && (s_applied_scale > 0.05f) && (s_applied_scale < 0.99f);
         const float target_lod_bias = sr_active ? ComputeConservativeSrMipLodBias(s_applied_scale) : 0.0f;
         if (std::fabs(device_data.texture_mip_lod_bias_offset - target_lod_bias) > 1e-4f)
            device_data.texture_mip_lod_bias_offset = target_lod_bias;
      }
      auto& game_device_data = GetGameDeviceData(device_data);
      // Frame boundary: the only safe place to tear down and rebuild engine resources.
      float target_scale = 0.0f;
      uint32_t target_src_w = 0, target_src_h = 0, target_flag = 0;
      if (ShouldApplyPendingViewScale(target_scale, target_src_w, target_src_h, target_flag))
      {
         // Step A: stop the render thread from entering SR immediately.
         InterlockedExchange(&s_sr_cooldown_frames, 8);
         // Step B: wait for any in-flight capture/upscale on the render thread to exit, then
         // drop the transient size-dependent textures while holding the mutex.
         {
            std::lock_guard<std::mutex> sr_lock(s_sr_upscale_mutex);
            ResetUpscaleTransientState(game_device_data);
         }
         // Step C: drain the GPU so apply_view_res() cannot tear down RTs still in use.
         DrainGpuImmediateContext(native_device);
         // Step D: rebuild the engine view without holding any SR lock.
         CommitPendingViewScale(target_scale, target_src_w, target_src_h, target_flag);
         // Step E: clear stale engine RT selections that referenced the destroyed targets.
         ResetP42Selection();
         ResetScenePlan();
         // Step F: no DLSS/FSR Deinit+Init here; UpdateSettings() rebuilds the feature safely.
         char reset_buffer[192];
         sprintf_s(reset_buffer,
            "SR: SR transient state reset for %ux%u (feature will rebind cleanly on next active frame)",
            (unsigned)g_graph_width, (unsigned)g_graph_height);
         reshade::log::message(reshade::log::level::info, reset_buffer);
      }
      // 86: only skip sub-pixel jitter when SR is disabled or unavailable; 1.0x DLAA still needs jitter.
      InterlockedExchange(&g_sr_bypass,
         (!g_enable_sr || device_data.sr_type == SR::Type::None) ? 1 : 0);
      if (s_sr_cooldown_frames > 0)
         InterlockedDecrement(&s_sr_cooldown_frames);

      // A panel switch between DLSS and FSR keeps our upscale state (a full size
      // output texture plus a captured MV/depth pair) from the previous backend.
      // Drop it so the new backend starts from a clean capture.
      {
         static int s_last_sr_type = -1;
         if ((int)device_data.sr_type != s_last_sr_type)
         {
            if (s_last_sr_type != -1)
            {
               InterlockedExchange(&s_sr_cooldown_frames, 6);
               {
                  std::lock_guard<std::mutex> sr_lock(s_sr_upscale_mutex);
                  ResetUpscaleTransientState(game_device_data);
               }
               DrainGpuImmediateContext(native_device);
               InterlockedExchange(&s_sr_reset_pending, 1);
               char switch_buffer[160];
               sprintf_s(switch_buffer, "SR: backend switched %d -> %d at runtime",
                  s_last_sr_type, (int)device_data.sr_type);
               reshade::log::message(reshade::log::level::info, switch_buffer);
            }
            s_last_sr_type = (int)device_data.sr_type;
         }
      }

      // Frame boundary: the binding table is rebuilt every frame, so the draw counter restarts here.
      g_patch_draw_index = 0;
      g_scene_bind_count = 0;
      game_device_data.upscale.captured = false;
      game_device_data.upscale.fallback_depth_ready = false;

      // 94: Compute and atomically publish next_frame's Halton jitter into g_frame_jitter[next_frame & 15],
      // game_device_data.jitter_px, and g_matjit_px BEFORE incrementing g_pass_frame_id and BEFORE
      // running StickyTick() (which performs slow ReShade.log I/O). Worker threads that start
      // recording next_frame during StickyTick() immediately read next_frame's exact jitter,
      // eliminating the mixed jitter(N)/jitter(N+1) race.
      const LONG ending_frame = g_pass_frame_id;
      const LONG next_frame = ending_frame + 1;
      StickyUpdateMotionGate(next_frame);

      // Advance the jitter phase once per frame. Quantised to 1/16 px because the D3D11
      // rasterizer snaps the viewport origin to a fixed-point sub-pixel grid.
      if (g_jitter_hold <= 0)
         ++game_device_data.jitter_frame;
      const uint32_t jitter_index = (g_jitter_hold > 0) ? (uint32_t)g_jitter_hold
                                                        : game_device_data.jitter_frame;
      const float jx = HaltonSeq(jitter_index, 2) - 0.5f;
      const float jy = HaltonSeq(jitter_index, 3) - 0.5f;

      // Camera motion gate: a standing camera has no history for the jitter to fight.
      bool motion_allows_jitter = true;
      const LONG sticky_motion_mode = g_sticky_motion_mode;
      if (sticky_motion_mode == 1)
         motion_allows_jitter = true;
      else if (sticky_motion_mode == 2)
         motion_allows_jitter = false;
      else
      {
         const bool ident_opening = (g_sticky_enable != 0 && g_matjit_mode == 38 &&
            g_sticky_n == 0 && (g_sticky_enable != 2 || StickyTableLive() == nullptr) &&
            (next_frame - g_sticky_attempt_frame) > 600 &&
            (g_sticky_enable != 2 || next_frame >= g_shit_scan_cooldown));
         motion_allows_jitter = (g_sticky_identify != 0) || ident_opening ||
            (next_frame - g_cam_moved_frame) <= 2;
      }
      const bool use_jitter = g_inject_jitter && !g_jitter_force_zero && motion_allows_jitter;
      float qx = roundf(jx * 16.f) / 16.f * g_jitter_scale;
      float qy = roundf(jy * 16.f) / 16.f * g_jitter_scale;
      if (use_jitter && !JitterForcedOff() && g_jitter_hold <= 0 && qx == 0.f && qy == 0.f)
      {
         ++game_device_data.jitter_frame;
         const uint32_t next_idx = game_device_data.jitter_frame;
         const float jx2 = HaltonSeq(next_idx, 2) - 0.5f;
         const float jy2 = HaltonSeq(next_idx, 3) - 0.5f;
         qx = roundf(jx2 * 16.f) / 16.f * g_jitter_scale;
         qy = roundf(jy2 * 16.f) / 16.f * g_jitter_scale;
      }
      const float next_jx = use_jitter ? qx : 0.f;
      const float next_jy = use_jitter ? qy : 0.f;
      game_device_data.jitter_px[0] = next_jx;
      game_device_data.jitter_px[1] = next_jy;
      game_device_data.jitter_used_this_frame = false;

      if (g_jitter_via_matrix)
      {
         g_matjit_px[0] = next_jx;
         g_matjit_px[1] = next_jy;
         FrameJitterEntry& fj = g_frame_jitter[(uint32_t)next_frame & 15u];
         fj.jx = next_jx;
         fj.jy = next_jy;
         MemoryBarrier();
         InterlockedExchange(&fj.frame, next_frame);
      }
      else
      {
         FrameJitterEntry& fj = g_frame_jitter[(uint32_t)next_frame & 15u];
         fj.jx = next_jx;
         fj.jy = next_jy;
         MemoryBarrier();
         InterlockedExchange(&fj.frame, next_frame);
      }

      const LONG ending_ref_frame = InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0);
      InterlockedExchange(&g_frame_geom_jit_writes[(uint32_t)next_frame & 15u], 0);
      MemoryBarrier();
      InterlockedExchange(&g_pass_frame_id, next_frame);
      StickyTick(next_frame, ending_ref_frame);

      game_device_data.has_drawn_tonemap = false;
      device_data.has_drawn_main_post_processing = true;

      // The camera we just rendered with becomes the reprojection source next frame.
      game_device_data.cam_previous = game_device_data.cam_current;
   }

   void LoadConfigs() override
   {
      reshade::api::effect_runtime* runtime = nullptr;

      // ReShade.ini is ready here, so load its values.
      reshade::get_config_value(runtime, NAME, "FSRSharpness", s_fsr_sharpness);
      s_fsr_sharpness = std::clamp(s_fsr_sharpness, 0.f, 1.f);

      // [Luma SR] settings.
      int int_value = 0;
      if (reshade::get_config_value(runtime, s_sr_config_section, "EnableSR", int_value))
         g_enable_sr = (int_value != 0);
      float float_value = 0.0f;
      if (reshade::get_config_value(runtime, s_sr_config_section, "RenderScale", float_value) &&
          float_value > 0.05f && float_value <= 1.0f)
      {
         s_view_scale = float_value;
         s_pending_scale = float_value;
         s_applied_scale = float_value;
      }
      if (reshade::get_config_value(runtime, s_sr_config_section, "JitterMode", int_value) &&
          int_value >= 0 && int_value <= 3)
      {
         g_inject_jitter = (int_value != 0);
         g_jitter_force_zero = (int_value == 2);
         g_jitter_via_matrix = (int_value == 3);
      }

      // HDR parameters. On first run, i.e. no [Luma HDR] section yet, seed PaperWhite from
      // whatever Luma ended up with so the picture does not change on its own.
      if (!reshade::get_config_value(runtime, s_hdr_config_section, "PaperWhite", s_hdr_paper_white) ||
          s_hdr_paper_white < 1.f)
      {
         float luma_paper_white = 0.f;
         if (!reshade::get_config_value(runtime, "Luma", "ScenePaperWhite", luma_paper_white) ||
             luma_paper_white < 1.f)
            luma_paper_white = 250.f;
         s_hdr_paper_white = luma_paper_white;
      }
      if (!reshade::get_config_value(runtime, s_hdr_config_section, "PeakWhite", s_hdr_peak_white) ||
          s_hdr_peak_white < 1.f)
         s_hdr_peak_white = 1000.f;
      if (!reshade::get_config_value(runtime, s_hdr_config_section, "Contrast", s_hdr_contrast) ||
          s_hdr_contrast <= 0.f)
         s_hdr_contrast = 1.f;
      if (!reshade::get_config_value(runtime, s_hdr_config_section, "Gamma", s_hdr_gamma) ||
          s_hdr_gamma <= 0.f)
         s_hdr_gamma = 1.f;
      if (!reshade::get_config_value(runtime, s_hdr_config_section, "Tonemap", s_hdr_tonemap) ||
          s_hdr_tonemap < 0 || s_hdr_tonemap > 4)
         s_hdr_tonemap = 0;
   }

   void DrawImGuiSettings(DeviceData& device_data) override
   {
      reshade::api::effect_runtime* runtime = nullptr;

      // ---- upscale quality (render scale) ----
      static float s_scale_slider = -1.0f;
      if (s_scale_slider < 0.0f || InterlockedCompareExchange(&s_slider_active, 0, 0) == 0)
         s_scale_slider = s_pending_scale;
      ImGui::Text("Upscale quality");
      if (ImGui::SliderFloat("##sr_render_scale", &s_scale_slider, 0.5f, 1.0f, "%.3f"))
         RequestViewScaleChange(s_scale_slider);
      SetViewScaleSliderActive(ImGui::IsItemActive());
      ImGui::Text("  render %ux%u -> output %ux%u  (%.2fx)", (unsigned)g_graph_width,
         (unsigned)g_graph_height, (unsigned)device_data.output_resolution.x,
         (unsigned)device_data.output_resolution.y,
         (s_scale_slider > 0.0f) ? (1.0f / s_scale_slider) : 1.0f);
      ImGui::Text(s_apply_pending ? "  applying at the next frame boundary"
                                  : "  applied immediately (saved to ReShade.ini [Luma SR] for the next launch)");
      ImGui::Separator();

#if ENABLE_SR
      if (device_data.sr_type == SR::Type::FSR)
      {
         if (ImGui::SliderFloat("FSR Sharpness", &s_fsr_sharpness, 0.f, 1.f, "%.2f"))
            reshade::set_config_value(runtime, NAME, "FSRSharpness", s_fsr_sharpness);
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("RCAS sharpening applied after FSR 3 upscaling.\n0 = no sharpening, 1 = maximum.");
      }
#endif

      // ---- HDR picture ----
      ImGui::Separator();
      ImGui::Text("HDR picture");
      {
         int display_mode = (int)cb_luma_global_settings.DisplayMode;
         if (display_mode < 0 || display_mode > 1)
            display_mode = 1;
         if (ImGui::Combo("Display Mode", &display_mode, "SDR\0HDR\0"))
         {
            cb_luma_global_settings.DisplayMode = (DisplayModeType)display_mode;
            device_data.cb_luma_global_settings_dirty = true;
            reshade::set_config_value(runtime, "Luma", "DisplayMode", display_mode);
            ResetHdrEnforceCountdown(4);
         }
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("SDR writes gamma 2.2 into G22_NONE_P709; HDR switches the swapchain\n"
                              "to HDR10 BT.2020 PQ (R10G10B10A2 + G2084_NONE_P2020).");
      }
      if (ImGui::SliderFloat("Paper white (nit)", &s_hdr_paper_white, 80.f, 600.f, "%.0f"))
         reshade::set_config_value(runtime, s_hdr_config_section, "PaperWhite", s_hdr_paper_white);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("Scene value 1.0 lands here in HDR mode. 203 is the SDR reference;\n"
                           "250 is the calibrated starting point for this game. Ignored in SDR mode.");
      if (ImGui::SliderFloat("Peak white (nit)", &s_hdr_peak_white, 400.f, 4000.f, "%.0f"))
         reshade::set_config_value(runtime, s_hdr_config_section, "PeakWhite", s_hdr_peak_white);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("HDR10 peak luminance ceiling (MaxMasteringLuminance / MaxCLL\n"
                           "metadata) and the white point of the highlight curve: output\n"
                           "nits are clamped to this value.");
      if (ImGui::SliderFloat("Contrast", &s_hdr_contrast, 0.5f, 2.0f, "%.3f"))
         reshade::set_config_value(runtime, s_hdr_config_section, "Contrast", s_hdr_contrast);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("pow(c / 0.18, contrast) * 0.18 in linear light: the formula the\n"
                           "engine's own composite used. 1.0 = off.");
      if (ImGui::SliderFloat("Gamma", &s_hdr_gamma, 0.5f, 2.0f, "%.3f"))
         reshade::set_config_value(runtime, s_hdr_config_section, "Gamma", s_hdr_gamma);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("pow(c, 1 / gamma) in linear light, before the paper white scale.\n"
                           "1.0 = off, above 1 lifts mid tones, below 1 deepens them.");
      if (ImGui::Combo("Highlight curve", &s_hdr_tonemap, s_hdr_tonemap_names))
         reshade::set_config_value(runtime, s_hdr_config_section, "Tonemap", s_hdr_tonemap);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("HDR only, applied after contrast / gamma and before the paper white scale.\n"
                           "Every curve is normalised through 18%% grey, so mid tones stay put and only the\n"
                           "range above them is bent. Peak white is the white point, i.e. how much room the\n"
                           "curve has: with peak 1000 and paper 365 the ceiling is 2.74x SDR white.\n"
                           "Reinhard / ACES are the calm ones, Hable and GT have a harder shoulder.");
      ImGui::Text("  display mode %u (%s), saved under [%s]", (unsigned)cb_luma_global_settings.DisplayMode,
         (int)cb_luma_global_settings.DisplayMode == 0 ? "SDR: paper white ignored" : "HDR",
         s_hdr_config_section);
   }

   void PrintImGuiAbout() override
   {
      // Remember to credit Luma developers, the game mod creators, and all third party code that is used (plus, optionally, testers too)
      ImGui::Text("Digimon Story Time Stranger Luma mod - HDR10 / scRGB, DLSS & FSR 3.1 super resolution.\nBuilt with Luma Framework by Filoppi and contributors.");
   }
};

// This is where everything starts from, the very first call to the dll.
BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
   if (ul_reason_for_call != DLL_PROCESS_ATTACH)
   {
      if (ul_reason_for_call == DLL_PROCESS_DETACH)
      {
         UninstallViewSizeHook();
         UnregisterCameraJitterEvents();
         UnregisterSamplerUpgradeEvents();
         UnregisterHdrSwapchainEvents();
         if (lpReserved == nullptr)
         {
            MH_DisableHook(MH_ALL_HOOKS);
            MH_Uninitialize();
         }
      }
      return CoreMain(hModule, ul_reason_for_call, lpReserved);
   }

   {
      const char* project_name = PROJECT_NAME;
      const char* cleared_project_name = (project_name[0] == '_') ? (project_name + 1) : project_name; // Remove the potential "_" at the beginning
      uint32_t mod_version = 4; // Increase this to reset the game settings and shader binaries after making large changes to your mod
      Globals::SetGlobals(cleared_project_name, "Digimon Story Time Stranger Luma mod", "", mod_version);

      // [Luma SR] NoSwapchainUpgrade (default 0) is read from ReShade.ini next to the addon.
      int no_swapchain_upgrade = 0;
      {
         char module_path[MAX_PATH] = {};
         char ini_path[MAX_PATH] = {};
         if (GetModuleFileNameA(hModule, module_path, MAX_PATH) > 0)
         {
            char* slash = strrchr(module_path, '\\');
            if (slash != nullptr)
            {
               slash[1] = '\0';
               sprintf_s(ini_path, sizeof(ini_path), "%sReShade.ini", module_path);
               no_swapchain_upgrade = GetPrivateProfileIntA("Luma SR", "NoSwapchainUpgrade", 0, ini_path);
            }
         }
      }
      InterlockedExchange(&g_no_swapchain_upgrade, no_swapchain_upgrade != 0 ? 1 : 0);
      swapchain_format_upgrade_type = no_swapchain_upgrade ? TextureFormatUpgradesType::None : TextureFormatUpgradesType::AllowedEnabled;
      swapchain_upgrade_type        = no_swapchain_upgrade ? SwapchainUpgradeType::None : SwapchainUpgradeType::HDR10;
      // Composite_0xC0858664 already outputs the final encoded image (SDR gamma 2.2 / HDR10 PQ /
      // scRGB), even when NoSwapchainUpgrade=1 leaves the RGBA8 back buffer un-upgraded. Luma's
      // Display Composition must stay off or it would gamma encode the image a second time.
      force_disable_display_composition = true;
      texture_format_upgrades_type = TextureFormatUpgradesType::AllowedEnabled;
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

            reshade::api::format::r11g11b10_float,
      };
      texture_format_upgrades_lut_size = 32;
      texture_format_upgrades_lut_dimensions = LUTDimensions::_2D;
      texture_format_upgrades_2d_size_filters = 0 | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainResolution | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainAspectRatio;

      // Sampler upgrades (AF + SR mip LOD bias) are handled by sampler_upgrade.h through its own events.
      enable_samplers_upgrade = false;
      force_upgrade_linear_samplers = false;
      samplers_upgrade_mode = 5;
      // Build 109: default the DLSS render preset to K (11).
      dlss_render_preset = 11;

      game = new DigimonSTTSGame();
   }

   const BOOL r = CoreMain(hModule, ul_reason_for_call, lpReserved);
   if (r)
   {
      RegisterHdrSwapchainEvents();
      RegisterSamplerUpgradeEvents();
      RegisterCameraJitterEvents();
   }
   return r;
}
