#pragma once

// Native-resolution DLSS / FSR 3 super resolution pass (runs before bloom prefilter).

#include <atomic>
#include <cmath>

namespace SS2SR
{
   inline bool g_flip_jitter_x = false;
   inline bool g_flip_jitter_y = false;
   inline bool g_flip_mv_x = false;
   inline bool g_flip_mv_y = false;
   // Off by default: auto exposure on gamma-encoded HDR caused ~30-frame DLSS overshoot flashes after lighting changes.
   inline bool g_auto_exposure = false;

   inline uint32_t g_draws = 0;
   inline uint32_t g_resets = 0;
   inline uint32_t g_failures = 0;

   inline std::atomic<bool> g_ran_this_frame = false;
   inline bool g_ran_last_frame = false;
   inline uint32_t g_failed_frames = 0;
   inline bool g_jitter_wanted = false;
   inline constexpr uint32_t kMaxFailedFrames = 8;

   struct State
   {
      ComPtr<ID3D11Texture2D> output;
      ComPtr<ID3D11ShaderResourceView> output_srv;
      bool copy_pending = false;
      UINT width = 0, height = 0;
      uint64_t last_draw_frame = UINT64_MAX;
      UINT last_width = 0, last_height = 0;
      SR::Type last_type = SR::Type::None;

      void Release()
      {
         output.reset();
         output_srv.reset();
         copy_pending = false;
         width = height = 0;
         last_draw_frame = UINT64_MAX;
      }
   };

   inline SR::InstanceData* GetActiveInstance(DeviceData& device_data)
   {
      if (device_data.sr_type == SR::Type::None || device_data.sr_suppressed)
         return nullptr;
      SR::InstanceData* const instance = device_data.GetSRInstanceData();
      if (!instance || !instance->is_supported || !sr_implementations.contains(device_data.sr_type) || !sr_implementations[device_data.sr_type]->HasInit(instance))
         return nullptr;
      return instance;
   }

   namespace Detail
   {
      enum class BailOut : uint32_t
      {
         NoScene,
         NoDepth,
         NoMotionVectors,
         MotionVectorsNotFilled,
         NoCamera,
         NotImmediate,
         SceneNotTexture,
         SceneFormat,
         NoOutput,
         NoDepthResource,
         DrawFailed,
      };
      inline uint32_t g_logged_bail_outs = 0;
      inline bool Bail(BailOut reason, const char* text)
      {
         if (!(g_logged_bail_outs & (1u << uint32_t(reason))))
         {
            g_logged_bail_outs |= 1u << uint32_t(reason);
            reshade::log::message(reshade::log::level::warning, (std::string("[SS2 SR] not running: ") + text + " (logged once)").c_str());
         }
         return false;
      }

      inline bool EnsureOutput(ID3D11Device* native_device, State& state, UINT width, UINT height)
      {
         if (state.output && state.width == width && state.height == height)
            return true;
         state.output.reset();
         state.output_srv.reset();
         const CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, 1, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
         if (FAILED(native_device->CreateTexture2D(&desc, nullptr, state.output.put())) || FAILED(native_device->CreateShaderResourceView(state.output.get(), nullptr, state.output_srv.put())))
         {
            state.output.reset();
            state.output_srv.reset();
            return false;
         }
         state.width = width;
         state.height = height;
         return true;
      }
   } // namespace Detail

   inline ID3D11ShaderResourceView* GetPendingOutputSRV(const State& state)
   {
      return state.copy_pending ? state.output_srv.get() : nullptr;
   }

   inline void FlushOutput(ID3D11DeviceContext* native_device_context, State& state, ID3D11Resource* scene, bool consumed)
   {
      if (state.copy_pending && !consumed && scene && state.output)
         native_device_context->CopyResource(scene, state.output.get());
      state.copy_pending = false;
   }

