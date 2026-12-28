// Quake II Enhanced (KEX, x64 D3D11) Luma mod.
#define GAME_QUAKE_II_ENHANCED 1

#define GEOMETRY_SHADER_SUPPORT 0
#define DISABLE_AUTO_DEBUGGER 1
#define DISABLE_FOCUS_LOSS_SUPPRESSION 1
#define PREFER_OVERLAY_MESSAGE_ASSERTS 1
#define ENABLE_GAME_PIPELINE_STATE_READBACK 1
#define ENABLE_BLOOM 1
#define ENABLE_POST_DRAW_DISPATCH_CALLBACK 1

#include "..\..\Core\core.hpp"
#include <algorithm>
#include <cstring>
#include <dxgi1_6.h>
#include <format>
#include <mutex>

#include "jitter.h"
#include "engine_cvars.h"
#include "camera_history.h"
#include "motion_vectors.h"
#include "super_resolution.h"
#include "motion_blur.h"
#include "mv_warp_test.h"

struct Quake2GameDeviceData final : public GameDeviceData
{
   // Guards lazily created textures/samplers (never held across D3D11 Create* calls or original_draw_dispatch_func)
   std::mutex resources_mutex;

   // HDR10 output: the game's draws on the swapchain go to this float texture instead (a 10 bit UNORM swapchain would clip the scene at SDR white),
   // which the display composition reads at t64.
   bool output_hdr10_active = false;
   ComPtr<ID3D11Texture2D> hdr10_scene_texture;
   ComPtr<ID3D11RenderTargetView> hdr10_scene_rtv;
   ComPtr<ID3D11ShaderResourceView> hdr10_scene_srv;

   // Luma Bloom
   ComPtr<ID3D11SamplerState> bloom_linear_sampler; // Linear clamp at PS s2 for the final scene blit's B-spline upscale
   bool has_drawn_luma_bloom = false;
   bool skipping_game_bloom = false;
   bool game_bloom_seen = false;
   ComPtr<ID3D11Texture2D> luma_bloom_source_texture;
   ComPtr<ID3D11UnorderedAccessView> luma_bloom_source_uav;
   ComPtr<ID3D11ShaderResourceView> luma_bloom_source_srv;
   ComPtr<ID3D11ShaderResourceView> srv_luma_bloom;

   // Motion Vectors, Super Resolution (DLSS/FSR 3), and Jimenez/Kino Motion Blur
   Q2CameraHistory::DeviceState camera_history;
   Q2MotionVectors::State motion_vectors;
   Q2SR::State super_resolution;
   Q2MotionBlur::State motion_blur;
#if DEVELOPMENT
   Q2MVWarpTest::State mv_warp_test;
   uint64_t mv_warp_test_frame = UINT64_MAX;
#endif
   // Cached primary-context render target bindings (updated on OMSetRenderTargets via ReShade event, ~20x/frame
   // instead of querying OMGetRenderTargets/GetDesc/device_data.mutex on every draw call).
   bool has_bound_rt_tracking = false;
   bool bound_rtv0_is_swapchain = false;
   uint64_t bound_rtv0_handle = 0;
   uint64_t bound_rtv1_handle = 0;
   uint64_t bound_dsv_handle = 0;
   bool bound_is_mrt_geom = false;
   bool bound_vp_is_full_res = false;
   bool has_bound_scissor = false;
   D3D11_RECT bound_scissor = {};
   bool ui_scissor_expanded = false;
   D3D11_RECT expanded_ui_scissor_rect = {};
   uint64_t cached_mrt_rtv0 = 0;
   uint64_t cached_mrt_rtv1 = 0;
   uint64_t cached_mrt_dsv = 0;
   bool cached_mrt_result = false;

   uint64_t frame = 0;
   bool world_seen = false;
   bool post_passes_ran_this_frame = false;
   ComPtr<ID3D11Resource> smaa_copy_target;
};

namespace
{
   namespace shader_hash
   {
      constexpr uint32_t default_blit = 0x44E46CA9;
      constexpr uint32_t crt_lottes = 0xAF7E458D;
      constexpr uint32_t dof_bokeh_blur = 0x989411BF;
      constexpr uint32_t bloom_prefilter = 0xC5032BD3;
      constexpr uint32_t bloom_blur = 0xA14222F4;
      constexpr uint32_t smaa_edge = 0xF86F9178;
      constexpr uint32_t smaa_weights = 0x574B67AC;
      constexpr uint32_t smaa_blend = 0x0247DB4D;
      constexpr uint32_t motion_blur_pack = 0x572920D9;
      constexpr uint32_t motion_blur_tile_gen = 0xCD2E3D1D;
      constexpr uint32_t motion_blur_neighborhood = 0x86D9E022;
      constexpr uint32_t motion_blur_apply = 0x1EE6FE1C;
#if DEVELOPMENT
      constexpr uint32_t light_buffer = 0xACDB30E7;
#endif
      constexpr uint32_t fog_pass = 0x984FA2D0;
      constexpr uint32_t brush_model = 0xEE1F81A4;
      constexpr uint32_t brush_model_glow = 0x1EE08072;
      constexpr uint32_t md5_model = 0x2D558C60;
      constexpr uint32_t sky_layer = 0x6A91D8A9;
   } // namespace shader_hash

   constexpr UINT hdr10_scene_slot = 64;
   constexpr UINT luma_bloom_slot = 2;
   constexpr UINT bloom_linear_sampler_slot = 2;

   // Gaussian sigma per bloom mip (matching System Shock 2 Remaster).
   constexpr float luma_bloom_sigmas[] = {4.f, 3.f, 3.f, 3.f, 3.f, 3.f};

   constexpr uint32_t tonemap_type_hash = char_ptr_crc32("TONEMAP_TYPE");
   constexpr uint32_t dev_debug_prism_input = 1u << 0;
   constexpr uint32_t dev_bypass_smaa_hdr = 1u << 1;
   constexpr uint32_t dev_bypass_hdr10_dithering = 1u << 2;

   bool g_output_hdr10_active = false;
   bool g_enthusiast_tooltips = false;
   int g_max_frame_latency = 2;          // Overrides Core's SetMaximumFrameLatency(1) to allow 1 frame of CPU-GPU overlap without triple buffering
   bool g_allow_tearing_on_sync0 = true; // Pass DXGI_PRESENT_ALLOW_TEARING on Present(0, 0) for FLIP_DISCARD when VSync is off
   std::atomic<bool> g_swapchain_allow_tearing = false;
   std::atomic<IDXGISwapChain*> g_main_proxy_swapchain = nullptr;
#if DEVELOPMENT
   std::atomic<int64_t> g_qpc_after_luma_present = 0;
   uint32_t g_perf_frame_us = 0;
   uint32_t g_perf_app_us = 0;
   uint32_t g_perf_present_us = 0;
   uint32_t g_perf_dxgi_us = 0;
   uint32_t g_perf_sync = 0;
   uint32_t g_perf_flags = 0;
   uint32_t g_perf_presents = 0;
#endif

#if DEVELOPMENT
   void FlushOverlayLogToReShadeLog()
   {
      static std::mutex s_flush_mutex;
      static uint64_t s_last_logged_overlay_id = 0;

      std::vector<std::pair<reshade::log::level, std::string>> pending;
      {
         const std::lock_guard flush_lock(s_flush_mutex);
         const std::shared_lock lock(Luma::OverlayLog::g_messages_mutex);
         for (const auto& msg : Luma::OverlayLog::g_messages)
         {
            if (msg.id <= s_last_logged_overlay_id)
               continue;
            s_last_logged_overlay_id = msg.id;
            reshade::log::level level = reshade::log::level::info;
            if (msg.level == Luma::OverlayLog::LogLevel::Warning)
               level = reshade::log::level::warning;
            else if (msg.level == Luma::OverlayLog::LogLevel::Error)
               level = reshade::log::level::error;
            pending.emplace_back(level, "[OverlayLog] " + msg.text);
         }
      }
      for (const auto& [level, text] : pending)
         reshade::log::message(level, text.c_str());
   }
#endif

   thread_local bool s_redirected_from_swapchain = false;
   thread_local uint32_t s_current_pass_type = 0;
   thread_local float s_current_apply_luma_bloom = 0.f;
   thread_local float s_current_sr_input_scale[2] = {1.f, 1.f};

   bool IsAdapterOutputInHDR(ID3D11Device* native_device)
   {
      ComPtr<IDXGIDevice> dxgi_device;
      ComPtr<IDXGIAdapter> adapter;
      if (FAILED(native_device->QueryInterface(IID_PPV_ARGS(dxgi_device.put()))) || FAILED(dxgi_device->GetAdapter(adapter.put())))
         return false;
      const HMONITOR target_monitor = game_window
                                         ? MonitorFromWindow(game_window, MONITOR_DEFAULTTOPRIMARY)
                                         : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
      bool any_hdr = false;
      for (UINT i = 0;; i++)
      {
         ComPtr<IDXGIOutput> output;
         if (adapter->EnumOutputs(i, output.put()) == DXGI_ERROR_NOT_FOUND)
            break;
         ComPtr<IDXGIOutput6> output6;
         DXGI_OUTPUT_DESC1 desc = {};
         if (SUCCEEDED(output->QueryInterface(IID_PPV_ARGS(output6.put()))) && SUCCEEDED(output6->GetDesc1(&desc)))
         {
            const bool is_hdr = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
            if (desc.Monitor == target_monitor)
               return is_hdr;
            any_hdr = any_hdr || is_hdr;
         }
      }
      return any_hdr;
   }

   bool GetView2DTexture(ID3D11View* view, ComPtr<ID3D11Resource>& resource, D3D11_TEXTURE2D_DESC& desc)
   {
      if (!view)
         return false;
      view->GetResource(resource.put());
      ComPtr<ID3D11Texture2D> texture;
      if (!resource || FAILED(resource->QueryInterface(texture.put())))
         return false;
      texture->GetDesc(&desc);
      return true;
   }

   ComPtr<ID3D11ComputeShader> GetNativeComputeShader(DeviceData& device_data, uint32_t hash)
   {
      const std::shared_lock lock(s_mutex_shader_objects);
      const auto it = device_data.native_compute_shaders.find(hash);
      return it != device_data.native_compute_shaders.end() ? ComPtr<ID3D11ComputeShader>(it->second.get()) : ComPtr<ID3D11ComputeShader>();
   }

   // Caller must hold s_mutex_shader_objects exclusively.
   void SyncDisplayCompositionShaderLocked(DeviceData& device_data, bool hdr10)
   {
      auto& native_ps = device_data.native_pixel_shaders;
      const auto target = native_ps.find(hdr10 ? "Q2 Display Composition HDR10"_h : "Q2 Display Composition scRGB"_h);
      const auto slot = native_ps.find("Display Composition"_h);
      if (target != native_ps.end() && target->second && slot != native_ps.end() && slot->second.get() != target->second.get())
         slot->second = target->second;
   }
} // namespace

class Quake2Game final : public Game
{
   static Quake2GameDeviceData& GetGameDeviceData(DeviceData& device_data)
   {
      return *static_cast<Quake2GameDeviceData*>(device_data.game);
   }

   static ID3D11SamplerState* GetBloomLinearSampler(ID3D11Device* native_device, Quake2GameDeviceData& game_device_data)
   {
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         if (game_device_data.bloom_linear_sampler)
            return game_device_data.bloom_linear_sampler.get();
      }
      D3D11_SAMPLER_DESC desc = {};
      desc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
      desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
      desc.MipLODBias = 0.f;
      desc.MaxAnisotropy = 1;
      desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
      desc.MinLOD = 0.f;
      desc.MaxLOD = D3D11_FLOAT32_MAX;
      ComPtr<ID3D11SamplerState> sampler;
      if (FAILED(native_device->CreateSamplerState(&desc, sampler.put())))
         return nullptr;
      const std::lock_guard lock(game_device_data.resources_mutex);
      if (!game_device_data.bloom_linear_sampler)
         game_device_data.bloom_linear_sampler = sampler;
      return game_device_data.bloom_linear_sampler.get();
   }

   static ID3D11RenderTargetView* GetHDR10SceneRTV(ID3D11Device* native_device, DeviceData& device_data, ID3D11Texture2D* back_buffer)
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      D3D11_TEXTURE2D_DESC back_buffer_desc;
      back_buffer->GetDesc(&back_buffer_desc);
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         if (game_device_data.hdr10_scene_texture && game_device_data.hdr10_scene_rtv)
         {
            D3D11_TEXTURE2D_DESC desc;
            game_device_data.hdr10_scene_texture->GetDesc(&desc);
            if (desc.Width == back_buffer_desc.Width && desc.Height == back_buffer_desc.Height)
               return game_device_data.hdr10_scene_rtv.get();
         }
      }
      D3D11_TEXTURE2D_DESC desc = {};
      desc.Width = back_buffer_desc.Width;
      desc.Height = back_buffer_desc.Height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11RenderTargetView> rtv;
      ComPtr<ID3D11ShaderResourceView> srv;
      const bool created_ok = SUCCEEDED(native_device->CreateTexture2D(&desc, nullptr, texture.put())) &&
                              SUCCEEDED(native_device->CreateRenderTargetView(texture.get(), nullptr, rtv.put())) &&
                              SUCCEEDED(native_device->CreateShaderResourceView(texture.get(), nullptr, srv.put()));
      const std::lock_guard lock(game_device_data.resources_mutex);
      if (!created_ok)
      {
         game_device_data.hdr10_scene_rtv.reset();
         game_device_data.hdr10_scene_srv.reset();
         game_device_data.hdr10_scene_texture.reset();
         return nullptr;
      }
      game_device_data.hdr10_scene_texture = texture;
      game_device_data.hdr10_scene_rtv = rtv;
      game_device_data.hdr10_scene_srv = srv;
      return game_device_data.hdr10_scene_rtv.get();
   }

   static void DrawLumaBloom(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data)
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      game_device_data.srv_luma_bloom.reset();

      ComPtr<ID3D11ShaderResourceView> srv_scene;
      native_device_context->PSGetShaderResources(0, 1, srv_scene.put());
      ComPtr<ID3D11ComputeShader> source_cs = GetNativeComputeShader(device_data, "Q2 Bloom Source CS"_h);
      if (!srv_scene || !source_cs)
         return;

      ComPtr<ID3D11Resource> scene_resource;
      D3D11_TEXTURE2D_DESC scene_desc;
      if (!GetView2DTexture(srv_scene.get(), scene_resource, scene_desc))
         return;

      ComPtr<ID3D11UnorderedAccessView> source_uav;
      ComPtr<ID3D11ShaderResourceView> source_srv;
      {
         const std::lock_guard lock(game_device_data.resources_mutex);
         if (game_device_data.luma_bloom_source_texture && game_device_data.luma_bloom_source_uav && game_device_data.luma_bloom_source_srv)
         {
            D3D11_TEXTURE2D_DESC source_desc = {};
            game_device_data.luma_bloom_source_texture->GetDesc(&source_desc);
            if (source_desc.Width == scene_desc.Width && source_desc.Height == scene_desc.Height)
            {
               source_uav = game_device_data.luma_bloom_source_uav;
               source_srv = game_device_data.luma_bloom_source_srv;
            }
         }
      }
      if (!source_uav || !source_srv)
      {
         D3D11_TEXTURE2D_DESC source_desc = {};
         source_desc.Width = scene_desc.Width;
         source_desc.Height = scene_desc.Height;
         source_desc.MipLevels = 1;
         source_desc.ArraySize = 1;
         source_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
         source_desc.SampleDesc.Count = 1;
         source_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         ComPtr<ID3D11Texture2D> tex;
         ComPtr<ID3D11UnorderedAccessView> uav;
         ComPtr<ID3D11ShaderResourceView> srv;
         const bool ok = SUCCEEDED(native_device->CreateTexture2D(&source_desc, nullptr, tex.put())) &&
                         SUCCEEDED(native_device->CreateUnorderedAccessView(tex.get(), nullptr, uav.put())) &&
                         SUCCEEDED(native_device->CreateShaderResourceView(tex.get(), nullptr, srv.put()));
         const std::lock_guard lock(game_device_data.resources_mutex);
         if (!ok)
         {
            game_device_data.luma_bloom_source_srv.reset();
            game_device_data.luma_bloom_source_uav.reset();
            game_device_data.luma_bloom_source_texture.reset();
            return;
         }
         game_device_data.luma_bloom_source_texture = tex;
         game_device_data.luma_bloom_source_uav = uav;
         game_device_data.luma_bloom_source_srv = srv;
         source_uav = uav;
         source_srv = srv;
      }

      // Scene (gamma space) to linear, Karis averaged
      {
         DrawStateStack<DrawStateStackType::Compute> compute_state;
         compute_state.Cache(native_device_context, device_data.uav_max_count);

         UINT active_w = 0, active_h = 0;
         if (!Q2SR::g_ran_this_frame.load())
         {
            const auto& mv = game_device_data.motion_vectors;
            if (mv.render_width > 0 && mv.render_height > 0 && (mv.render_width < scene_desc.Width || mv.render_height < scene_desc.Height))
            {
               active_w = mv.render_width;
               active_h = mv.render_height;
            }
         }
         SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::compute, LumaConstantBufferType::LumaSettings);
         SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::compute, LumaConstantBufferType::LumaData, active_w, active_h);

         ID3D11ShaderResourceView* const srv = srv_scene.get();
         ID3D11UnorderedAccessView* const uav = source_uav.get();
         native_device_context->CSSetShader(source_cs.get(), nullptr, 0);
         native_device_context->CSSetShaderResources(0, 1, &srv);
         native_device_context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
         const UINT groups_x = (scene_desc.Width + 8 - 1) / 8;
         const UINT groups_y = (scene_desc.Height + 8 - 1) / 8;
         native_device_context->Dispatch(groups_x, groups_y, 1);
