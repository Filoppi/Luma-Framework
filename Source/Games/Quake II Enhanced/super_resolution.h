#pragma once

// Super Resolution (DLSS / FSR 3) integration via Core's SR::SuperResolutionImpl.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

#include "camera_history.h"
#include "jitter.h"
#include "motion_vectors.h"

namespace Q2SR
{
   inline bool g_flip_jitter_x = false;
   inline bool g_flip_jitter_y = false;
   inline bool g_flip_mv_x = false;
   inline bool g_flip_mv_y = false;
   inline bool g_auto_exposure = false;

   // MCP counters
   inline uint32_t g_draws = 0;
   inline uint32_t g_resets = 0;
   inline uint32_t g_failures = 0;
   inline uint32_t g_config_updates = 0;
#if DEVELOPMENT
   inline bool g_profile_gpu = false; // Opt-in GPU timestamp queries (off by default to avoid GPU pipeline syncs around DLSS/MB)
   inline uint32_t g_cpu_us = 0;
   inline uint32_t g_gpu_us = 0;
   inline uint32_t g_post_cpu_us = 0;
#endif

   inline std::atomic<bool> g_ran_this_frame = false;
   inline bool g_ran_last_frame = false;
   inline uint32_t g_failed_frames = 0;
   inline bool g_jitter_wanted = false;
   inline constexpr uint32_t kMaxFailedFrames = 8;
   inline constexpr uint32_t kNativeReturnMinFrames = 180;
   inline constexpr uint64_t kNativeReturnMinMs = 5000;
   inline float g_last_input_scale_x = 1.f;
   inline float g_last_input_scale_y = 1.f;

   struct State
   {
      ComPtr<ID3D11Texture2D> output;
      ComPtr<ID3D11ShaderResourceView> output_srv;
      bool copy_pending = false;
      UINT width = 0, height = 0;
      UINT last_render_width = 0, last_render_height = 0;
      uint64_t last_draw_frame = UINT64_MAX;
      UINT last_width = 0, last_height = 0;
      bool dynamic_res_active = false;
      UINT config_render_width = 0, config_render_height = 0;
      UINT last_config_render_width = 0, last_config_render_height = 0;
      bool last_dynamic_res = false;
      uint32_t native_res_streak = 0;
      uint64_t last_scaled_ms = 0;
      SR::SettingsData last_settings;
      bool has_last_settings = false;
      SR::SettingsData last_attempt_settings;
      bool has_last_attempt_settings = false;
      uint32_t consecutive_update_failures = 0;
      bool logged_draw_failure = false;
      bool logged_first_success = false;
      bool was_active = false;
      SR::Type last_type = SR::Type::None;
#if DEVELOPMENT
      static constexpr UINT kQueryRing = 4;
      ComPtr<ID3D11Query> q_disjoint[kQueryRing];
      ComPtr<ID3D11Query> q_ts[kQueryRing][2];
      bool q_pending[kQueryRing] = {};
      UINT q_cursor = 0;
#endif

      void Release()
      {
         output.reset();
         output_srv.reset();
         copy_pending = false;
         width = height = 0;
         last_width = last_height = 0;
         last_render_width = last_render_height = 0;
         last_draw_frame = UINT64_MAX;
         last_type = SR::Type::None;
         dynamic_res_active = false;
         config_render_width = config_render_height = 0;
         last_config_render_width = last_config_render_height = 0;
         last_dynamic_res = false;
         native_res_streak = 0;
         last_scaled_ms = 0;
         has_last_settings = false;
         has_last_attempt_settings = false;
         consecutive_update_failures = 0;
      }
   };

   inline SR::InstanceData* GetActiveInstance(DeviceData& device_data)
   {
      if (device_data.output_resolution.x < 256 || device_data.output_resolution.y < 256)
         return nullptr;
      if (device_data.sr_type == SR::Type::None || device_data.sr_suppressed)
         return nullptr;
      SR::InstanceData* const instance = device_data.GetSRInstanceData();
      if (!instance || !instance->is_supported || !sr_implementations.contains(device_data.sr_type) || !sr_implementations[device_data.sr_type]->HasInit(instance))
         return nullptr;
      return instance;
   }

