#pragma once

// Super resolution (DLSS and FSR 3, through Core's implementations) at the output resolution (DLAA / native AA). Runs once per frame right before the bloom
// prefilter, which reads the scene: by then the scene colour, the motion vectors ("motion_vectors.h", "motion_fill.h") and the scene depth ("scene_depth.h")
// are complete. The anti aliased image is copied back into the scene texture, so everything after (the prefilter, the final composite) reads it, and the
// game's own SMAA is skipped (see "OnDrawOrDispatchSS2()"). Render size and output size are kept apart in the settings (a render scale would set them).
// The jitter is only asked for while the upscaler actually runs (it ran last frame, or hasn't failed "kMaxFailedFrames" frames in a row): without a temporal
// resolve a jittered image would shimmer. Every reason it doesn't run is logged once. It also doesn't run unless this frame's motion vectors were cleared and
// filled (else it would get the sentinel, or an old frame's vectors, as motion): such a frame counts as one it didn't run.
// The image it leaves in the scene texture may be deferred ("defer_copy"): the motion blur then reads the output directly, and the host copies it back
// ("FlushOutput()") only if the blur didn't run.
//
// Conventions (Core: "motion vectors need positive values when moving towards the top left"):
// - Motion vectors: "ss2.mv" is previous - current in UV space (unjittered), so the pixel scale is +width / +height (no flip).
// - Jitter: "SS2Jitter::GetJitterPixels()" is the offset the image was shifted by (x right, y down, [-0.5, 0.5]), handed over as is.
// The DEVELOPMENT toggles flip any of them live, to check them against the image if an upscaler ghosts.
//
// Threading: runs on the immediate context's thread (the upscalers need it), no mutex is held across a D3D call.

#include <atomic>
#include <cmath>

namespace SS2SR
{
   inline bool g_flip_jitter_x = false;
   inline bool g_flip_jitter_y = false;
   inline bool g_flip_mv_x = false;
   inline bool g_flip_mv_y = false;
   // Off by default: auto exposure on this gamma-encoded HDR input made DLSS overshoot for ~30 frames after sudden
   // brightness changes (a light switching on), which Luma Bloom spread into a white flash. Exposure 1 / pre-exposure 1 is passed instead.
   inline bool g_auto_exposure = false;

   // The "sr.*" counters (MCP): totals since the start
   inline uint32_t g_draws = 0;
   inline uint32_t g_resets = 0;
   inline uint32_t g_failures = 0;

   // Set when it ran this frame (any thread), reset at present
   inline std::atomic<bool> g_ran_this_frame = false;
   inline bool g_ran_last_frame = false;
   inline uint32_t g_failed_frames = 0; // Frames in a row with a scene drawn where an upscaler was usable but didn't run (reset when it runs, or when none is usable)
   inline bool g_jitter_wanted = false; // Set at present: the jitter request for the next frame (read by the host, which assigns every request in one place)
   inline constexpr uint32_t kMaxFailedFrames = 8;

   struct State
   {
      ComPtr<ID3D11Texture2D> output; // The upscaler's output, same format and size as the scene
      ComPtr<ID3D11ShaderResourceView> output_srv;
      bool copy_pending = false; // The output hasn't been copied into the scene texture yet (deferred, see "FlushOutput()")
      UINT width = 0, height = 0;
      uint64_t last_draw_frame = UINT64_MAX; // The game frame it last drew in
      UINT last_width = 0, last_height = 0;  // The size of that draw (a change resets the history)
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

   // The upscaler to run on this device now, if it is initialized and supported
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
      // Why Run did nothing, each logged once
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

   // The deferred output as a shader resource (null if the copy into the scene isn't pending this frame)
   inline ID3D11ShaderResourceView* GetPendingOutputSRV(const State& state)
   {
      return state.copy_pending ? state.output_srv.get() : nullptr;
   }

   // Copies a deferred output into the scene texture if nothing else did (the host calls it after the motion blur, which writes the scene itself when it runs)
   inline void FlushOutput(ID3D11DeviceContext* native_device_context, State& state, ID3D11Resource* scene, bool consumed)
   {
      if (state.copy_pending && !consumed && scene && state.output)
         native_device_context->CopyResource(scene, state.output.get());
      state.copy_pending = false;
   }

   // Once per frame, before the bloom prefilter draw. "scene" is the scene colour (R16G16B16A16_FLOAT), "depth_srv" the composited scene depth (null if it didn't
   // run this frame), "motion_vectors" the "ss2.mv" texture, "motion_vectors_valid" whether this frame's vectors were cleared and filled, "frame" the game frame
   // counter, "history" the camera history, "defer_copy" leaves the output in "state.output" (see "FlushOutput()"). The caller caches and restores the D3D state.
   // Returns true if it ran (the anti aliased image is in the scene texture, or pending if deferred).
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
      const UINT render_width = output_width, render_height = output_height; // Native for now (a render scale would set these, and the views' sizes)

      // The history can't be used on the first frame, after a gap (loading, menus: no scene was drawn), or when the size, the upscaler or the camera's history changed
      bool reset = device_data.force_reset_sr.exchange(false);
      reset |= state.last_draw_frame == UINT64_MAX || state.last_draw_frame + 1 != frame;
      reset |= state.last_width != output_width || state.last_height != output_height || state.last_type != device_data.sr_type;
      reset |= !previous_camera.valid;
      reset |= history && SS2MotionHistory::IsCameraCut(*history); // A teleport or respawn: last frame's image and vectors say nothing about this one

      SR::SettingsData settings_data;
      settings_data.output_width = output_width;
      settings_data.output_height = output_height;
      settings_data.render_width = render_width;
      settings_data.render_height = render_height;
      settings_data.dynamic_resolution = false;
      // The scene is gamma encoded with boosted values above 1 (see "DecodeForHDR()"), not linear. The flag is left on (values above 1 must not be clipped, and
      // Dishonored 2's note says the DLSS flag only selects linear against gamma, which can't be judged without the game): A/B it live if the upscaler's highlights look off.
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
         // The scene is the bound render target (and can't be read while it is): the output merger is emptied for the upscaler (the caller puts it back after)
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
         state.last_draw_frame = UINT64_MAX; // The history is not trusted next frame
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

   // At present: whether an upscaler is selected and usable (returned), which the host turns into the requests of its inputs for the next frame (scene depth,
   // motion vectors, and "g_jitter_wanted": the jitter only while it actually runs) and the mip bias. "world_seen": a scene was drawn this frame (menus, loading
   // and videos are not failures of the upscaler).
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
         // Native resolution: -1 (the render height equals the output's)
         if (!custom_texture_mip_lod_bias_offset)
            device_data.texture_mip_lod_bias_offset = SR::GetMipLODBias(device_data.sr_type, float(device_data.output_resolution.y), float(device_data.output_resolution.y));
      }
      else if (!custom_texture_mip_lod_bias_offset)
         device_data.texture_mip_lod_bias_offset = 0.f;
      return want;
   }
} // namespace SS2SR