#if DEVELOPMENT
         Trace::CustomDispatch(native_device_context, "Luma Bloom Source", groups_x, groups_y, 1);
#endif
         ID3D11UnorderedAccessView* const null_uav = nullptr;
         native_device_context->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
         ID3D11ShaderResourceView* const null_srv = nullptr;
         native_device_context->CSSetShaderResources(0, 1, &null_srv);

         compute_state.Restore(native_device_context);
      }

      // Pyramid bloom
      {
         DrawStateStack<DrawStateStackType::FullGraphics> bloom_state;
         bloom_state.Cache(native_device_context, device_data.uav_max_count);

         SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, reshade::api::shader_stage::pixel, LumaConstantBufferType::LumaSettings);
         DrawBloom(native_device, native_device_context, device_data, source_srv.get(), (int)std::size(luma_bloom_sigmas), luma_bloom_sigmas, game_device_data.srv_luma_bloom.put());

         bloom_state.Restore(native_device_context);
      }
   }

   static bool TryHandleSeparatedUIDraw(ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func, ID3D11RenderTargetView* bound_rtv0)
   {
      if (!enable_ui_separation || !device_data.has_drawn_main_post_processing || !original_draw_dispatch_func || !device_data.ui_texture_rtv || !device_data.ui_latest_original_rtv)
         return false;
      if (bound_rtv0 != device_data.ui_texture_rtv.get())
         return false;
      if (is_custom_pass && !updated_cbuffers)
      {
         s_current_pass_type = 0;
         s_current_apply_luma_bloom = 0.f;
         s_current_sr_input_scale[0] = 1.f;
         s_current_sr_input_scale[1] = 1.f;
         SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaSettings);
         SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaData);
         updated_cbuffers = true;
      }
      (*original_draw_dispatch_func)();
      ID3D11RenderTargetView* const original_rtv = device_data.ui_latest_original_rtv.get();
      native_device_context->OMSetRenderTargets(1, &original_rtv, nullptr);
      return true;
   }

   static bool IsRT0BlendEnabled(ID3D11DeviceContext* native_device_context, D3D11_RENDER_TARGET_BLEND_DESC* out_rt0_blend = nullptr)
   {
      ComPtr<ID3D11BlendState> blend_state;
      FLOAT blend_factor[4];
      UINT sample_mask;
      native_device_context->OMGetBlendState(blend_state.put(), blend_factor, &sample_mask);
      if (!blend_state)
         return false;
      D3D11_BLEND_DESC blend_desc;
      blend_state->GetDesc(&blend_desc);
      if (out_rt0_blend)
         *out_rt0_blend = blend_desc.RenderTarget[0];
      return blend_desc.RenderTarget[0].BlendEnable != FALSE;
   }

   DrawOrDispatchOverrideType OnDrawOrDispatchQ2(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func)
   {
      if (enable_ui_separation && device_data.has_drawn_main_post_processing && original_draw_dispatch_func && device_data.ui_texture_rtv && device_data.ui_latest_original_rtv)
      {
         ComPtr<ID3D11RenderTargetView> rtv;
         native_device_context->OMGetRenderTargets(1, rtv.put(), nullptr);
         if (TryHandleSeparatedUIDraw(native_device_context, cmd_list_data, device_data, stages, is_custom_pass, updated_cbuffers, original_draw_dispatch_func, rtv.get()))
            return DrawOrDispatchOverrideType::Replaced;
      }

      auto& game_device_data = GetGameDeviceData(device_data);
      const bool luma_tonemap = GetShaderDefineCompiledNumericalValue(tonemap_type_hash) >= 1;

      // Default pass data (only the final scene blit sets PassType = 1)
      s_current_pass_type = 0;
      s_current_apply_luma_bloom = 0.f;
      s_current_sr_input_scale[0] = 1.f;
      s_current_sr_input_scale[1] = 1.f;

      // Geometry draw tracking (5-MRT passes writing RT0 + RT1): captures camera, RT0, RT1, DSV, and viewmodel depth snapshot.
      // Fast path uses OMSetRenderTargets/RSSetViewports event caches (zero D3D calls on 99%+ of world draws).
      if (!game_device_data.post_passes_ran_this_frame && (stages & reshade::api::shader_stage::all_graphics) != 0)
      {
         // KEX leaves the 3D world's scaled scissor rect [0, 0, render_w, render_h] bound when drawing the
         // full-resolution offscreen UI/HUD (viewport is full-res, scissor is stale), clipping the HUD and crosshair.
         if (cmd_list_data.is_primary && game_device_data.world_seen && !game_device_data.bound_is_mrt_geom &&
             game_device_data.bound_vp_is_full_res && game_device_data.has_bound_scissor)
         {
            const bool is_fog_pass = original_shader_hashes.Contains(shader_hash::fog_pass, reshade::api::shader_stage::pixel);
            if (is_fog_pass && game_device_data.ui_scissor_expanded)
            {
               native_device_context->RSSetScissorRects(1, &game_device_data.expanded_ui_scissor_rect);
               game_device_data.bound_scissor = game_device_data.expanded_ui_scissor_rect;
               game_device_data.ui_scissor_expanded = false;
            }
            else if (!is_fog_pass)
            {
               const LONG out_w = LONG(device_data.output_resolution.x);
               const LONG out_h = LONG(device_data.output_resolution.y);
               const float sx = game_device_data.camera_history.render_scale_x_atomic.load(std::memory_order_relaxed);
               const float sy = game_device_data.camera_history.render_scale_y_atomic.load(std::memory_order_relaxed);
               const LONG ren_w = LONG(std::lrintf(float(out_w) * sx));
               const LONG ren_h = LONG(std::lrintf(float(out_h) * sy));
               const D3D11_RECT& sc = game_device_data.bound_scissor;
               if (out_w > 0 && out_h > 0 && (ren_w < out_w - 2 || ren_h < out_h - 2) &&
                   sc.left == 0 && sc.top == 0 &&
                   std::abs(sc.right - ren_w) <= 4 && std::abs(sc.bottom - ren_h) <= 4)
               {
                  game_device_data.expanded_ui_scissor_rect = sc;
                  game_device_data.ui_scissor_expanded = true;
                  const D3D11_RECT full_rect = {0, 0, out_w, out_h};
                  native_device_context->RSSetScissorRects(1, &full_rect);
                  game_device_data.bound_scissor = full_rect;
               }
            }
         }
         auto& mv = game_device_data.motion_vectors;
         if (cmd_list_data.is_primary && game_device_data.has_bound_rt_tracking)
         {
            if (game_device_data.bound_is_mrt_geom)
            {
               if (!game_device_data.camera_history.camera_read.load(std::memory_order_relaxed))
                  Q2CameraHistory::OnGeometryDraw(native_device_context, game_device_data.camera_history);
               const bool need_mv_targets = !mv.scene_resource || !mv.rt1_resource || !mv.depth_resource;
               const bool need_vm_snap = mv.world_draws_seen > 0 && !mv.world_depth_saved_this_frame && (!mv.has_bound_vp || mv.bound_vp_max_depth < 0.999f);
               if (need_mv_targets || need_vm_snap)
               {
                  ID3D11RenderTargetView* rtvs[2] = {};
                  ID3D11DepthStencilView* dsv = nullptr;
                  native_device_context->OMGetRenderTargets(2, rtvs, &dsv);
                  Q2MotionVectors::OnGeometryDraw(native_device, native_device_context, mv, rtvs[0], rtvs[1], dsv);
                  if (rtvs[0]) rtvs[0]->Release();
                  if (rtvs[1]) rtvs[1]->Release();
                  if (dsv) dsv->Release();
               }
               else
               {
                  mv.world_draws_seen++;
               }
               game_device_data.world_seen = true;
            }
         }
         else
         {
            const bool geom_done = game_device_data.world_seen &&
                                   game_device_data.camera_history.camera_read.load(std::memory_order_relaxed) &&
                                   mv.scene_resource != nullptr &&
                                   mv.rt1_resource != nullptr &&
                                   mv.depth_resource != nullptr &&
                                   mv.world_depth_saved_this_frame;
            if (!geom_done)
            {
               const bool known_geom =
                  original_shader_hashes.Contains(shader_hash::sky_layer, reshade::api::shader_stage::pixel) ||
                  original_shader_hashes.Contains(shader_hash::brush_model, reshade::api::shader_stage::pixel) ||
                  original_shader_hashes.Contains(shader_hash::brush_model_glow, reshade::api::shader_stage::pixel) ||
                  original_shader_hashes.Contains(shader_hash::md5_model, reshade::api::shader_stage::pixel);

               ID3D11RenderTargetView* rtvs[2] = {};
               ID3D11DepthStencilView* dsv = nullptr;
               native_device_context->OMGetRenderTargets(2, rtvs, &dsv);
               bool is_mrt_geom = known_geom && rtvs[0] && rtvs[1];
               if (!is_mrt_geom && rtvs[0] && rtvs[1] && dsv)
               {
                  ComPtr<ID3D11Resource> res0, res1;
                  D3D11_TEXTURE2D_DESC desc0 = {}, desc1 = {};
                  if (GetView2DTexture(rtvs[0], res0, desc0) && GetView2DTexture(rtvs[1], res1, desc1))
                  {
                     is_mrt_geom = (desc0.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) &&
                                   (desc1.Format == DXGI_FORMAT_R32G32_FLOAT || desc1.Format == DXGI_FORMAT_R16G16_FLOAT) &&
                                   desc0.Width >= 256 && desc0.Height >= 256;
                  }
               }
               if (is_mrt_geom)
               {
                  Q2CameraHistory::OnGeometryDraw(native_device_context, game_device_data.camera_history);
                  Q2MotionVectors::OnGeometryDraw(native_device, native_device_context, mv, rtvs[0], rtvs[1], dsv);
                  game_device_data.world_seen = true;
               }
               if (rtvs[0]) rtvs[0]->Release();
               if (rtvs[1]) rtvs[1]->Release();
               if (dsv) dsv->Release();
            }
         }
      }

      // Final scene-to-swapchain blit check (needed both for post-scene trigger and final tonemap blit).
      const bool is_final_scene_shader =
         original_shader_hashes.Contains(shader_hash::default_blit, reshade::api::shader_stage::pixel) ||
         original_shader_hashes.Contains(shader_hash::crt_lottes, reshade::api::shader_stage::pixel);
      bool is_final_scene_blit = false;
      if (!device_data.has_drawn_main_post_processing && is_final_scene_shader)
      {
         bool targeting_swapchain = s_redirected_from_swapchain;
         if (!targeting_swapchain)
         {
            if (cmd_list_data.is_primary && game_device_data.has_bound_rt_tracking)
            {
               targeting_swapchain = game_device_data.bound_rtv0_is_swapchain;
            }
            else
            {
               ComPtr<ID3D11RenderTargetView> rtv;
               native_device_context->OMGetRenderTargets(1, rtv.put(), nullptr);
               ComPtr<ID3D11Resource> render_target;
               if (rtv)
                  rtv->GetResource(render_target.put());
               const std::shared_lock lock(device_data.mutex);
               targeting_swapchain = render_target && device_data.back_buffers.contains((uint64_t)render_target.get());
            }
         }
         is_final_scene_blit = targeting_swapchain && !IsRT0BlendEnabled(native_device_context);
      }

      // Once-per-frame post-scene passes (MV/Depth prep -> Super Resolution -> Jimenez/Kino Motion Blur)
      const bool post_trigger =
         original_shader_hashes.Contains(shader_hash::bloom_prefilter, reshade::api::shader_stage::pixel) ||
         original_shader_hashes.Contains(shader_hash::smaa_edge, reshade::api::shader_stage::pixel) ||
         original_shader_hashes.Contains(shader_hash::motion_blur_pack, reshade::api::shader_stage::pixel) ||
         original_shader_hashes.Contains(shader_hash::dof_bokeh_blur, reshade::api::shader_stage::pixel) ||
         is_final_scene_blit;

      if (post_trigger && game_device_data.world_seen && !game_device_data.post_passes_ran_this_frame)
      {
         game_device_data.post_passes_ran_this_frame = true;

         ComPtr<ID3D11ComputeShader> prep_cs = GetNativeComputeShader(device_data, "Q2 MV Prep CS"_h);
         const bool prep_pending = Q2MotionVectors::IsActive() && prep_cs && game_device_data.motion_vectors.depth_resource != nullptr;
         const bool sr_pending = prep_pending && Q2SR::GetActiveInstance(device_data) != nullptr;
         ComPtr<ID3D11ComputeShader> mb_vel = GetNativeComputeShader(device_data, "Q2 Motion Blur Velocity CS"_h);
         ComPtr<ID3D11ComputeShader> mb_th = GetNativeComputeShader(device_data, "Q2 Motion Blur TileMax H CS"_h);
         ComPtr<ID3D11ComputeShader> mb_tv = GetNativeComputeShader(device_data, "Q2 Motion Blur TileMax V CS"_h);
         ComPtr<ID3D11ComputeShader> mb_nm = GetNativeComputeShader(device_data, "Q2 Motion Blur NeighborMax CS"_h);
         ComPtr<ID3D11ComputeShader> mb_jimenez = GetNativeComputeShader(device_data, "Q2 Motion Blur Reconstruction CS"_h);
         ComPtr<ID3D11ComputeShader> mb_kino = GetNativeComputeShader(device_data, "Q2 Motion Blur Reconstruction Kino CS"_h);
         ComPtr<ID3D11ComputeShader> mb_recon = (mb_kino && (Q2MotionBlur::g_algorithm == 1 || !mb_jimenez)) ? mb_kino : mb_jimenez;
         ID3D11ComputeShader* const mb_cs[5] = {mb_vel.get(), mb_th.get(), mb_tv.get(), mb_nm.get(), mb_recon.get()};
         const bool blur_pending = prep_pending && Q2MotionBlur::IsActive() && mb_cs[0] && mb_cs[1] && mb_cs[2] && mb_cs[3] && mb_cs[4];

         if (prep_pending)
         {
            // Keep G-buffer RT0 as scene_resource (Bloom Prefilter reads RT4, not scene color).
            if (!game_device_data.motion_vectors.scene_resource &&
                (original_shader_hashes.Contains(shader_hash::smaa_edge, reshade::api::shader_stage::pixel) || is_final_scene_blit))
            {
               ComPtr<ID3D11ShaderResourceView> srv0;
               native_device_context->PSGetShaderResources(0, 1, srv0.put());
               ComPtr<ID3D11Resource> ps_t0_res;
               D3D11_TEXTURE2D_DESC ps_t0_desc = {};
               if (GetView2DTexture(srv0.get(), ps_t0_res, ps_t0_desc) &&
                   ps_t0_desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
                   ps_t0_desc.SampleDesc.Count == 1 &&
                   ps_t0_desc.Width >= 256 && ps_t0_desc.Height >= 256)
               {
                  game_device_data.motion_vectors.scene_resource = ps_t0_res;
               }
            }

            DrawStateStack<DrawStateStackType::FullGraphics> gs;
            DrawStateStack<DrawStateStackType::Compute> cs_stack;
#if DEVELOPMENT
            LARGE_INTEGER post_t0 = {}, post_t1 = {}, post_freq = {};
            if (Q2SR::g_profile_gpu)
               QueryPerformanceCounter(&post_t0);
#endif
            gs.Cache(native_device_context, device_data.uav_max_count);
            cs_stack.Cache(native_device_context, device_data.uav_max_count);

            const bool prepped = Q2MotionVectors::RunPrep(native_device, native_device_context, game_device_data.camera_history, game_device_data.motion_vectors, prep_cs.get());
            if (prepped)
            {
               if (sr_pending)
                  Q2SR::Run(native_device, native_device_context, device_data, game_device_data.camera_history, game_device_data.motion_vectors, game_device_data.super_resolution, game_device_data.frame, blur_pending);
               if (blur_pending)
                  Q2MotionBlur::Run(native_device, native_device_context, game_device_data.camera_history, game_device_data.motion_vectors, game_device_data.motion_blur, game_device_data.motion_vectors.scene_resource.get(), Q2SR::GetPendingOutputSRV(game_device_data.super_resolution), mb_cs, game_device_data.frame);
               Q2SR::FlushOutput(native_device_context, game_device_data.super_resolution, game_device_data.motion_vectors.scene_resource.get(), blur_pending && Q2MotionBlur::g_ran_this_frame.load());
            }

            cs_stack.Restore(native_device_context);
            gs.Restore(native_device_context);
#if DEVELOPMENT
            if (Q2SR::g_profile_gpu)
            {
               QueryPerformanceCounter(&post_t1);
               QueryPerformanceFrequency(&post_freq);
               if (post_freq.QuadPart > 0)
                  Q2SR::g_post_cpu_us = uint32_t(double(post_t1.QuadPart - post_t0.QuadPart) * 1e6 / double(post_freq.QuadPart) + 0.5);
            }
#endif
         }

#if DEVELOPMENT
         static bool s_logged_first_post_trigger = false;
         if (!std::exchange(s_logged_first_post_trigger, true))
         {
            UINT sw = 0, sh = 0;
            if (game_device_data.motion_vectors.scene_resource)
            {
               ComPtr<ID3D11Texture2D> st;
               if (SUCCEEDED(game_device_data.motion_vectors.scene_resource->QueryInterface(st.put())))
               {
                  D3D11_TEXTURE2D_DESC sd = {};
                  st->GetDesc(&sd);
                  sw = sd.Width;
                  sh = sd.Height;
               }
            }
            reshade::log::message(reshade::log::level::info,
               std::format("[Q2 Diag] first post_trigger: prep={}, sr_pending={}, sr_type={}, sr_ran={}, blur_pending={}, mb_ran={}, hdr10={}, scene={}x{}",
                  prep_pending ? 1 : 0, sr_pending ? 1 : 0, int(device_data.sr_type),
                  Q2SR::g_ran_this_frame.load() ? 1 : 0, blur_pending ? 1 : 0,
                  Q2MotionBlur::g_ran_this_frame.load() ? 1 : 0,
                  game_device_data.output_hdr10_active ? 1 : 0, sw, sh)
                  .c_str());
         }
#endif

#if DEVELOPMENT
         if (Q2MVWarpTest::g_enable && game_device_data.motion_vectors.scene_resource && game_device_data.motion_vectors.mv_srv && game_device_data.motion_vectors.object_motion_srv && game_device_data.frame != game_device_data.mv_warp_test_frame)
         {
            game_device_data.mv_warp_test_frame = game_device_data.frame;
            if (ComPtr<ID3D11ComputeShader> warp_cs = GetNativeComputeShader(device_data, "Q2 MV Warp Test CS"_h))
               Q2MVWarpTest::Run(native_device, native_device_context, game_device_data.mv_warp_test, game_device_data.motion_vectors.scene_resource.get(), game_device_data.motion_vectors.mv_srv.get(), game_device_data.motion_vectors.object_motion_srv.get(), game_device_data.motion_vectors.render_width, game_device_data.motion_vectors.render_height, warp_cs.get(), device_data.sampler_state_linear.get());
         }
#endif
      }

      // Skip game SMAA when Super Resolution anti-aliased the frame; copy t0 -> rt0 on neighborhood blend so downstream passes stay valid.
      if (Q2SR::g_ran_this_frame.load())
      {
         if (original_shader_hashes.Contains(shader_hash::smaa_edge, reshade::api::shader_stage::pixel) ||
             original_shader_hashes.Contains(shader_hash::smaa_weights, reshade::api::shader_stage::pixel))
            return DrawOrDispatchOverrideType::Skip;
         if (original_shader_hashes.Contains(shader_hash::smaa_blend, reshade::api::shader_stage::pixel))
         {
            ComPtr<ID3D11ShaderResourceView> srv0;
            ComPtr<ID3D11RenderTargetView> rtv0;
            native_device_context->PSGetShaderResources(0, 1, srv0.put());
            native_device_context->OMGetRenderTargets(1, rtv0.put(), nullptr);
            ComPtr<ID3D11Resource> src_res, dst_res;
            D3D11_TEXTURE2D_DESC src_desc = {}, dst_desc = {};
            if (GetView2DTexture(srv0.get(), src_res, src_desc) && GetView2DTexture(rtv0.get(), dst_res, dst_desc) &&
                src_res.get() != dst_res.get() &&
                src_desc.Width == dst_desc.Width && src_desc.Height == dst_desc.Height && src_desc.Format == dst_desc.Format)
            {
               native_device_context->CopyResource(dst_res.get(), src_res.get());
               game_device_data.smaa_copy_target = dst_res;
               return DrawOrDispatchOverrideType::Replaced;
            }
         }
         // Preserve full-res SR output across the post-SMAA copy-back Default Blit (at r_resolutionscale < 1.0 a shader blit would downscale to the subrect).
         if (game_device_data.smaa_copy_target &&
             original_shader_hashes.Contains(shader_hash::default_blit, reshade::api::shader_stage::pixel) &&
             !IsRT0BlendEnabled(native_device_context))
         {
            ComPtr<ID3D11ShaderResourceView> srv0;
            ComPtr<ID3D11RenderTargetView> rtv0;
            native_device_context->PSGetShaderResources(0, 1, srv0.put());
            native_device_context->OMGetRenderTargets(1, rtv0.put(), nullptr);
            ComPtr<ID3D11Resource> src_res, dst_res;
            D3D11_TEXTURE2D_DESC src_desc = {}, dst_desc = {};
            if (GetView2DTexture(srv0.get(), src_res, src_desc) &&
                src_res.get() == game_device_data.smaa_copy_target.get() &&
                GetView2DTexture(rtv0.get(), dst_res, dst_desc) &&
                src_res.get() != dst_res.get() &&
                src_desc.Width == dst_desc.Width && src_desc.Height == dst_desc.Height && src_desc.Format == dst_desc.Format)
            {
               native_device_context->CopyResource(dst_res.get(), src_res.get());
               game_device_data.smaa_copy_target.reset();
               return DrawOrDispatchOverrideType::Replaced;
            }
         }
      }

      // Skip game Motion Blur when Luma Motion Blur is active; copy t0 -> rt0 on apply pass so KEX's subsequent CopyResource never copies black.
      if (Q2MotionBlur::IsActive())
      {
         if (original_shader_hashes.Contains(shader_hash::motion_blur_pack, reshade::api::shader_stage::pixel) ||
             original_shader_hashes.Contains(shader_hash::motion_blur_tile_gen, reshade::api::shader_stage::pixel) ||
             original_shader_hashes.Contains(shader_hash::motion_blur_neighborhood, reshade::api::shader_stage::pixel))
            return DrawOrDispatchOverrideType::Skip;
         if (original_shader_hashes.Contains(shader_hash::motion_blur_apply, reshade::api::shader_stage::pixel))
         {
            ComPtr<ID3D11ShaderResourceView> srv0;
            ComPtr<ID3D11RenderTargetView> rtv0;
            native_device_context->PSGetShaderResources(0, 1, srv0.put());
            native_device_context->OMGetRenderTargets(1, rtv0.put(), nullptr);
            ComPtr<ID3D11Resource> src_res, dst_res;
            D3D11_TEXTURE2D_DESC src_desc = {}, dst_desc = {};
            if (GetView2DTexture(srv0.get(), src_res, src_desc) && GetView2DTexture(rtv0.get(), dst_res, dst_desc) &&
                src_res.get() != dst_res.get() &&
                src_desc.Width == dst_desc.Width && src_desc.Height == dst_desc.Height && src_desc.Format == dst_desc.Format)
            {
               native_device_context->CopyResource(dst_res.get(), src_res.get());
               return DrawOrDispatchOverrideType::Replaced;
            }
         }
      }

      // Game bloom skip when Luma Bloom is active
      if (original_shader_hashes.Contains(shader_hash::bloom_prefilter, reshade::api::shader_stage::pixel))
      {
         game_device_data.game_bloom_seen = true;
         if (luma_tonemap && cb_luma_global_settings.GameSettings.LumaBloom > 0.f)
         {
            game_device_data.skipping_game_bloom = true;
            return DrawOrDispatchOverrideType::Skip;
         }
      }
      if (game_device_data.skipping_game_bloom)
      {
         if (original_shader_hashes.Contains(shader_hash::bloom_blur, reshade::api::shader_stage::pixel))
            return DrawOrDispatchOverrideType::Skip;
         if (original_shader_hashes.Contains(shader_hash::default_blit, reshade::api::shader_stage::pixel))
         {
            D3D11_RENDER_TARGET_BLEND_DESC rt0_blend = {};
            if (IsRT0BlendEnabled(native_device_context, &rt0_blend) && rt0_blend.SrcBlend == D3D11_BLEND_ONE && rt0_blend.DestBlend == D3D11_BLEND_ONE)
            {
               ComPtr<ID3D11ShaderResourceView> srv0;
               native_device_context->PSGetShaderResources(0, 1, srv0.put());
               ComPtr<ID3D11Resource> res0;
               D3D11_TEXTURE2D_DESC desc0 = {};
               if (GetView2DTexture(srv0.get(), res0, desc0) && desc0.Width == 256 && desc0.Height == 256)
               {
                  game_device_data.skipping_game_bloom = false;
                  return DrawOrDispatchOverrideType::Skip;
               }
            }
         }
      }

      // Final scene-to-swapchain blit (0x44E46CA9 or CRT 0xAF7E458D, unblended, targeting swapchain before UI composites)
      if (is_final_scene_blit)
      {
         device_data.has_drawn_main_post_processing = true;

         const bool apply_luma_bloom = luma_tonemap && cb_luma_global_settings.GameSettings.LumaBloom > 0.f && game_device_data.game_bloom_seen;
         if (apply_luma_bloom && !game_device_data.has_drawn_luma_bloom)
         {
            game_device_data.has_drawn_luma_bloom = true;
            DrawLumaBloom(native_device, native_device_context, cmd_list_data, device_data);
         }

         if (luma_tonemap && original_draw_dispatch_func)
         {
            ID3D11ShaderResourceView* const srv_bloom = apply_luma_bloom ? game_device_data.srv_luma_bloom.get() : nullptr;
            native_device_context->PSSetShaderResources(luma_bloom_slot, 1, &srv_bloom);

            ID3D11SamplerState* const bloom_sampler = GetBloomLinearSampler(native_device, game_device_data);
            ComPtr<ID3D11SamplerState> previous_sampler;
            if (bloom_sampler)
            {
               native_device_context->PSGetSamplers(bloom_linear_sampler_slot, 1, previous_sampler.put());
               native_device_context->PSSetSamplers(bloom_linear_sampler_slot, 1, &bloom_sampler);
            }

            s_current_pass_type = 1;
            s_current_apply_luma_bloom = apply_luma_bloom ? 1.f : 0.f;
            if (Q2SR::g_ran_this_frame.load())
            {
               s_current_sr_input_scale[0] = Q2SR::g_last_input_scale_x;
               s_current_sr_input_scale[1] = Q2SR::g_last_input_scale_y;
            }
            SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaSettings);
            SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaData);
            updated_cbuffers = true;

            (*original_draw_dispatch_func)();

            s_current_pass_type = 0;
            s_current_apply_luma_bloom = 0.f;
            s_current_sr_input_scale[0] = 1.f;
            s_current_sr_input_scale[1] = 1.f;
            SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaData);
            if (bloom_sampler)
            {
               ID3D11SamplerState* const restored_sampler = previous_sampler.get();
               native_device_context->PSSetSamplers(bloom_linear_sampler_slot, 1, &restored_sampler);
            }
            ID3D11ShaderResourceView* const null_srv = nullptr;
            native_device_context->PSSetShaderResources(luma_bloom_slot, 1, &null_srv);
            return DrawOrDispatchOverrideType::Replaced;
         }
      }

      return DrawOrDispatchOverrideType::None;
   }