   inline bool Run(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceData& device_data, State& state, ID3D11Resource* scene, ID3D11ShaderResourceView* depth_srv, ID3D11Resource* motion_vectors, bool motion_vectors_valid, const SS2MotionHistory::Camera& camera, const SS2MotionHistory::Camera& previous_camera, uint64_t frame, const SS2MotionHistory::DeviceState* history, bool defer_copy)
   {
      if (g_ran_this_frame.load())
         return false;
      SR::InstanceData* const instance = GetActiveInstance(device_data);
      if (!instance)
         return false;
      if (!scene)
         return Detail::Bail(Detail::BailOut::NoScene, "no scene render target");
      if (!depth_srv)
         return Detail::Bail(Detail::BailOut::NoDepth, "no scene depth (the composite didn't run this frame)");
      if (!motion_vectors)
         return Detail::Bail(Detail::BailOut::NoMotionVectors, "no motion vector texture");
      if (!motion_vectors_valid)
         return Detail::Bail(Detail::BailOut::MotionVectorsNotFilled, "this frame's motion vectors weren't cleared and filled");
      if (!camera.valid)
         return Detail::Bail(Detail::BailOut::NoCamera, "no valid camera");
      if (native_device_context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
         return Detail::Bail(Detail::BailOut::NotImmediate, "the context is not the immediate one");

      ComPtr<ID3D11Texture2D> scene_texture;
      if (FAILED(scene->QueryInterface(scene_texture.put())))
         return Detail::Bail(Detail::BailOut::SceneNotTexture, "the scene is not a 2D texture");
      D3D11_TEXTURE2D_DESC scene_desc;
      scene_texture->GetDesc(&scene_desc);
      if (scene_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || scene_desc.SampleDesc.Count != 1)
         return Detail::Bail(Detail::BailOut::SceneFormat, "the scene is not a single sample R16G16B16A16_FLOAT texture");
      if (!Detail::EnsureOutput(native_device, state, scene_desc.Width, scene_desc.Height))
         return Detail::Bail(Detail::BailOut::NoOutput, "can't create the output texture");
      ComPtr<ID3D11Resource> depth;
      depth_srv->GetResource(depth.put());
      if (!depth)
         return Detail::Bail(Detail::BailOut::NoDepthResource, "the scene depth view has no resource");

      // Projection rows 0-3 of the camera (clip = sum of view space components * rows): z_clip = c2.z * z + c3.z, w_clip = -z, near = -c3.z / c2.z, far = -c3.z / (c2.z + 1)
      const float c2z = camera.rows[2][2];
      const float c3z = camera.rows[3][2];
      const float row1y = camera.rows[1][1];
      float near_plane = std::abs(c2z) > 1e-12f ? std::abs(c3z / c2z) : 0.01f;
      float far_plane = std::abs(c2z + 1.f) > 1e-12f ? std::abs(c3z / (c2z + 1.f)) : 1000.f;
      if (!(near_plane > 0.f) || !(far_plane > near_plane))
      {
         near_plane = 0.01f;
         far_plane = 1000.f;
      }
      const float vert_fov = row1y > 1e-6f ? 2.f * std::atan(1.f / row1y) : 0.f;

      const UINT output_width = scene_desc.Width, output_height = scene_desc.Height;
      const UINT render_width = output_width, render_height = output_height;

      bool reset = device_data.force_reset_sr.exchange(false);
      reset |= state.last_draw_frame == UINT64_MAX || state.last_draw_frame + 1 != frame;
      reset |= state.last_width != output_width || state.last_height != output_height || state.last_type != device_data.sr_type;
      reset |= !previous_camera.valid;
      reset |= history && SS2MotionHistory::IsCameraCut(*history);

      SR::SettingsData settings_data;
      settings_data.output_width = output_width;
      settings_data.output_height = output_height;
      settings_data.render_width = render_width;
      settings_data.render_height = render_height;
      settings_data.dynamic_resolution = false;
      settings_data.hdr = true;
      settings_data.inverted_depth = false;
      settings_data.mvs_jittered = false;
      settings_data.render_preset = dlss_render_preset;
      settings_data.auto_exposure = g_auto_exposure;
      settings_data.mvs_x_scale = float(render_width) * (g_flip_mv_x ? -1.f : 1.f);
      settings_data.mvs_y_scale = float(render_height) * (g_flip_mv_y ? -1.f : 1.f);

      float jitter_x, jitter_y;
      SS2Jitter::GetJitterPixels(jitter_x, jitter_y);

      SR::SuperResolutionImpl::DrawData draw_data;
      draw_data.reset = reset;
      draw_data.source_color = scene;
      draw_data.output_color = state.output.get();
      draw_data.motion_vectors = motion_vectors;
      draw_data.depth_buffer = depth.get();
      draw_data.exposure = nullptr;
      draw_data.pre_exposure = 1.f;
      draw_data.render_width = render_width;
      draw_data.render_height = render_height;
      draw_data.jitter_x = g_flip_jitter_x ? -jitter_x : jitter_x;
      draw_data.jitter_y = g_flip_jitter_y ? -jitter_y : jitter_y;
      draw_data.vert_fov = vert_fov;
      draw_data.near_plane = near_plane;
      draw_data.far_plane = far_plane;
      draw_data.frame_index = frame;

      bool succeeded;
      {
         native_device_context->OMSetRenderTargets(0, nullptr, nullptr);
         auto& implementation = sr_implementations[device_data.sr_type];
         implementation->UpdateSettings(instance, native_device_context, settings_data);
         succeeded = implementation->Draw(instance, native_device_context, draw_data);
         if (succeeded)
         {
            if (defer_copy)
               state.copy_pending = true;
            else
               native_device_context->CopyResource(scene, state.output.get());
         }
      }

      state.last_type = device_data.sr_type;
      state.last_width = output_width;
      state.last_height = output_height;
      if (!succeeded)
      {
         g_failures++;
         state.last_draw_frame = UINT64_MAX;
         return Detail::Bail(Detail::BailOut::DrawFailed, "the upscaler's draw failed");
      }
      state.last_draw_frame = frame;
      g_draws++;
      if (reset)
         g_resets++;
      g_ran_this_frame = true;
      device_data.has_drawn_sr = true;
      device_data.taa_detected = true;
      return true;
   }

   inline bool OnPresent(DeviceData& device_data, bool world_seen)
   {
      g_ran_last_frame = g_ran_this_frame.exchange(false);
      const bool want = GetActiveInstance(device_data) != nullptr;
      if (!want || g_ran_last_frame)
         g_failed_frames = 0;
      else if (world_seen && g_failed_frames < kMaxFailedFrames && ++g_failed_frames == kMaxFailedFrames)
         reshade::log::message(reshade::log::level::warning, "[SS2 SR] the upscaler didn't run for several frames in a row, jitter off until it does (logged once per streak)");
      g_jitter_wanted = want && (g_ran_last_frame || g_failed_frames < kMaxFailedFrames);
      SS2Jitter::g_phases_override = 0;
      if (want)
      {
         const int phases = sr_implementations[device_data.sr_type]->GetJitterPhases(device_data.GetSRInstanceData());
         SS2Jitter::g_phases_override = phases > 0 ? uint32_t(phases) : 0;
         if (!custom_texture_mip_lod_bias_offset)
            device_data.texture_mip_lod_bias_offset = SR::GetMipLODBias(device_data.sr_type, float(device_data.output_resolution.y), float(device_data.output_resolution.y));
      }
      else if (!custom_texture_mip_lod_bias_offset)
         device_data.texture_mip_lod_bias_offset = 0.f;
      return want;
   }
} // namespace SS2SR