   inline ID3D11ShaderResourceView* GetPendingOutputSRV(const State& state)
   {
      return state.copy_pending ? state.output_srv.get() : nullptr;
   }

   inline void FlushOutput(ID3D11DeviceContext* ctx, State& state, ID3D11Resource* scene, bool skip_copy)
   {
      if (!state.copy_pending)
         return;
      state.copy_pending = false;
      if (!skip_copy && scene && state.output)
         ctx->CopyResource(scene, state.output.get());
   }

   inline bool Run(ID3D11Device* device, ID3D11DeviceContext* ctx, DeviceData& device_data, const Q2CameraHistory::DeviceState& history, const Q2MotionVectors::State& mv_state, State& state, uint64_t frame, bool defer_copy)
   {
      SR::InstanceData* const instance = GetActiveInstance(device_data);
      if (!instance || g_ran_this_frame.load() || !mv_state.prep_ran_this_frame.load())
         return false;
      if (ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
         return false;
      if (!mv_state.scene_resource || !mv_state.mv || !mv_state.scene_depth)
         return false;

      ComPtr<ID3D11Texture2D> scene_tex;
      if (FAILED(mv_state.scene_resource->QueryInterface(scene_tex.put())))
         return false;
      D3D11_TEXTURE2D_DESC scene_desc;
      scene_tex->GetDesc(&scene_desc);
      if (scene_desc.SampleDesc.Count != 1 || scene_desc.ArraySize != 1 || scene_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT)
         return false;

      const UINT output_width = scene_desc.Width;
      const UINT output_height = scene_desc.Height;
      const UINT render_width = (mv_state.render_width >= 1 && mv_state.render_width <= output_width) ? mv_state.render_width : output_width;
      const UINT render_height = (mv_state.render_height >= 1 && mv_state.render_height <= output_height) ? mv_state.render_height : output_height;

      if (!state.output || !state.output_srv || state.width != output_width || state.height != output_height)
      {
         state.output_srv.reset();
         state.output.reset();
         const CD3D11_TEXTURE2D_DESC out_desc(scene_desc.Format, output_width, output_height, 1, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
         if (FAILED(device->CreateTexture2D(&out_desc, nullptr, state.output.put())) ||
             FAILED(device->CreateShaderResourceView(state.output.get(), nullptr, state.output_srv.put())))
         {
            state.output_srv.reset();
            state.output.reset();
            return false;
         }
         state.width = output_width;
         state.height = output_height;
      }

      float vert_fov = 1.0f, near_plane = 0.5f, far_plane = 8192.f;
      float hist_scale_x = 1.f, hist_scale_y = 1.f;
      bool camera_cut = false;
      {
         const std::lock_guard lock(history.mutex);
         vert_fov = history.vert_fov;
         near_plane = history.near_plane;
         far_plane = history.far_plane;
         hist_scale_x = history.render_scale_x;
         hist_scale_y = history.render_scale_y;
         camera_cut = history.cut_known ? history.cut_frame : history.cut_last;
      }

      // Lock dynamic config into [50%, 67%] when scaled to avoid SR context churn on DRS steps.
      const UINT min_dyn_w = (output_width + 1u) / 2u;
      const UINT min_dyn_h = (output_height + 1u) / 2u;
      const bool is_native = (render_width == output_width && render_height == output_height);
      const bool below_half = (render_width < min_dyn_w || render_height < min_dyn_h);
      const bool output_or_type_changed = (state.last_width != output_width ||
                                           state.last_height != output_height ||
                                           state.last_type != device_data.sr_type);
      const uint64_t now_ms = GetTickCount64();

      if (is_native)
      {
         if (output_or_type_changed)
         {
            state.dynamic_res_active = false;
            state.native_res_streak = 0;
            state.config_render_width = output_width;
            state.config_render_height = output_height;
         }
         else if (state.dynamic_res_active)
         {
            const bool config_below_half = (state.config_render_width < min_dyn_w || state.config_render_height < min_dyn_h);
            state.native_res_streak++;
            if (config_below_half ||
                (state.native_res_streak >= kNativeReturnMinFrames && (now_ms - state.last_scaled_ms) >= kNativeReturnMinMs))
            {
               state.dynamic_res_active = false;
               state.native_res_streak = 0;
               state.config_render_width = output_width;
               state.config_render_height = output_height;
            }
         }
         else
         {
            state.config_render_width = output_width;
            state.config_render_height = output_height;
         }
      }
      else
      {
         state.native_res_streak = 0;
         state.last_scaled_ms = now_ms;
         if (below_half)
         {
            state.dynamic_res_active = true;
            state.config_render_width = render_width;
            state.config_render_height = render_height;
         }
         else
         {
            const bool config_in_dyn_band = state.dynamic_res_active &&
                                            state.config_render_width >= min_dyn_w &&
                                            state.config_render_width < output_width &&
                                            state.config_render_height >= min_dyn_h &&
                                            state.config_render_height < output_height;
            if (!config_in_dyn_band || output_or_type_changed)
            {
               state.dynamic_res_active = true;
               const UINT max_dyn_w = (std::max)(min_dyn_w, (output_width * 2u) / 3u);
               const UINT max_dyn_h = (std::max)(min_dyn_h, (output_height * 2u) / 3u);
               state.config_render_width = (std::clamp)(render_width, min_dyn_w, max_dyn_w);
               state.config_render_height = (std::clamp)(render_height, min_dyn_h, max_dyn_h);
            }
         }
      }

      const bool config_changed = state.last_config_render_width != state.config_render_width ||
                                  state.last_config_render_height != state.config_render_height ||
                                  state.last_dynamic_res != state.dynamic_res_active;

      const bool reset = camera_cut ||
                         state.last_draw_frame == UINT64_MAX ||
                         frame != state.last_draw_frame + 1 ||
                         output_or_type_changed ||
                         config_changed;

      SR::SettingsData settings_data;
      settings_data.output_width = output_width;
      settings_data.output_height = output_height;
      settings_data.render_width = state.config_render_width;
      settings_data.render_height = state.config_render_height;
      settings_data.dynamic_resolution = state.dynamic_res_active;
      settings_data.hdr = true;
      settings_data.inverted_depth = false;
      settings_data.mvs_jittered = false;
      settings_data.render_preset = dlss_render_preset;
      settings_data.auto_exposure = g_auto_exposure;
      // Luma_Q2_MVPrep outputs render-pixel-space motion vectors so these scales stay constant across DRS.
      settings_data.mvs_x_scale = g_flip_mv_x ? -1.f : 1.f;
      settings_data.mvs_y_scale = g_flip_mv_y ? -1.f : 1.f;

      float jx = 0.f, jy = 0.f;
      Q2Jitter::GetJitterPixels(jx, jy);

      SR::SuperResolutionImpl::DrawData draw_data;
      draw_data.reset = reset;
      draw_data.source_color = mv_state.scene_resource.get();
      draw_data.output_color = state.output.get();
      draw_data.motion_vectors = mv_state.mv.get();
      draw_data.depth_buffer = mv_state.scene_depth.get();
      draw_data.exposure = nullptr;
      draw_data.pre_exposure = 1.f;
      draw_data.render_width = render_width;
      draw_data.render_height = render_height;
      draw_data.jitter_x = g_flip_jitter_x ? -jx : jx;
      draw_data.jitter_y = g_flip_jitter_y ? -jy : jy;
      draw_data.vert_fov = vert_fov;
      draw_data.near_plane = near_plane;
      draw_data.far_plane = far_plane;
      draw_data.frame_index = frame;

      const bool same_config = state.last_type == device_data.sr_type &&
                               state.has_last_attempt_settings &&
                               state.last_attempt_settings == settings_data;
      if (same_config && state.consecutive_update_failures >= kMaxFailedFrames)
         return false;
      state.last_attempt_settings = settings_data;
      state.has_last_attempt_settings = true;

      ctx->OMSetRenderTargets(0, nullptr, nullptr);
      auto& impl = sr_implementations[device_data.sr_type];
#if DEVELOPMENT
      LARGE_INTEGER cpu_t0 = {}, cpu_t1 = {}, cpu_freq = {};
      if (g_profile_gpu)
         QueryPerformanceCounter(&cpu_t0);
      const UINT qi = state.q_cursor;
      bool ts_active = false;
      if (g_profile_gpu)
      {
         if (!state.q_disjoint[qi])
         {
            const D3D11_QUERY_DESC dd = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
            const D3D11_QUERY_DESC td = {D3D11_QUERY_TIMESTAMP, 0};
            device->CreateQuery(&dd, state.q_disjoint[qi].put());
            device->CreateQuery(&td, state.q_ts[qi][0].put());
            device->CreateQuery(&td, state.q_ts[qi][1].put());
         }
         const UINT qr = (qi + 1u) % State::kQueryRing;
         if (state.q_pending[qr] && state.q_disjoint[qr])
         {
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj = {};
            if (ctx->GetData(state.q_disjoint[qr].get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK)
            {
               state.q_pending[qr] = false;
               if (!dj.Disjoint && dj.Frequency > 0)
               {
                  UINT64 t0 = 0, t1 = 0;
                  if (ctx->GetData(state.q_ts[qr][0].get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
                      ctx->GetData(state.q_ts[qr][1].get(), &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK && t1 > t0)
                     g_gpu_us = uint32_t(double(t1 - t0) * 1e6 / double(dj.Frequency) + 0.5);
               }
            }
         }
         ts_active = state.q_disjoint[qi] && state.q_ts[qi][1] && !state.q_pending[qi];
         if (ts_active)
         {
            ctx->Begin(state.q_disjoint[qi].get());
            ctx->End(state.q_ts[qi][0].get());
         }
      }
#endif
      const bool updated = impl->UpdateSettings(instance, ctx, settings_data);
      bool succeeded = false;
      if (updated)
      {
         if (!state.has_last_settings || !(state.last_settings == settings_data) || state.last_type != device_data.sr_type)
         {
            state.last_settings = settings_data;
            state.has_last_settings = true;
            g_config_updates++;
         }
         state.consecutive_update_failures = 0;
         succeeded = impl->Draw(instance, ctx, draw_data);
         if (succeeded)
         {
            if (defer_copy)
               state.copy_pending = true;
            else
               ctx->CopyResource(mv_state.scene_resource.get(), state.output.get());
         }
         else if (!std::exchange(state.logged_draw_failure, true))
         {
            reshade::log::message(reshade::log::level::warning,
               std::format("[Q2 SR] Draw failed (sr_type={}, out={}x{}, cfg={}x{}, render={}x{}, dyn={})",
                  int(device_data.sr_type), output_width, output_height, state.config_render_width, state.config_render_height, render_width, render_height, state.dynamic_res_active ? 1 : 0)
                  .c_str());
         }
      }
      else
      {
         if (!same_config)
            state.consecutive_update_failures = 1;
         else
            state.consecutive_update_failures++;
         if (state.consecutive_update_failures == 1)
         {
            reshade::log::message(reshade::log::level::warning,
               std::format("[Q2 SR] UpdateSettings failed (sr_type={}, out={}x{}, cfg={}x{}, render={}x{}, dyn={})",
                  int(device_data.sr_type), output_width, output_height, state.config_render_width, state.config_render_height, render_width, render_height, state.dynamic_res_active ? 1 : 0)
                  .c_str());
         }
      }
#if DEVELOPMENT
      if (ts_active)
      {
         ctx->End(state.q_ts[qi][1].get());
         ctx->End(state.q_disjoint[qi].get());
         state.q_pending[qi] = true;
         state.q_cursor = (qi + 1u) % State::kQueryRing;
      }
      if (g_profile_gpu)
      {
         QueryPerformanceCounter(&cpu_t1);
         QueryPerformanceFrequency(&cpu_freq);
         if (cpu_freq.QuadPart > 0)
            g_cpu_us = uint32_t(double(cpu_t1.QuadPart - cpu_t0.QuadPart) * 1e6 / double(cpu_freq.QuadPart) + 0.5);
      }
#endif

      state.last_type = device_data.sr_type;
      state.last_width = output_width;
      state.last_height = output_height;
      state.last_render_width = render_width;
      state.last_render_height = render_height;
      state.last_config_render_width = state.config_render_width;
      state.last_config_render_height = state.config_render_height;
      state.last_dynamic_res = state.dynamic_res_active;
      if (!succeeded)
      {
         g_failures++;
         state.last_draw_frame = UINT64_MAX;
         if (state.dynamic_res_active && is_native)
            state.dynamic_res_active = false;
         return false;
      }
      if (!std::exchange(state.logged_first_success, true))
      {
         reshade::log::message(reshade::log::level::info,
            std::format("[Q2 SR] First SR draw succeeded (sr_type={}, out={}x{}, render={}x{})",
               int(device_data.sr_type), output_width, output_height, render_width, render_height)
               .c_str());
      }
      state.last_draw_frame = frame;
      g_draws++;
      if (reset)
         g_resets++;
      // Prefer KEX's exact uResolutionScale.xy so Default/CRT invert the subrect without half-pixel rounding error.
      g_last_input_scale_x = (hist_scale_x > 0.05f && hist_scale_x <= 1.f) ? hist_scale_x : (float(render_width) / float(output_width));
      g_last_input_scale_y = (hist_scale_y > 0.05f && hist_scale_y <= 1.f) ? hist_scale_y : (float(render_height) / float(output_height));
      device_data.sr_render_resolution_scale = float(render_height) / float(output_height);
      g_ran_this_frame = true;
      device_data.has_drawn_sr = true;
      device_data.taa_detected = true;
      return true;
   }

   inline bool OnPresent(DeviceData& device_data, State& state, bool world_seen, float render_height)
   {
      g_ran_last_frame = g_ran_this_frame.exchange(false);
      const bool want = GetActiveInstance(device_data) != nullptr;
      if (state.was_active && !want)
         state.Release();
      state.was_active = want;
      if (!want || g_ran_last_frame)
         g_failed_frames = 0;
      else if (world_seen && g_failed_frames < kMaxFailedFrames && ++g_failed_frames == kMaxFailedFrames)
         reshade::log::message(reshade::log::level::warning, "[Q2 SR] Upscaler did not run for several frames; pausing jitter until it resumes");
      g_jitter_wanted = want && (g_ran_last_frame || g_failed_frames < kMaxFailedFrames);
      Q2Jitter::g_phases_override = 0;
      if (want)
      {
         const float out_h = float(device_data.output_resolution.y);
         const float ren_h = (render_height >= 1.f && render_height <= out_h) ? render_height : out_h;
         const int sr_phases = sr_implementations[device_data.sr_type]->GetJitterPhases(device_data.GetSRInstanceData());
         uint32_t scale_phases = uint32_t(SR::GetDefaultJitterPhases());
         if (ren_h >= 1.f && out_h >= 1.f && ren_h < out_h)
         {
            const float ratio = out_h / ren_h;
            scale_phases = uint32_t((std::max)(std::lrintf(float(SR::GetDefaultJitterPhases()) * ratio * ratio), 1l));
         }
         Q2Jitter::g_phases_override = (std::max)(sr_phases > 0 ? uint32_t(sr_phases) : 0u, scale_phases);
      }
      else
      {
         device_data.sr_render_resolution_scale = 1.f;
      }
      return want;
   }
} // namespace Q2SR