public:
   void OnInit(bool async) override
   {
      std::vector<ShaderDefineData> game_shader_defines_data = {
         {"TONEMAP_TYPE", '1', true, false, "0 - Vanilla SDR\n1 - Luma HDR (Vanilla+)", 1},
      };
      shader_defines_data.append_range(game_shader_defines_data);
      assert(shader_defines_data.size() < MAX_SHADER_DEFINES);

      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('0');
      GetShaderDefineData(EARLY_DISPLAY_ENCODING_HASH).SetDefaultValue('0');
      GetShaderDefineData(VANILLA_ENCODING_TYPE_HASH).SetDefaultValue('0');
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('1');
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('3');
      GetShaderDefineData(GAMUT_MAPPING_TYPE_HASH).SetDefaultValue('1');

      enable_ui_separation = true;
      ui_separation_format = DXGI_FORMAT_R16G16B16A16_UNORM;

      luma_settings_cbuffer_index = 13;
      luma_data_cbuffer_index = 12;
      luma_ui_cbuffer_index = -1;

      auto& s = cb_luma_global_settings.GameSettings;
      auto& d = default_luma_global_game_settings;
      d.DevBypassFlags = s.DevBypassFlags = 0;
      d.LumaBloom = s.LumaBloom = 1.f;
      d.LumaBloomIntensity = s.LumaBloomIntensity = 1.f;
      d.LumaBloomThreshold = s.LumaBloomThreshold = 0.45f;
      d.SDRTonemap = s.SDRTonemap = 0.f;
      d.Dithering = s.Dithering = 1.f;
      d.PrismHighlights = s.PrismHighlights = 1.f;
      d.PrismShadows = s.PrismShadows = 0.72f;
      d.PrismShadowSoftness = s.PrismShadowSoftness = 0.56f;
      d.PrismContrast = s.PrismContrast = 1.075f;
      d.PrismSaturation = s.PrismSaturation = 1.f;
      d.PrismHighlightSaturation = s.PrismHighlightSaturation = 1.f;
      d.PrismHighlightDefinition = s.PrismHighlightDefinition = 1.f;
      d.PrismBlowout = s.PrismBlowout = 0.f;
      d.PrismFlare = s.PrismFlare = 0.f;
      d.PrismWhiteClip = s.PrismWhiteClip = 12.f;
      d.PrismGamutGuard = s.PrismGamutGuard = 1.f;

      native_shaders_definitions.emplace("Q2 Bloom Source CS"_h, ShaderDefinition{"Luma_Q2_BloomSource", reshade::api::pipeline_subobject_type::compute_shader});
      native_shaders_definitions.emplace("Q2 MV Prep CS"_h, ShaderDefinition{"Luma_Q2_MVPrep", reshade::api::pipeline_subobject_type::compute_shader});
      native_shaders_definitions.emplace("Q2 Motion Blur Velocity CS"_h, ShaderDefinition{"Luma_Q2_MotionBlur", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, {{"MB_PASS", "0"}}});
      native_shaders_definitions.emplace("Q2 Motion Blur TileMax H CS"_h, ShaderDefinition{"Luma_Q2_MotionBlur", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, {{"MB_PASS", "1"}}});
      native_shaders_definitions.emplace("Q2 Motion Blur TileMax V CS"_h, ShaderDefinition{"Luma_Q2_MotionBlur", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, {{"MB_PASS", "2"}}});
      native_shaders_definitions.emplace("Q2 Motion Blur NeighborMax CS"_h, ShaderDefinition{"Luma_Q2_MotionBlur", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, {{"MB_PASS", "3"}}});
      native_shaders_definitions.emplace("Q2 Motion Blur Reconstruction CS"_h, ShaderDefinition{"Luma_Q2_MotionBlur", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, {{"MB_PASS", "4"}, {"MB_RECONSTRUCTION", "1"}}});
      native_shaders_definitions.emplace("Q2 Motion Blur Reconstruction Kino CS"_h, ShaderDefinition{"Luma_Q2_MotionBlur", reshade::api::pipeline_subobject_type::compute_shader, nullptr, nullptr, {{"MB_PASS", "4"}, {"MB_RECONSTRUCTION", "0"}}});
#if DEVELOPMENT
      native_shaders_definitions.emplace("Q2 MV Warp Test CS"_h, ShaderDefinition{"Luma_Q2_MVWarpTest", reshade::api::pipeline_subobject_type::compute_shader});
      Mcp::RegisterToggles({
         {"Allow Tearing Present0", &g_allow_tearing_on_sync0},
         {"Nullify Game SMAA", &Q2EngineCvars::g_nullify_game_smaa},
         {"Nullify Game Motion Blur", &Q2EngineCvars::g_nullify_game_mb},
         {"Profile GPU Timers", &Q2SR::g_profile_gpu},
         {"Motion Blur Debug", &Q2MotionBlur::g_debug},
         {"MV Jitter", &Q2Jitter::g_toggle},
         {"MV Warp Test", &Q2MVWarpTest::g_enable},
         {"SR Jitter Flip X", &Q2SR::g_flip_jitter_x},
         {"SR Jitter Flip Y", &Q2SR::g_flip_jitter_y},
         {"SR MV Flip X", &Q2SR::g_flip_mv_x},
         {"SR MV Flip Y", &Q2SR::g_flip_mv_y},
         {"SR Auto Exposure", &Q2SR::g_auto_exposure},
      });
      Mcp::RegisterValues({
         {"render_scale", &Q2EngineCvars::g_render_scale, Q2EngineCvars::kMinRenderScale, Q2EngineCvars::kMaxRenderScale},
      });
      Mcp::RegisterCounters({
         {"cvar.int_overrides", &Q2EngineCvars::g_int_overrides},
         {"cvar.float_overrides", &Q2EngineCvars::g_float_overrides},
         {"cvar.bool_overrides", &Q2EngineCvars::g_bool_overrides},
         {"perf.frame_us", &g_perf_frame_us},
         {"perf.app_us", &g_perf_app_us},
         {"perf.present_us", &g_perf_present_us},
         {"perf.dxgi_us", &g_perf_dxgi_us},
         {"perf.sync", &g_perf_sync},
         {"perf.flags", &g_perf_flags},
         {"perf.presents", &g_perf_presents},
         {"sr.draws", &Q2SR::g_draws},
         {"sr.resets", &Q2SR::g_resets},
         {"sr.failures", &Q2SR::g_failures},
         {"sr.config_updates", &Q2SR::g_config_updates},
         {"sr.cpu_us", &Q2SR::g_cpu_us},
         {"sr.gpu_us", &Q2SR::g_gpu_us},
         {"sr.post_cpu_us", &Q2SR::g_post_cpu_us},
         {"jitter.patched_writes", &Q2Jitter::g_patched_writes_last_frame},
         {"jitter.skipped_ortho", &Q2Jitter::g_skipped_ortho_last_frame},
         {"jitter.skipped_size", &Q2Jitter::g_skipped_size_last_frame},
         {"jitter.index", &Q2Jitter::g_index_last_frame},
         {"mv.prep_runs", &Q2MotionVectors::g_prep_runs_last_frame},
         {"mv.rt1_upgrades", &Q2MotionVectors::g_rt1_upgrades_last_frame},
         {"mv.depth_snapshots", &Q2MotionVectors::g_depth_snapshots_last_frame},
         {"mv.camera_valid", &Q2CameraHistory::g_camera_valid_last_frame},
         {"mv.camera_moved", &Q2CameraHistory::g_camera_moved_last_frame},
         {"mv.camera_cut", &Q2CameraHistory::g_camera_cut_last_frame},
         {"mv.cb_shadows", &Q2CameraHistory::g_cb_shadows_last_frame},
         {"mv.warp_runs", &Q2MVWarpTest::g_runs},
         {"mb.runs", &Q2MotionBlur::g_runs_last_frame},
         {"mb.fps_factor_x100", &Q2MotionBlur::g_fps_factor_x100},
         {"mb.us_p0", &Q2MotionBlur::g_us_p0},
         {"mb.us_p1", &Q2MotionBlur::g_us_p1},
         {"mb.us_p2", &Q2MotionBlur::g_us_p2},
         {"mb.us_p3", &Q2MotionBlur::g_us_p3},
         {"mb.us_p4", &Q2MotionBlur::g_us_p4},
         {"mb.us_copy", &Q2MotionBlur::g_us_copy},
         {"mb.us_total", &Q2MotionBlur::g_us_total},
      });
      Mcp::RegisterTextures({
         {"q2.mv", [](DeviceData& d) -> ID3D11DeviceChild*
            { return GetGameDeviceData(d).motion_vectors.mv.get(); }},
         {"q2.scene_depth", [](DeviceData& d) -> ID3D11DeviceChild*
            { return GetGameDeviceData(d).motion_vectors.scene_depth.get(); }},
         {"q2.viewmodel_mask", [](DeviceData& d) -> ID3D11DeviceChild*
            { return GetGameDeviceData(d).motion_vectors.viewmodel_mask.get(); }},
         {"q2.mb_velocity", [](DeviceData& d) -> ID3D11DeviceChild*
            { return GetGameDeviceData(d).motion_blur.velocity.get(); }},
         {"q2.mv_warp", [](DeviceData& d) -> ID3D11DeviceChild*
            { return GetGameDeviceData(d).mv_warp_test.output.get(); }},
      });
#endif

      native_shaders_definitions.erase(CompileTimeStringHash("Display Composition"));
      native_shaders_definitions.emplace(CompileTimeStringHash("Display Composition"), ShaderDefinition{"Luma_Q2_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"Q2_HDR10_OUTPUT", "0"}}});
      native_shaders_definitions.emplace(CompileTimeStringHash("Q2 Display Composition scRGB"), ShaderDefinition{"Luma_Q2_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"Q2_HDR10_OUTPUT", "0"}}});
      native_shaders_definitions.emplace(CompileTimeStringHash("Q2 Display Composition HDR10"), ShaderDefinition{"Luma_Q2_DisplayComposition", reshade::api::pipeline_subobject_type::pixel_shader, nullptr, nullptr, {{"Q2_HDR10_OUTPUT", "1"}}});
   }

   void OnNativeShadersRecreated(DeviceData& device_data, const std::vector<NativeShaderReplacementData>& /*replacements*/) override
   {
      if (device_data.game)
         SyncDisplayCompositionShaderLocked(device_data, GetGameDeviceData(device_data).output_hdr10_active);
   }

   void OnInitDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      // Allow 1 frame of CPU-GPU overlap (matching 2 swapchain backbuffers) instead of Core's serialized latency 1.
      ComPtr<IDXGIDevice1> dxgi_device1;
      if (SUCCEEDED(native_device->QueryInterface(IID_PPV_ARGS(dxgi_device1.put()))))
         dxgi_device1->SetMaximumFrameLatency(UINT(std::clamp(g_max_frame_latency, 1, 3)));

      Q2EngineCvars::Install();
      g_output_hdr10_active = IsAdapterOutputInHDR(native_device);
      swapchain_upgrade_type = g_output_hdr10_active ? SwapchainUpgradeType::HDR10 : SwapchainUpgradeType::scRGB;
      GetGameDeviceData(device_data).output_hdr10_active = g_output_hdr10_active;
      Q2EngineCvars::SetActive(device_data.sr_type != SR::Type::None && !device_data.sr_suppressed, Q2MotionBlur::IsActive());
   }

   void OnInitSwapchain(reshade::api::swapchain* swapchain) override
   {
      extern void Quake2InstallSetFullscreenStateDedupHook(reshade::api::swapchain * swapchain);
      reshade::api::device* const device = swapchain->get_device();
      const reshade::api::resource_desc desc = device->get_resource_desc(swapchain->get_current_back_buffer());
      const bool hdr10 = desc.texture.format == reshade::api::format::r10g10b10a2_unorm;
      auto* native_sc = reinterpret_cast<IDXGISwapChain*>(swapchain->get_native());
      DXGI_SWAP_CHAIN_DESC sc_desc = {};
      const bool got_sc_desc = native_sc && SUCCEEDED(native_sc->GetDesc(&sc_desc));
      reshade::log::message(reshade::log::level::info,
         std::format("[Q2] OnInitSwapchain {}x{} fmt={} hdr10={} (sc: bufs={} effect={} win={} flags=0x{:X})",
            desc.texture.width, desc.texture.height, int(desc.texture.format), hdr10 ? 1 : 0,
            got_sc_desc ? sc_desc.BufferCount : 0u, got_sc_desc ? int(sc_desc.SwapEffect) : -1,
            got_sc_desc ? int(sc_desc.Windowed) : -1, got_sc_desc ? sc_desc.Flags : 0u)
            .c_str());
#if DEVELOPMENT
      FlushOverlayLogToReShadeLog();
#endif
      // Ignore tiny/0x0 secondary overlay swapchains (e.g. GOG Galaxy Overlay) so they never clobber the main swapchain's HDR10 state.
      if (desc.texture.width < 256 || desc.texture.height < 256)
         return;
      g_swapchain_allow_tearing.store(
         got_sc_desc && sc_desc.Windowed && (sc_desc.Flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) != 0,
         std::memory_order_relaxed);
      if (DeviceData* const device_data = device->get_private_data<DeviceData>())
      {
         auto& gd = GetGameDeviceData(*device_data);
         gd.output_hdr10_active = hdr10;
         gd.has_bound_rt_tracking = false;
         gd.cached_mrt_rtv0 = gd.cached_mrt_rtv1 = gd.cached_mrt_dsv = 0;
         gd.bound_rtv0_is_swapchain = false;
         gd.bound_is_mrt_geom = false;
         gd.bound_vp_is_full_res = false;
         gd.has_bound_scissor = false;
         gd.ui_scissor_expanded = false;
         const std::unique_lock lock(s_mutex_shader_objects);
         SyncDisplayCompositionShaderLocked(*device_data, hdr10);
      }
      g_output_hdr10_active = hdr10;
      Quake2InstallSetFullscreenStateDedupHook(swapchain);
   }

   void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      auto* game_data = new Quake2GameDeviceData;
      game_data->output_hdr10_active = g_output_hdr10_active;
      device_data.game = game_data;
   }

   void OnDestroyDeviceData(DeviceData& device_data) override
   {
      if (device_data.game)
      {
         auto& game_device_data = GetGameDeviceData(device_data);
         delete &game_device_data;
         device_data.game = nullptr;
      }
      Game::OnDestroyDeviceData(device_data);
   }

   bool FilterUpgradeResource(const reshade::api::resource_desc& original_desc, DeviceData& device_data, bool has_initial_data) override
   {
      const uint32_t w = original_desc.texture.width;
      const uint32_t h = original_desc.texture.height;
      // Only allow square textures for Quake II's bloom chain (1024/512/256 non-array render targets with no initial data).
      if (w == h)
      {
         return (original_desc.usage & reshade::api::resource_usage::render_target) != 0 &&
                !has_initial_data &&
                original_desc.texture.depth_or_layers == 1 &&
                (w == 1024 || w == 512 || w == 256);
      }
      return true;
   }

   void UpdateLumaInstanceDataCB(CB::LumaInstanceDataPadded& data, CommandListData& cmd_list_data, DeviceData& device_data) override
   {
      data.GameData.PassType = s_current_pass_type;
      data.GameData.ApplyLumaBloom = s_current_apply_luma_bloom;
      data.GameData.SRInputScale = {s_current_sr_input_scale[0], s_current_sr_input_scale[1]};
   }

   DrawOrDispatchOverrideType OnDrawOrDispatch(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      if (!game_device_data.output_hdr10_active || !original_draw_dispatch_func || (stages & reshade::api::shader_stage::all_graphics) == 0)
         return OnDrawOrDispatchQ2(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);

      // Fast path: skip OMGetRenderTargets + GetResource + device_data.mutex on all offscreen draws (~95%+ of frame).
      if (cmd_list_data.is_primary && game_device_data.has_bound_rt_tracking && !game_device_data.bound_rtv0_is_swapchain)
         return OnDrawOrDispatchQ2(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);

      bool targeting_swapchain = false;
      ComPtr<ID3D11Texture2D> back_buffer;
      {
         ComPtr<ID3D11RenderTargetView> rtv0;
         native_device_context->OMGetRenderTargets(1, rtv0.put(), nullptr);
         if (rtv0)
         {
            if (TryHandleSeparatedUIDraw(native_device_context, cmd_list_data, device_data, stages, is_custom_pass, updated_cbuffers, original_draw_dispatch_func, rtv0.get()))
               return DrawOrDispatchOverrideType::Replaced;
            ComPtr<ID3D11Resource> render_target;
            rtv0->GetResource(render_target.put());
            {
               const std::shared_lock lock(device_data.mutex);
               targeting_swapchain = render_target && device_data.back_buffers.contains((uint64_t)render_target.get());
            }
            if (targeting_swapchain)
               render_target->QueryInterface(IID_PPV_ARGS(back_buffer.put()));
         }
      }

      ID3D11RenderTargetView* const scene_rtv = targeting_swapchain && back_buffer ? GetHDR10SceneRTV(native_device, device_data, back_buffer.get()) : nullptr;
      if (!scene_rtv)
         return OnDrawOrDispatchQ2(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);

      ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      ID3D11DepthStencilView* dsv = nullptr;
      native_device_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
      DrawOrDispatchOverrideType result;
      {
         ID3D11ShaderResourceView* const null_srv = nullptr;
         native_device_context->PSSetShaderResources(hdr10_scene_slot, 1, &null_srv);
         ID3D11RenderTargetView* redirected_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
         std::copy(std::begin(rtvs), std::end(rtvs), redirected_rtvs);
         redirected_rtvs[0] = scene_rtv;
         native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, redirected_rtvs, dsv);

         s_redirected_from_swapchain = true;
         result = OnDrawOrDispatchQ2(native_device, native_device_context, cmd_list_data, device_data, stages, original_shader_hashes, is_custom_pass, updated_cbuffers, original_draw_dispatch_func);
         s_redirected_from_swapchain = false;
         if (result == DrawOrDispatchOverrideType::None)
         {
            if (is_custom_pass && !updated_cbuffers)
            {
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaSettings);
               SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data, stages, LumaConstantBufferType::LumaData);
               updated_cbuffers = true;
            }
            (*original_draw_dispatch_func)();
            result = DrawOrDispatchOverrideType::Replaced;
         }

         native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
         ID3D11ShaderResourceView* const scene_srv = game_device_data.hdr10_scene_srv.get();
         native_device_context->PSSetShaderResources(hdr10_scene_slot, 1, &scene_srv);
      }
      for (ID3D11RenderTargetView* rtv : rtvs)
         if (rtv)
            rtv->Release();
      if (dsv)
         dsv->Release();
      return result;
   }

   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
#if DEVELOPMENT
      FlushOverlayLogToReShadeLog();
#endif
      // Ignore secondary overlay devices (e.g. GOG Galaxy Overlay's 0x0 swapchain) so they never reset global MV/SR/MB/Jitter state.
      if (device_data.output_resolution.x < 256 || device_data.output_resolution.y < 256)
         return;

      auto& game_device_data = GetGameDeviceData(device_data);
      const bool world_seen = game_device_data.world_seen;
      const float render_height = float(game_device_data.motion_vectors.render_height);

      game_device_data.frame++;
      game_device_data.world_seen = false;
      game_device_data.post_passes_ran_this_frame = false;
      game_device_data.has_bound_rt_tracking = false;
      game_device_data.bound_rtv0_is_swapchain = false;
      game_device_data.bound_is_mrt_geom = false;
      game_device_data.ui_scissor_expanded = false;
      game_device_data.smaa_copy_target.reset();
      game_device_data.has_drawn_luma_bloom = false;
      game_device_data.skipping_game_bloom = false;
      game_device_data.game_bloom_seen = false;
      game_device_data.srv_luma_bloom.reset();
      device_data.has_drawn_main_post_processing = false;

      Q2CameraHistory::OnPresent(game_device_data.camera_history);
      const bool sr_active = Q2SR::OnPresent(device_data, game_device_data.super_resolution, world_seen, render_height);
      const bool mb_active = Q2MotionBlur::IsActive();
#if DEVELOPMENT
      const bool warp_active = Q2MVWarpTest::g_enable;
      Q2MVWarpTest::OnPresent(game_device_data.mv_warp_test);
#else
      const bool warp_active = false;
#endif
      Q2Jitter::g_requested = Q2SR::g_jitter_wanted;
      Q2MotionVectors::g_requested = sr_active || mb_active || warp_active;
      Q2MotionVectors::g_mask_requested = mb_active;
      Q2EngineCvars::SetActive(sr_active, mb_active);
      Q2Jitter::OnPresent(float(device_data.output_resolution.x), float(device_data.output_resolution.y), render_height);
      Q2MotionVectors::OnPresent(game_device_data.motion_vectors);
      Q2MotionBlur::OnPresent(game_device_data.motion_blur);

      if (game_device_data.hdr10_scene_rtv)
      {
         ComPtr<ID3D11DeviceContext> native_device_context;
         native_device->GetImmediateContext(native_device_context.put());
         const FLOAT black[4] = {0.f, 0.f, 0.f, 0.f};
         native_device_context->ClearRenderTargetView(game_device_data.hdr10_scene_rtv.get(), black);
      }
#if DEVELOPMENT
      LARGE_INTEGER qpc_now = {};
      QueryPerformanceCounter(&qpc_now);
      g_qpc_after_luma_present.store(qpc_now.QuadPart, std::memory_order_relaxed);
#endif
   }

   void LoadConfigs() override
   {
      reshade::api::effect_runtime* runtime = nullptr;
      auto& s = cb_luma_global_settings.GameSettings;

      reshade::get_config_value(runtime, NAME, "LumaBloom", s.LumaBloom);
      reshade::get_config_value(runtime, NAME, "LumaBloomIntensity", s.LumaBloomIntensity);
      reshade::get_config_value(runtime, NAME, "LumaBloomThreshold", s.LumaBloomThreshold);
      reshade::get_config_value(runtime, NAME, "SDRTonemap", s.SDRTonemap);
      reshade::get_config_value(runtime, NAME, "Dithering", s.Dithering);
      reshade::get_config_value(runtime, NAME, "PrismHighlights", s.PrismHighlights);
      reshade::get_config_value(runtime, NAME, "PrismShadows", s.PrismShadows);
      reshade::get_config_value(runtime, NAME, "PrismShadowSoftness", s.PrismShadowSoftness);
      reshade::get_config_value(runtime, NAME, "PrismContrast", s.PrismContrast);
      reshade::get_config_value(runtime, NAME, "PrismSaturation", s.PrismSaturation);
      reshade::get_config_value(runtime, NAME, "PrismHighlightSaturation", s.PrismHighlightSaturation);
      reshade::get_config_value(runtime, NAME, "PrismHighlightDefinition", s.PrismHighlightDefinition);
      reshade::get_config_value(runtime, NAME, "PrismBlowout", s.PrismBlowout);
      reshade::get_config_value(runtime, NAME, "PrismFlare", s.PrismFlare);
      reshade::get_config_value(runtime, NAME, "PrismWhiteClip", s.PrismWhiteClip);
      reshade::get_config_value(runtime, NAME, "PrismGamutGuard", s.PrismGamutGuard);
      reshade::get_config_value(runtime, NAME, "EnthusiastTooltips", g_enthusiast_tooltips);
      reshade::get_config_value(runtime, NAME, "RenderScale", Q2EngineCvars::g_render_scale);
      Q2EngineCvars::SetRenderScale(Q2EngineCvars::g_render_scale);

      reshade::get_config_value(runtime, NAME, "MotionBlur", Q2MotionBlur::g_mode);
      reshade::get_config_value(runtime, NAME, "MotionBlurShutter", Q2MotionBlur::g_shutter);
      reshade::get_config_value(runtime, NAME, "MotionBlurQuality", Q2MotionBlur::g_quality);
      reshade::get_config_value(runtime, NAME, "MotionBlurFrameRateIndependent", Q2MotionBlur::g_frame_rate_independent);
      reshade::get_config_value(runtime, NAME, "MotionBlurObjectStrength", Q2MotionBlur::g_object_strength);
      reshade::get_config_value(runtime, NAME, "MotionBlurCameraStrength", Q2MotionBlur::g_camera_strength);
      reshade::get_config_value(runtime, NAME, "MotionBlurMaxRadius", Q2MotionBlur::g_max_radius);
      reshade::get_config_value(runtime, NAME, "MotionBlurAlgorithm", Q2MotionBlur::g_algorithm);
      Q2MotionBlur::g_algorithm = std::clamp(Q2MotionBlur::g_algorithm, 0, 1);
      Q2MotionBlur::g_object_strength = std::clamp(Q2MotionBlur::g_object_strength, 0.f, 4.f);
      Q2MotionBlur::g_camera_strength = std::clamp(Q2MotionBlur::g_camera_strength, 0.f, 2.f);
      Q2MotionBlur::g_max_radius = std::clamp(Q2MotionBlur::g_max_radius, 2.f, 10.f);
      Q2MotionBlur::g_mode = std::clamp(Q2MotionBlur::g_mode, 0, 2);
      Q2MotionBlur::g_camera_blur = (Q2MotionBlur::g_mode == 2) ? true : (Q2MotionBlur::g_mode == 1 ? false : Q2MotionBlur::kDefaultCameraBlur);
      Q2MotionBlur::g_shutter = std::clamp(Q2MotionBlur::g_shutter, 0.f, 360.f);
      Q2MotionBlur::g_quality = std::clamp(Q2MotionBlur::g_quality, 0, Q2MotionBlur::kQualityCount - 1);
   }

   void DrawImGuiSettings(DeviceData& device_data) override
   {
      reshade::api::effect_runtime* runtime = nullptr;
      auto& settings = cb_luma_global_settings.GameSettings;
      const auto& defaults = default_luma_global_game_settings;
      const bool luma_tonemap = GetShaderDefineCompiledNumericalValue(tonemap_type_hash) >= 1;
      const bool hdr = cb_luma_global_settings.DisplayMode == DisplayModeType::HDR;
      static const char* const needs_hdr = "HDR only. Turn on HDR in Windows and set Display Mode to HDR.";
      static const char* const needs_luma_tonemap = "Requires TONEMAP_TYPE 1 (Luma HDR) in the Advanced settings.";

      bool label_hovered = false;
      float row_label_width = 0.f;
      float row_reset_space = 0.f;
      auto begin_section = [](const char* title, bool enabled, const char* disabled_reason, const char* description, bool first = false)
      {
         if (!first)
            ImGui::Spacing();
         ImGui::SeparatorText(title);
         if (description)
            ImGui::TextDisabled("%s", description);
         ImGui::BeginDisabled(!enabled);
         if (!enabled && disabled_reason)
            ImGui::TextDisabled("  %s", disabled_reason);
      };
      auto begin_rows = [&](const char* id)
      {
         ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoBordersInBody);
         row_label_width = std::clamp(ImGui::GetContentRegionAvail().x * 0.42f, 160.f, 300.f);
         row_reset_space = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x;
         ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed, row_label_width);
         ImGui::TableSetupColumn("Control", ImGuiTableColumnFlags_WidthStretch);
      };
      auto end_rows = []()
      {
         ImGui::EndTable();
      };
      auto row = [&](const char* label, bool indented = false)
      {
         ImGui::TableNextRow();
         ImGui::TableSetColumnIndex(0);
         ImGui::AlignTextToFramePadding();
         if (indented)
            ImGui::Indent();
         ImGui::TextUnformatted(label);
         if (indented)
            ImGui::Unindent();
         label_hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
         ImGui::TableSetColumnIndex(1);
      };
      auto slider_width = [&]()
      {
         ImGui::SetNextItemWidth((std::max)(100.f, ImGui::GetContentRegionAvail().x - row_reset_space));
      };
      auto tooltip = [&](const char* text, const char* enthusiast_text)
      {
         if (label_hovered || ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", g_enthusiast_tooltips ? enthusiast_text : text);
      };
      auto float_setting_changed = [&](float value, const char* name)
      {
         reshade::set_config_value(runtime, NAME, name, value);
         device_data.cb_luma_global_settings_dirty = true;
      };
      auto reset_button = [&](float& value, float default_value, const char* name)
      {
         if (DrawResetButton(value, default_value, name, runtime))
            device_data.cb_luma_global_settings_dirty = true;
      };
      auto prism_slider = [&](const char* label, const char* id, float& value, float default_value, float min_v, float max_v, const char* name, const char* tip, const char* etip)
      {
         row(label);
         slider_width();
         if (ImGui::SliderFloat(id, &value, min_v, max_v, "%.2f"))
            float_setting_changed(value, name);
         tooltip(tip, etip);
         reset_button(value, default_value, name);
      };

      ImGui::TextDisabled("Hover over a setting to see what it does. Changes apply immediately.");

      // Upscaling (Render Scale)
      {
         const bool sr_active = Q2SR::GetActiveInstance(device_data) != nullptr;
         const bool cvars_ok = Q2EngineCvars::IsInstalled();
         const char* const disabled_reason = !cvars_ok
                                                ? "Engine resolution scale hook could not be installed."
                                                : "Enable DLSS or FSR in the Super Resolution settings to use Render Scale.";
         begin_section("Upscaling", sr_active && cvars_ok, disabled_reason, "Controls internal 3D rendering resolution while Super Resolution is active.", true);
         begin_rows("##UpscalingRows");
         row("Render Scale");
         slider_width();
         static int held_render_scale = 0;
         int render_scale_percent = (held_render_scale != 0) ? held_render_scale : int(std::lround(Q2EngineCvars::GetRenderScale() * 100.f));
         ImGui::SliderInt("##RenderScale", &render_scale_percent, int(std::lround(Q2EngineCvars::kMinRenderScale * 100.f)), 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
         held_render_scale = ImGui::IsItemActive() ? render_scale_percent : 0;
         if (ImGui::IsItemDeactivatedAfterEdit())
         {
            const float new_scale = float(render_scale_percent) / 100.f;
            Q2EngineCvars::SetRenderScale(new_scale);
            float_setting_changed(Q2EngineCvars::GetRenderScale(), "RenderScale");
         }
         tooltip("Resolution the 3D scene renders at before DLSS/FSR upscales to output resolution. Applied on release.",
            "Overrides KEX r_resolutionscale=1 and r_resolutionscale_fixedscale_w/h without modifying kexengine.cfg. Game SMAA is disabled automatically while SR is active.");
         if (DrawResetButton<float, false>(Q2EngineCvars::g_render_scale, 1.f, "RenderScale", runtime))
         {
            Q2EngineCvars::SetRenderScale(1.f);
            reshade::set_config_value(runtime, NAME, "RenderScale", 1.f);
         }
         row("Presets", true);
         {
            struct ScalePreset
            {
               const char* label;
               float scale;
            };
            static constexpr ScalePreset presets[] = {
               {"Native", 1.0f},
               {"Quality", 0.67f},
               {"Balanced", 0.58f},
               {"Perf", 0.50f},
               {"Ultra", 0.33f},
            };
            const float cur = Q2EngineCvars::GetRenderScale();
            for (size_t i = 0; i < std::size(presets); ++i)
            {
               if (i > 0) ImGui::SameLine();
               const bool selected = std::abs(cur - presets[i].scale) < 0.015f;
               if (selected) ImGui::BeginDisabled();
               if (ImGui::SmallButton(presets[i].label))
               {
                  Q2EngineCvars::SetRenderScale(presets[i].scale);
                  float_setting_changed(Q2EngineCvars::GetRenderScale(), "RenderScale");
               }
               if (selected) ImGui::EndDisabled();
            }
         }
         end_rows();
         const UINT out_w = UINT(device_data.output_resolution.x);
         const UINT out_h = UINT(device_data.output_resolution.y);
         if (out_w > 0 && out_h > 0)
         {
            const float s = Q2EngineCvars::GetRenderScale();
            const UINT ren_w = (std::clamp)(UINT(std::lrintf(float(out_w) * s)), 1u, out_w);
            const UINT ren_h = (std::clamp)(UINT(std::lrintf(float(out_h) * s)), 1u, out_h);
            ImGui::TextDisabled("  Render: %ux%u -> Output: %ux%u (%.0f%%)", ren_w, ren_h, out_w, out_h, s * 100.f);
         }
         ImGui::EndDisabled();
      }

      // Tone Mapping (Prism)
      begin_section("Tone Mapping", luma_tonemap && hdr, hdr ? needs_luma_tonemap : needs_hdr, "Maps the HDR scene to your display using Prism.");
      if (ImGui::TreeNodeEx("Prism Controls##Prism", ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth))
      {
         begin_rows("##PrismRows");
         prism_slider("Highlights", "##PrismHighlights", settings.PrismHighlights, defaults.PrismHighlights, 0.f, 2.f, "PrismHighlights",
            "Brightness of highlights. 1 is default.", "Prism highlight_intensity.");
         prism_slider("Shadows", "##PrismShadows", settings.PrismShadows, defaults.PrismShadows, 0.f, 2.f, "PrismShadows",
            "Brightness of dark areas. Lower values deepen shadows.", "Prism shadow_brightness (neutral 1, shipped default 0.72).");
         prism_slider("Shadow Softness", "##PrismShadowSoftness", settings.PrismShadowSoftness, defaults.PrismShadowSoftness, 0.f, 2.f, "PrismShadowSoftness",
            "How softly shadows transition into midtones.", "Prism shadow_softness (default 0.56).");
         prism_slider("Contrast", "##PrismContrast", settings.PrismContrast, defaults.PrismContrast, 0.f, 2.f, "PrismContrast",
            "Overall image contrast.", "Prism contrast (neutral 1, shipped default 1.075).");
         prism_slider("Saturation", "##PrismSaturation", settings.PrismSaturation, defaults.PrismSaturation, 0.f, 2.f, "PrismSaturation",
            "Overall color vividness.", "Prism saturation.");
         prism_slider("Highlight Saturation", "##PrismHighlightSaturation", settings.PrismHighlightSaturation, defaults.PrismHighlightSaturation, 0.f, 2.f, "PrismHighlightSaturation",
            "Color vividness in bright highlights.", "Prism highlight_saturation.");
         prism_slider("Highlight Definition", "##PrismHighlightDefinition", settings.PrismHighlightDefinition, defaults.PrismHighlightDefinition, 0.f, 2.f, "PrismHighlightDefinition",
            "Detail retention in bright highlights.", "Prism highlight_definition.");
         prism_slider("Blowout", "##PrismBlowout", settings.PrismBlowout, defaults.PrismBlowout, 0.f, 1.f, "PrismBlowout",
            "How quickly very bright colors desaturate towards white.", "Prism blowout.");
         prism_slider("Flare", "##PrismFlare", settings.PrismFlare, defaults.PrismFlare, 0.f, 1.f, "PrismFlare",
            "Lifts very deep blacks slightly.", "Prism deep_shadow (flare), scaled by 0.1.");
         prism_slider("White Clip", "##PrismWhiteClip", settings.PrismWhiteClip, defaults.PrismWhiteClip, 10.f, 100.f, "PrismWhiteClip",
            "The scene brightness (in paper whites) that reaches the display peak. Lower values make highlights brighter, higher values keep more detail in very bright areas.", "Prism tone_map_white_clip, in paper whites.");
         {
            bool gamut_guard = settings.PrismGamutGuard > 0.5f;
            row("Gamut Guard");
            if (ImGui::Checkbox("##PrismGamutGuard", &gamut_guard))
            {
               settings.PrismGamutGuard = gamut_guard ? 1.f : 0.f;
               float_setting_changed(settings.PrismGamutGuard, "PrismGamutGuard");
            }
            tooltip("Prevents very saturated lights from shifting hue.", "Prism gamut_expansion_guard.");
            reset_button(settings.PrismGamutGuard, defaults.PrismGamutGuard, "PrismGamutGuard");
         }
         end_rows();
         ImGui::TreePop();
      }
      ImGui::EndDisabled();

      // Bloom
      begin_section("Bloom", luma_tonemap, needs_luma_tonemap, "Glow around bright lights.");
      begin_rows("##BloomRows");
      bool luma_bloom = settings.LumaBloom > 0.f;
      row("Luma Bloom");
      if (ImGui::Checkbox("##LumaBloom", &luma_bloom))
      {
         settings.LumaBloom = luma_bloom ? 1.f : 0.f;
         float_setting_changed(settings.LumaBloom, "LumaBloom");
      }
      tooltip("Replaces the game's bloom with a smoother, wider glow around lights. Off uses the game's own (HDR-fixed) bloom.",
         "Replaces the game's bloom with a 6-level Gaussian mip pyramid computed in linear HDR. When off, the game's own bloom runs with upgraded float targets and a soft-knee HDR prefilter.");
      reset_button(settings.LumaBloom, defaults.LumaBloom, "LumaBloom");
      end_rows();
      if (luma_bloom && ImGui::TreeNodeEx("Options##Bloom", ImGuiTreeNodeFlags_SpanAvailWidth))
      {
         begin_rows("##BloomOptionsRows");
         row("Intensity");
         slider_width();
         if (ImGui::SliderFloat("##LumaBloomIntensity", &settings.LumaBloomIntensity, 0.f, 2.f, "%.2f"))
            float_setting_changed(settings.LumaBloomIntensity, "LumaBloomIntensity");
         tooltip("How strong the glow is.", "Multiplier of the bloom added to the scene, in linear.");
         reset_button(settings.LumaBloomIntensity, defaults.LumaBloomIntensity, "LumaBloomIntensity");
         row("Threshold");
         slider_width();
         if (ImGui::SliderFloat("##LumaBloomThreshold", &settings.LumaBloomThreshold, 0.05f, 2.f, "%.2f"))
            float_setting_changed(settings.LumaBloomThreshold, "LumaBloomThreshold");
         tooltip("How bright something has to be before it glows.", "Soft threshold on linear brightness (1 = paper white).");
         reset_button(settings.LumaBloomThreshold, defaults.LumaBloomThreshold, "LumaBloomThreshold");
         end_rows();
         ImGui::TreePop();
      }
      ImGui::EndDisabled();

      // Motion Blur
      begin_section("Motion Blur", true, nullptr, "Blur on moving objects and, optionally, on camera turns.");
      {
         namespace MB = Q2MotionBlur;
         begin_rows("##MotionBlurRows");
         const auto save_mode = [&]()
         { reshade::set_config_value(runtime, NAME, "MotionBlur", MB::g_mode); };
         bool motion_blur = MB::g_mode != 0;
         row("Motion Blur");
         if (ImGui::Checkbox("##MotionBlur", &motion_blur))
         {
            MB::g_mode = motion_blur ? (MB::g_camera_blur ? 2 : 1) : 0;
            save_mode();
         }
         tooltip("Blurs moving enemies, doors, projectiles, and weapons. Off draws every frame sharp.",
            "Compute-shader Jimenez (Call of Duty: Advanced Warfare, 2014) / Kino/Motion reconstruction driven by Quake II's native RT1 motion vectors (upgraded to R32G32_FLOAT). Replaces the game's built-in motion blur.");
         if (DrawResetButton(MB::g_mode, MB::kDefaultMode, "MotionBlur", runtime))
            MB::g_camera_blur = MB::g_mode == 2;
         ImGui::BeginDisabled(MB::g_mode == 0);
         bool camera_blur = MB::g_camera_blur;
         row("Camera Blur", true);
         if (ImGui::Checkbox("##MotionBlurCamera", &camera_blur))
         {
            MB::g_camera_blur = camera_blur;
            if (MB::g_mode != 0)
            {
               MB::g_mode = camera_blur ? 2 : 1;
               save_mode();
            }
         }
         tooltip("Also blurs the whole view when you turn or move.", "Mode 2 of MotionBlur: keeps depth-reprojected camera motion.");
         if (DrawResetButton<bool, false>(MB::g_camera_blur, MB::kDefaultCameraBlur, "MotionBlurCamera", runtime) && MB::g_mode != 0)
         {
            MB::g_mode = MB::g_camera_blur ? 2 : 1;
            save_mode();
         }
         ImGui::EndDisabled();
         end_rows();
         if (ImGui::TreeNodeEx("Options##MotionBlur", ImGuiTreeNodeFlags_SpanAvailWidth))
         {
            begin_rows("##MotionBlurOptionsRows");
            ImGui::BeginDisabled(MB::g_mode == 0);
            bool jimenez = MB::g_algorithm == 0;
            row("Jimenez Filter");
            if (ImGui::Checkbox("##MotionBlurAlgorithm", &jimenez))
            {
               MB::g_algorithm = jimenez ? 0 : 1;
               reshade::set_config_value(runtime, NAME, "MotionBlurAlgorithm", MB::g_algorithm);
            }
            tooltip("On: Call of Duty: Advanced Warfare reconstruction (cleaner edges). Off: Kino/Motion (McGuire).",
               "Switches MB_PASS=4 between MB_RECONSTRUCTION=1 (Jimenez 2014) and 0 (Kino/McGuire).");
            DrawResetButton(MB::g_algorithm, MB::kDefaultAlgorithm, "MotionBlurAlgorithm", runtime);
            row("Frame Rate Independent");
            if (ImGui::Checkbox("##MotionBlurFrameRateIndependent", &MB::g_frame_rate_independent))
               reshade::set_config_value(runtime, NAME, "MotionBlurFrameRateIndependent", MB::g_frame_rate_independent);
            tooltip("Keeps blur consistent at any frame rate, as if running at 60 fps.",
               "Scales velocity by (1/60s) / smoothed_frame_time, clamped to [0.25x, 4x].");
            DrawResetButton(MB::g_frame_rate_independent, MB::kDefaultFrameRateIndependent, "MotionBlurFrameRateIndependent", runtime);
            row("Shutter Angle");
            slider_width();
            if (ImGui::SliderFloat("##MotionBlurShutter", &MB::g_shutter, 0.f, 360.f, "%.0f deg"))
               reshade::set_config_value(runtime, NAME, "MotionBlurShutter", MB::g_shutter);
            tooltip("How long the virtual shutter stays open. 180 deg is cinematic.", "Velocity scale = angle / 360.");
            DrawResetButton(MB::g_shutter, MB::kDefaultShutter, "MotionBlurShutter", runtime);
            row("Object Strength");
            slider_width();
            if (ImGui::SliderFloat("##MotionBlurObjectStrength", &MB::g_object_strength, 0.f, 4.f, "%.2fx"))
               reshade::set_config_value(runtime, NAME, "MotionBlurObjectStrength", MB::g_object_strength);
            tooltip("How strongly moving objects are blurred.", "Multiplier of (MV - CameraMotion).");
            DrawResetButton(MB::g_object_strength, MB::kDefaultObjectStrength, "MotionBlurObjectStrength", runtime);
            if (MB::g_mode == 2)
            {
               row("Camera Strength");
               slider_width();
               if (ImGui::SliderFloat("##MotionBlurCameraStrength", &MB::g_camera_strength, 0.f, 2.f, "%.2fx"))
                  reshade::set_config_value(runtime, NAME, "MotionBlurCameraStrength", MB::g_camera_strength);
               tooltip("How strongly camera turns are blurred.", "Multiplier of depth-reprojected CameraMotion.");
               DrawResetButton(MB::g_camera_strength, MB::kDefaultCameraStrength, "MotionBlurCameraStrength", runtime);
            }
            row("Max Blur Length");
            slider_width();
            if (ImGui::SliderFloat("##MotionBlurMaxRadius", &MB::g_max_radius, 2.f, 10.f, "%.1f%%"))
               reshade::set_config_value(runtime, NAME, "MotionBlurMaxRadius", MB::g_max_radius);
            tooltip("Longest blur streak as a percentage of screen height.", "Also sizes TileMax tiles.");
            DrawResetButton(MB::g_max_radius, MB::kDefaultMaxRadius, "MotionBlurMaxRadius", runtime);
            static const char* const quality_names[] = {"Low", "Medium", "High", "Ultra"};
            MB::g_quality = std::clamp(MB::g_quality, 0, MB::kQualityCount - 1);
            row("Quality");
            slider_width();
            if (ImGui::SliderInt("##MotionBlurQuality", &MB::g_quality, 0, MB::kQualityCount - 1, quality_names[MB::g_quality], ImGuiSliderFlags_NoInput))
               reshade::set_config_value(runtime, NAME, "MotionBlurQuality", MB::g_quality);
            tooltip("Sample count for smoother streaks.", "8 / 16 / 24 / 32 samples.");
            DrawResetButton(MB::g_quality, MB::kDefaultQuality, "MotionBlurQuality", runtime);
            ImGui::EndDisabled();
            end_rows();
            ImGui::TreePop();
         }
      }
      ImGui::EndDisabled();

      // Output
      begin_section("Output", luma_tonemap, needs_luma_tonemap, "Display output options.");
      begin_rows("##OutputRows");
      {
         ImGui::BeginDisabled(hdr);
         bool sdr_tm = settings.SDRTonemap > 0.f;
         row("SDR Tonemap");
         if (ImGui::Checkbox("##SDRTonemap", &sdr_tm))
         {
            settings.SDRTonemap = sdr_tm ? 1.f : 0.f;
            float_setting_changed(settings.SDRTonemap, "SDRTonemap");
         }
         tooltip("SDR only. Smoothly rolls off bright highlights instead of hard-clipping them.", "SDR only: C-infinity rolloff starting at 0.8 linear to 1.0 peak.");
         reset_button(settings.SDRTonemap, defaults.SDRTonemap, "SDRTonemap");
         bool dithering = settings.Dithering > 0.f;
         row("Dithering");
         if (ImGui::Checkbox("##Dithering", &dithering))
         {
            settings.Dithering = dithering ? 1.f : 0.f;
            float_setting_changed(settings.Dithering, "Dithering");
         }
         tooltip("SDR only. Reduces banding in gradients. HDR10 output is always dithered.", "SDR only: 8-bit output dithering.");
         reset_button(settings.Dithering, defaults.Dithering, "Dithering");
         ImGui::EndDisabled();
      }
      end_rows();
      ImGui::EndDisabled();

      // Interface
      begin_section("Interface", true, nullptr, nullptr);
      begin_rows("##InterfaceRows");
      row("Enthusiast Tooltips");
      if (ImGui::Checkbox("##EnthusiastTooltips", &g_enthusiast_tooltips))
         reshade::set_config_value(runtime, NAME, "EnthusiastTooltips", g_enthusiast_tooltips);
      tooltip("Shows technical details in setting tooltips.", "Shows technical implementation details in tooltips.");
      DrawResetButton(g_enthusiast_tooltips, false, "EnthusiastTooltips", runtime);
      end_rows();
      ImGui::EndDisabled();
   }

#if DEVELOPMENT
   void DrawImGuiDevSettings(DeviceData& device_data) override
   {
      ImGui::Text("Output HDR10 Active: %s", GetGameDeviceData(device_data).output_hdr10_active ? "YES (R10G10B10A2_UNORM)" : "NO (scRGB/SDR)");
      auto& flags = cb_luma_global_settings.GameSettings.DevBypassFlags;
      auto flag_cb = [&](const char* label, uint32_t bit)
      {
         bool on = (flags & bit) != 0;
         if (ImGui::Checkbox(label, &on))
         {
            flags = on ? (flags | bit) : (flags & ~bit);
            device_data.cb_luma_global_settings_dirty = true;
         }
      };
      flag_cb("Debug: Show Prism Input", dev_debug_prism_input);
      flag_cb("Bypass: SMAA HDR Compression", dev_bypass_smaa_hdr);
      flag_cb("Bypass: HDR10 Dithering", dev_bypass_hdr10_dithering);
      ImGui::Separator();
      if (ImGui::SliderInt("Max Frame Latency", &g_max_frame_latency, 1, 3))
      {
         ComPtr<IDXGIDevice1> dxgi_device1;
         if (device_data.native_device && SUCCEEDED(device_data.native_device->QueryInterface(IID_PPV_ARGS(dxgi_device1.put()))))
            dxgi_device1->SetMaximumFrameLatency(UINT(g_max_frame_latency));
      }
      ImGui::Checkbox("Allow Tearing on Present(0)", &g_allow_tearing_on_sync0);
      ImGui::Checkbox("Nullify Game SMAA (cvar)", &Q2EngineCvars::g_nullify_game_smaa);
      ImGui::Checkbox("Nullify Game Motion Blur (cvar)", &Q2EngineCvars::g_nullify_game_mb);
      ImGui::Checkbox("Profile GPU Timers", &Q2SR::g_profile_gpu);
      ImGui::Text("Cvars installed=%d int=%u float=%u bool=%u scale=%.2f", Q2EngineCvars::IsInstalled() ? 1 : 0, Q2EngineCvars::g_int_overrides, Q2EngineCvars::g_float_overrides, Q2EngineCvars::g_bool_overrides, Q2EngineCvars::GetRenderScale());
      ImGui::Text("Perf frame=%uus app=%uus pres=%uus dxgi=%uus sync=%u flags=0x%X n=%u", g_perf_frame_us, g_perf_app_us, g_perf_present_us, g_perf_dxgi_us, g_perf_sync, g_perf_flags, g_perf_presents);
      ImGui::Checkbox("Motion Blur Debug", &Q2MotionBlur::g_debug);
      ImGui::Checkbox("MV Jitter (force on)", &Q2Jitter::g_toggle);
      ImGui::Checkbox("MV Warp Test", &Q2MVWarpTest::g_enable);
      ImGui::Checkbox("SR Jitter Flip X", &Q2SR::g_flip_jitter_x);
      ImGui::Checkbox("SR Jitter Flip Y", &Q2SR::g_flip_jitter_y);
      ImGui::Checkbox("SR MV Flip X", &Q2SR::g_flip_mv_x);
      ImGui::Checkbox("SR MV Flip Y", &Q2SR::g_flip_mv_y);
      ImGui::Checkbox("SR Auto Exposure", &Q2SR::g_auto_exposure);
      ImGui::Text("SR draws=%u resets=%u cfg=%u failures=%u cpu=%uus (post=%uus) gpu=%uus", Q2SR::g_draws, Q2SR::g_resets, Q2SR::g_config_updates, Q2SR::g_failures, Q2SR::g_cpu_us, Q2SR::g_post_cpu_us, Q2SR::g_gpu_us);
      ImGui::Text("Jitter patched=%u ortho=%u size=%u idx=%u/%u", Q2Jitter::g_patched_writes_last_frame, Q2Jitter::g_skipped_ortho_last_frame, Q2Jitter::g_skipped_size_last_frame, Q2Jitter::g_index_last_frame, Q2Jitter::GetJitterPhases());
      ImGui::Text("MV prep=%u rt1_upg=%u depth_snap=%u cam_ok=%u cut=%u cb=%u", Q2MotionVectors::g_prep_runs_last_frame, Q2MotionVectors::g_rt1_upgrades_last_frame, Q2MotionVectors::g_depth_snapshots_last_frame, Q2CameraHistory::g_camera_valid_last_frame, Q2CameraHistory::g_camera_cut_last_frame, Q2CameraHistory::g_cb_shadows_last_frame);
      ImGui::Text("MB runs=%u fps_factor=%.2fx gpu=%uus (p0=%u p1=%u p2=%u p3=%u p4=%u cp=%u)", Q2MotionBlur::g_runs_last_frame, float(Q2MotionBlur::g_fps_factor_x100) / 100.f, Q2MotionBlur::g_us_total, Q2MotionBlur::g_us_p0, Q2MotionBlur::g_us_p1, Q2MotionBlur::g_us_p2, Q2MotionBlur::g_us_p3, Q2MotionBlur::g_us_p4, Q2MotionBlur::g_us_copy);
   }
#endif

   void PrintImGuiAbout() override
   {
      ImGui::TextWrapped("Luma for Quake II Enhanced, made by Ostad. Free and open source; consider supporting.");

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
         static const std::string discord_link = std::string("https://discord.gg/J9fM") + std::string("3EVuEZ");
         ShellExecuteA(nullptr, "open", discord_link.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      }
      ImGui::PopStyleColor(4);

      ImGui::NewLine();
      ImGui::TextUnformatted("Credits:");
      ImGui::TextWrapped("Luma framework: Pumbo (Filoppi)");
      ImGui::TextWrapped("ReShade: crosire");
      ImGui::TextWrapped("Prism tone mapper: OopyDoopy (MIT)");
      ImGui::TextWrapped("Motion blur: Jorge Jimenez (Call of Duty: Advanced Warfare, SIGGRAPH 2014), Kino/Motion by Keijiro Takahashi (MIT), McGuire et al. 2012, Wicked Engine reference (MIT)");
      ImGui::TextWrapped("NVIDIA DLSS and AMD FSR 3");
   }
};

// Keep KEX in flip-model borderless presentation without triggering Core's CenterWindowAndRemoveBorders()
// inside OnSetFullscreenState (which causes SDL window-event spin loops on every tick).
static bool OnQuake2CreateSwapchain(reshade::api::device_api api, reshade::api::swapchain_desc& desc, void* hwnd)
{
   if (api != reshade::api::device_api::d3d11)
      return false;

   // Tiny secondary overlay swapchains (e.g. GOG Galaxy Overlay's 0x0 R8G8B8A8_UNORM_SRGB swapchain)
   // set Core's thread-local last_swapchain_linear_space=true, triggering a false-positive POST_PROCESS_SPACE_TYPE assert in OnInitSwapchain.
   if (desc.back_buffer.texture.width < 256 || desc.back_buffer.texture.height < 256)
   {
      last_swapchain_linear_space = false;
      return false;
   }

   if (HMODULE sdl2 = GetModuleHandleA("SDL2.dll"))
   {
      using SDL_SetHint_fn = int(__cdecl*)(const char*, const char*);
      if (auto set_hint = reinterpret_cast<SDL_SetHint_fn>(GetProcAddress(sdl2, "SDL_SetHint")))
         set_hint("SDL_ALLOW_TOPMOST", "0");
   }
   if (hwnd)
   {
      HWND window = static_cast<HWND>(hwnd);
      if ((GetWindowLongPtr(window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0)
         SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
   }

   bool changed = false;
   if (desc.fullscreen_state)
   {
      desc.fullscreen_state = false;
      changed = true;
   }
   if ((desc.present_flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH) != 0)
   {
      desc.present_flags &= ~DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
      changed = true;
   }
   return changed;
}

// ReShade's DXGISwapChain proxy GUID (dxgi_swapchain.hpp); stored on the native IDXGISwapChain via SetPrivateData.
static constexpr GUID kReShadeDXGISwapChainGuid = {0x1F445F9F, 0x9887, 0x4C4C, {0x90, 0x55, 0x4E, 0x3B, 0xAD, 0xAF, 0xCC, 0xA8}};
using PFN_Present = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using PFN_SetFullscreenState = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, BOOL, IDXGIOutput*);
static std::mutex g_fs_hook_mutex;
static PFN_Present* g_present_vtable_slot = nullptr;
static std::atomic<PFN_Present> g_orig_reshade_present = nullptr;
static PFN_SetFullscreenState* g_fs_vtable_slot = nullptr;
static std::atomic<PFN_SetFullscreenState> g_orig_reshade_set_fullscreen_state = nullptr;
static std::atomic<IDXGISwapChain*> g_last_fs_swapchain = nullptr;
static std::atomic<int> g_last_fs_state = -1;

static HRESULT STDMETHODCALLTYPE HookedReShadePresent(IDXGISwapChain* self, UINT sync_interval, UINT flags)
{
   // Inject ALLOW_TEARING on Present(0, 0) for FLIP_DISCARD when VSync is off.
   const bool is_main = (self == g_main_proxy_swapchain.load(std::memory_order_relaxed));
   if (is_main && g_allow_tearing_on_sync0 && g_swapchain_allow_tearing.load(std::memory_order_relaxed) &&
       sync_interval == 0 && (flags & (DXGI_PRESENT_ALLOW_TEARING | DXGI_PRESENT_TEST)) == 0)
   {
      flags |= DXGI_PRESENT_ALLOW_TEARING;
   }

#if DEVELOPMENT
   LARGE_INTEGER t0 = {}, t1 = {};
   static LARGE_INTEGER s_freq = {};
   static int64_t s_prev_t0 = 0;
   static int64_t s_prev_t1 = 0;
   if (is_main)
   {
      if (s_freq.QuadPart == 0)
         QueryPerformanceFrequency(&s_freq);
      QueryPerformanceCounter(&t0);
      g_perf_sync = sync_interval;
      g_perf_flags = flags;
      g_perf_presents++;
   }
#endif

   const PFN_Present orig = g_orig_reshade_present.load(std::memory_order_acquire);
   const HRESULT hr = orig ? orig(self, sync_interval, flags) : S_OK;

#if DEVELOPMENT
   if (is_main && s_freq.QuadPart > 0)
   {
      QueryPerformanceCounter(&t1);
      const double scale = 1e6 / double(s_freq.QuadPart);
      if (s_prev_t0 != 0)
         g_perf_frame_us = uint32_t(double(t0.QuadPart - s_prev_t0) * scale + 0.5);
      if (s_prev_t1 != 0 && t0.QuadPart >= s_prev_t1)
         g_perf_app_us = uint32_t(double(t0.QuadPart - s_prev_t1) * scale + 0.5);
      g_perf_present_us = uint32_t(double(t1.QuadPart - t0.QuadPart) * scale + 0.5);
      const int64_t t_after_luma = g_qpc_after_luma_present.load(std::memory_order_relaxed);
      if (t_after_luma >= t0.QuadPart && t1.QuadPart >= t_after_luma)
         g_perf_dxgi_us = uint32_t(double(t1.QuadPart - t_after_luma) * scale + 0.5);
      s_prev_t0 = t0.QuadPart;
      s_prev_t1 = t1.QuadPart;
   }
#endif
   return hr;
}

static HRESULT STDMETHODCALLTYPE HookedReShadeSetFullscreenState(IDXGISwapChain* self, BOOL fullscreen, IDXGIOutput* target)
{
   // Dedup KEX's redundant per-frame SetFullscreenState retries.
   const int state = fullscreen ? 1 : 0;
   if (self == g_last_fs_swapchain.load(std::memory_order_relaxed) &&
       state == g_last_fs_state.load(std::memory_order_relaxed))
      return S_OK;
   g_last_fs_swapchain.store(self, std::memory_order_relaxed);
   g_last_fs_state.store(state, std::memory_order_relaxed);
   const PFN_SetFullscreenState orig = g_orig_reshade_set_fullscreen_state.load(std::memory_order_acquire);
   return orig ? orig(self, fullscreen, target) : S_OK;
}

void Quake2InstallSetFullscreenStateDedupHook(reshade::api::swapchain* swapchain)
{
   if (!swapchain || swapchain->get_device()->get_api() != reshade::api::device_api::d3d11)
      return;
   g_last_fs_swapchain.store(nullptr, std::memory_order_relaxed);
   g_last_fs_state.store(-1, std::memory_order_relaxed);

   auto* native_sc = reinterpret_cast<IDXGISwapChain*>(swapchain->get_native());
   if (!native_sc)
      return;
   IDXGISwapChain* proxy_sc = nullptr;
   UINT size = sizeof(proxy_sc);
   if (FAILED(native_sc->GetPrivateData(kReShadeDXGISwapChainGuid, &size, &proxy_sc)) || !proxy_sc || size != sizeof(proxy_sc))
      return;
   g_main_proxy_swapchain.store(proxy_sc, std::memory_order_relaxed);

   const std::lock_guard lock(g_fs_hook_mutex);
   auto** vtable = *reinterpret_cast<void***>(proxy_sc);
   auto* present_slot = reinterpret_cast<PFN_Present*>(&vtable[8]);
   if (*present_slot != &HookedReShadePresent)
   {
      DWORD old_protect = 0;
      if (VirtualProtect(present_slot, sizeof(*present_slot), PAGE_READWRITE, &old_protect))
      {
         g_orig_reshade_present.store(*present_slot, std::memory_order_release);
         g_present_vtable_slot = present_slot;
         InterlockedExchangePointer(reinterpret_cast<PVOID*>(present_slot), reinterpret_cast<PVOID>(&HookedReShadePresent));
         VirtualProtect(present_slot, sizeof(*present_slot), old_protect, &old_protect);
      }
   }
   auto* fs_slot = reinterpret_cast<PFN_SetFullscreenState*>(&vtable[10]);
   if (*fs_slot != &HookedReShadeSetFullscreenState)
   {
      DWORD old_protect = 0;
      if (VirtualProtect(fs_slot, sizeof(*fs_slot), PAGE_READWRITE, &old_protect))
      {
         g_orig_reshade_set_fullscreen_state.store(*fs_slot, std::memory_order_release);
         g_fs_vtable_slot = fs_slot;
         InterlockedExchangePointer(reinterpret_cast<PVOID*>(fs_slot), reinterpret_cast<PVOID>(&HookedReShadeSetFullscreenState));
         VirtualProtect(fs_slot, sizeof(*fs_slot), old_protect, &old_protect);
      }
   }
}

static void RemoveSetFullscreenStateDedupHook()
{
   const std::lock_guard lock(g_fs_hook_mutex);
   const PFN_Present orig_present = g_orig_reshade_present.load(std::memory_order_relaxed);
   if (g_present_vtable_slot && orig_present && *g_present_vtable_slot == &HookedReShadePresent)
   {
      DWORD old_protect = 0;
      if (VirtualProtect(g_present_vtable_slot, sizeof(*g_present_vtable_slot), PAGE_READWRITE, &old_protect))
      {
         InterlockedExchangePointer(reinterpret_cast<PVOID*>(g_present_vtable_slot), reinterpret_cast<PVOID>(orig_present));
         VirtualProtect(g_present_vtable_slot, sizeof(*g_present_vtable_slot), old_protect, &old_protect);
      }
   }
   const PFN_SetFullscreenState orig_fs = g_orig_reshade_set_fullscreen_state.load(std::memory_order_relaxed);
   if (g_fs_vtable_slot && orig_fs && *g_fs_vtable_slot == &HookedReShadeSetFullscreenState)
   {
      DWORD old_protect = 0;
      if (VirtualProtect(g_fs_vtable_slot, sizeof(*g_fs_vtable_slot), PAGE_READWRITE, &old_protect))
      {
         InterlockedExchangePointer(reinterpret_cast<PVOID*>(g_fs_vtable_slot), reinterpret_cast<PVOID>(orig_fs));
         VirtualProtect(g_fs_vtable_slot, sizeof(*g_fs_vtable_slot), old_protect, &old_protect);
      }
   }
   g_present_vtable_slot = nullptr;
   g_orig_reshade_present.store(nullptr, std::memory_order_release);
   g_fs_vtable_slot = nullptr;
   g_orig_reshade_set_fullscreen_state.store(nullptr, std::memory_order_release);
   g_main_proxy_swapchain.store(nullptr, std::memory_order_relaxed);
   g_swapchain_allow_tearing.store(false, std::memory_order_relaxed);
   g_last_fs_swapchain.store(nullptr, std::memory_order_relaxed);
   g_last_fs_state.store(-1, std::memory_order_relaxed);
}

static void OnQuake2BindRenderTargetsAndDepthStencil(reshade::api::command_list* cmd_list, uint32_t count, const reshade::api::resource_view* rtvs, reshade::api::resource_view dsv)
{
   if (!cmd_list || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11)
      return;
   CommandListData* const cmd_list_data = cmd_list->get_private_data<CommandListData>();
   if (!cmd_list_data || !cmd_list_data->is_primary)
      return;
   DeviceData* const device_data = cmd_list->get_device()->get_private_data<DeviceData>();
   if (!device_data || !device_data->game)
      return;
   auto& game_data = *static_cast<Quake2GameDeviceData*>(device_data->game);
   game_data.has_bound_rt_tracking = true;
   game_data.bound_rtv0_handle = (count >= 1 && rtvs) ? rtvs[0].handle : 0;
   game_data.bound_rtv1_handle = (count >= 2 && rtvs) ? rtvs[1].handle : 0;
   game_data.bound_dsv_handle = dsv.handle;

   if (game_data.bound_rtv0_handle != 0)
   {
      const reshade::api::resource res0 = cmd_list->get_device()->get_resource_from_view(rtvs[0]);
      const std::shared_lock lock(device_data->mutex);
      game_data.bound_rtv0_is_swapchain = (res0.handle != 0) && device_data->back_buffers.contains(res0.handle);
   }
   else
   {
      game_data.bound_rtv0_is_swapchain = false;
   }

   if (game_data.bound_rtv0_handle != 0 && game_data.bound_rtv1_handle != 0 && game_data.bound_dsv_handle != 0)
   {
      if (game_data.bound_rtv0_handle == game_data.cached_mrt_rtv0 &&
          game_data.bound_rtv1_handle == game_data.cached_mrt_rtv1 &&
          game_data.bound_dsv_handle == game_data.cached_mrt_dsv)
      {
         game_data.bound_is_mrt_geom = game_data.cached_mrt_result;
      }
      else
      {
         ComPtr<ID3D11Resource> res0, res1;
         D3D11_TEXTURE2D_DESC desc0 = {}, desc1 = {};
         bool is_mrt = false;
         if (GetView2DTexture(reinterpret_cast<ID3D11RenderTargetView*>(uintptr_t(game_data.bound_rtv0_handle)), res0, desc0) &&
             GetView2DTexture(reinterpret_cast<ID3D11RenderTargetView*>(uintptr_t(game_data.bound_rtv1_handle)), res1, desc1))
         {
            is_mrt = (desc0.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) &&
                     (desc1.Format == DXGI_FORMAT_R32G32_FLOAT || desc1.Format == DXGI_FORMAT_R16G16_FLOAT) &&
                     desc0.Width >= 256 && desc0.Height >= 256;
         }
         game_data.cached_mrt_rtv0 = game_data.bound_rtv0_handle;
         game_data.cached_mrt_rtv1 = game_data.bound_rtv1_handle;
         game_data.cached_mrt_dsv = game_data.bound_dsv_handle;
         game_data.cached_mrt_result = is_mrt;
         game_data.bound_is_mrt_geom = is_mrt;
      }
   }
   else
   {
      game_data.bound_is_mrt_geom = false;
   }
}

static void OnQuake2BindViewports(reshade::api::command_list* cmd_list, uint32_t first, uint32_t count, const reshade::api::viewport* viewports)
{
   if (!cmd_list || first != 0 || count < 1 || !viewports || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11)
      return;
   CommandListData* const cmd_list_data = cmd_list->get_private_data<CommandListData>();
   if (!cmd_list_data || !cmd_list_data->is_primary)
      return;
   DeviceData* const device_data = cmd_list->get_device()->get_private_data<DeviceData>();
   if (!device_data || !device_data->game)
      return;
   auto& game_data = *static_cast<Quake2GameDeviceData*>(device_data->game);
   auto& mv = game_data.motion_vectors;
   mv.bound_vp_max_depth = viewports[0].max_depth;
   mv.has_bound_vp = true;
   const float out_w = float(device_data->output_resolution.x);
   const float out_h = float(device_data->output_resolution.y);
   game_data.bound_vp_is_full_res = (out_w > 0.f && out_h > 0.f &&
                                     viewports[0].x == 0.f && viewports[0].y == 0.f &&
                                     viewports[0].width >= out_w - 1.f && viewports[0].height >= out_h - 1.f);
}

static void OnQuake2BindScissorRects(reshade::api::command_list* cmd_list, uint32_t first, uint32_t count, const reshade::api::rect* rects)
{
   if (!cmd_list || first != 0 || count < 1 || !rects || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11)
      return;
   CommandListData* const cmd_list_data = cmd_list->get_private_data<CommandListData>();
   if (!cmd_list_data || !cmd_list_data->is_primary)
      return;
   DeviceData* const device_data = cmd_list->get_device()->get_private_data<DeviceData>();
   if (!device_data || !device_data->game)
      return;
   auto& game_data = *static_cast<Quake2GameDeviceData*>(device_data->game);
   game_data.bound_scissor = {rects[0].left, rects[0].top, rects[0].right, rects[0].bottom};
   game_data.has_bound_scissor = true;
   game_data.ui_scissor_expanded = false;
}

static void OnQuake2DestroyResourceView(reshade::api::device* device, reshade::api::resource_view view)
{
   if (!device || device->get_api() != reshade::api::device_api::d3d11 || view.handle == 0)
      return;
   DeviceData* const device_data = device->get_private_data<DeviceData>();
   if (!device_data || !device_data->game)
      return;
   auto& gd = *static_cast<Quake2GameDeviceData*>(device_data->game);
   if (gd.cached_mrt_rtv0 == view.handle || gd.cached_mrt_rtv1 == view.handle || gd.cached_mrt_dsv == view.handle)
   {
      gd.cached_mrt_rtv0 = gd.cached_mrt_rtv1 = gd.cached_mrt_dsv = 0;
      gd.cached_mrt_result = false;
   }
   if (gd.bound_rtv0_handle == view.handle || gd.bound_rtv1_handle == view.handle || gd.bound_dsv_handle == view.handle)
   {
      gd.has_bound_rt_tracking = false;
      gd.bound_is_mrt_geom = false;
      gd.bound_rtv0_is_swapchain = false;
      gd.bound_rtv0_handle = gd.bound_rtv1_handle = gd.bound_dsv_handle = 0;
   }
}

static bool OnQuake2ClearDepthStencilView(reshade::api::command_list* cmd_list, reshade::api::resource_view dsv, const float* depth, const uint8_t* /*stencil*/, uint32_t /*rect_count*/, const reshade::api::rect* /*rects*/)
{
   if (!cmd_list || !depth || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11)
      return false;
   DeviceData* const device_data = cmd_list->get_device()->get_private_data<DeviceData>();
   if (!device_data || !device_data->game)
      return false;
   auto& gd = *static_cast<Quake2GameDeviceData*>(device_data->game);
   Q2MotionVectors::OnClearDepthStencilView(cmd_list, dsv, depth, gd.motion_vectors);
   return false;
}

static bool OnQuake2SetFullscreenState(reshade::api::swapchain* swapchain, bool fullscreen, void* hmonitor)
{
   if (swapchain->get_device()->get_api() != reshade::api::device_api::d3d11)
      return false;

   // Block DXGI FSE transitions and return S_OK to KEX without modifying window styles.
   return true;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
   if (ul_reason_for_call == DLL_PROCESS_ATTACH)
   {
      const char* project_name = PROJECT_NAME;
      const char* cleared_project_name = (project_name[0] == '_') ? (project_name + 1) : project_name;

      uint32_t mod_version = 1;
      Globals::SetGlobals(cleared_project_name, "Quake II Enhanced Luma mod", "", mod_version);

      swapchain_format_upgrade_type = TextureFormatUpgradesType::AllowedEnabled;
      swapchain_upgrade_type = SwapchainUpgradeType::scRGB; // Updated in OnInitDevice() to HDR10 when Windows HDR is on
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
      // Allow square 1:1 bloom render targets (1024/512/256) filtered further in FilterUpgradeResource().
      texture_format_upgrades_2d_custom_aspect_ratios.emplace(1.0f);
      texture_format_upgrades_2d_size_filters = 0 |
                                                (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainResolution |
                                                (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainAspectRatio |
                                                (uint32_t)TextureFormatUpgrades2DSizeFilters::CustomAspectRatio |
                                                (uint32_t)TextureFormatUpgrades2DSizeFilters::No1Px;

      enable_samplers_upgrade = false;
      // Disable Core's SetFullscreenState handler so it never calls CenterWindowAndRemoveBorders() on every tick.
      // Mod-local callbacks registered below block DXGI FSE cleanly without touching window styles.
      prevent_fullscreen_state = false;

#if DEVELOPMENT
      forced_shader_names.emplace(shader_hash::default_blit, "Default Blit (Composite / Final)");
      forced_shader_names.emplace(shader_hash::crt_lottes, "Quake CRT-Lottes (Final)");
      forced_shader_names.emplace(shader_hash::dof_bokeh_blur, "DOF Bokeh Initial Blur");
      forced_shader_names.emplace(shader_hash::bloom_prefilter, "Bloom Prefilter");
      forced_shader_names.emplace(shader_hash::bloom_blur, "Bloom Gaussian Blur");
      forced_shader_names.emplace(shader_hash::smaa_edge, "SMAA Edge Detection");
      forced_shader_names.emplace(shader_hash::smaa_weights, "SMAA Blend Weights");
      forced_shader_names.emplace(shader_hash::smaa_blend, "SMAA Neighborhood Blending");
      forced_shader_names.emplace(shader_hash::motion_blur_pack, "Motion Blur Velocity Pack");
      forced_shader_names.emplace(shader_hash::motion_blur_tile_gen, "Motion Blur Tile Gen");
      forced_shader_names.emplace(shader_hash::motion_blur_neighborhood, "Motion Blur Tile Neighborhood");
      forced_shader_names.emplace(shader_hash::motion_blur_apply, "Motion Blur Apply");
      forced_shader_names.emplace(shader_hash::light_buffer, "Quake Clustered LightBuffer");
      forced_shader_names.emplace(shader_hash::fog_pass, "Quake Fog Pass");
      forced_shader_names.emplace(shader_hash::brush_model, "Quake Brush Model");
      forced_shader_names.emplace(shader_hash::brush_model_glow, "Quake Brush Model (Glow)");
      forced_shader_names.emplace(shader_hash::md5_model, "Quake MD5 Model");
      forced_shader_names.emplace(shader_hash::sky_layer, "Quake Sky Cubemap");
#endif

      game = new Quake2Game();

      CoreMain(hModule, ul_reason_for_call, lpReserved);
      reshade::register_event<reshade::addon_event::create_swapchain>(OnQuake2CreateSwapchain);
      reshade::register_event<reshade::addon_event::set_fullscreen_state>(OnQuake2SetFullscreenState);
      reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnQuake2BindRenderTargetsAndDepthStencil);
      reshade::register_event<reshade::addon_event::bind_viewports>(OnQuake2BindViewports);
      reshade::register_event<reshade::addon_event::bind_scissor_rects>(OnQuake2BindScissorRects);
      reshade::register_event<reshade::addon_event::destroy_resource_view>(OnQuake2DestroyResourceView);
      reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(OnQuake2ClearDepthStencilView);
      Q2CameraHistory::RegisterEvents();
      Q2MotionVectors::RegisterEvents();
      return TRUE;
   }

   if (ul_reason_for_call == DLL_PROCESS_DETACH)
   {
      if (lpReserved == nullptr)
         Q2EngineCvars::Uninstall();
      RemoveSetFullscreenStateDedupHook();
      Q2MotionVectors::UnregisterEvents();
      Q2CameraHistory::UnregisterEvents();
      reshade::unregister_event<reshade::addon_event::clear_depth_stencil_view>(OnQuake2ClearDepthStencilView);
      reshade::unregister_event<reshade::addon_event::destroy_resource_view>(OnQuake2DestroyResourceView);
      reshade::unregister_event<reshade::addon_event::bind_scissor_rects>(OnQuake2BindScissorRects);
      reshade::unregister_event<reshade::addon_event::bind_viewports>(OnQuake2BindViewports);
      reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnQuake2BindRenderTargetsAndDepthStencil);
      reshade::unregister_event<reshade::addon_event::create_swapchain>(OnQuake2CreateSwapchain);
      reshade::unregister_event<reshade::addon_event::set_fullscreen_state>(OnQuake2SetFullscreenState);
      CoreMain(hModule, ul_reason_for_call, lpReserved);
      return TRUE;
   }

   CoreMain(hModule, ul_reason_for_call, lpReserved);

   return TRUE;
}
