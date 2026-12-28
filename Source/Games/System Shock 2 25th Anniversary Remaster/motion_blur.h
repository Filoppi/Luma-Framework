#pragma once

// Per-object and camera motion blur (Kino/Motion / Jimenez compute shader port, see Luma_SS2_MotionBlur.hlsl).

#include <algorithm>
#include <atomic>

namespace SS2MotionBlur
{
   inline constexpr int kDefaultMode = 1;
   inline constexpr float kDefaultShutter = 180.f;
   inline constexpr int kDefaultQuality = 1;
   inline constexpr bool kDefaultFrameRateIndependent = true;
   inline constexpr float kDefaultObjectStrength = 2.f;
   inline constexpr float kDefaultEnemyStrength = 1.f;
   inline constexpr float kDefaultCameraStrength = 1.f;
   inline constexpr float kDefaultMaxRadius = 6.f;
   inline constexpr int kDefaultAlgorithm = 0;
   inline constexpr bool kDefaultCameraBlur = kDefaultMode == 2;

   inline int g_mode = kDefaultMode; // 0: off, 1: objects only, 2: objects + camera
   inline bool g_camera_blur = kDefaultCameraBlur;
   inline float g_shutter = kDefaultShutter;
   inline int g_quality = kDefaultQuality;
   inline bool g_frame_rate_independent = kDefaultFrameRateIndependent;
   inline float g_object_strength = kDefaultObjectStrength;
   inline float g_enemy_strength = kDefaultEnemyStrength;
   inline float g_camera_strength = kDefaultCameraStrength;
   inline float g_max_radius = kDefaultMaxRadius; // % of screen height, 2-10
   inline int g_algorithm = kDefaultAlgorithm;    // 0: Jimenez, 1: Kino/Motion (McGuire)
   inline bool g_debug = false;

   inline constexpr int kSampleCounts[] = {8, 16, 32, 64};
   inline constexpr int kQualityCount = 4;
   inline constexpr float kReferenceFrameTime = 1.f / 60.f;

   inline uint32_t g_runs_frame = 0, g_runs_last_frame = 0;
   inline uint32_t g_fps_factor_x100 = 100;
   inline double g_frame_time = kReferenceFrameTime;
   inline int64_t g_last_present_counter = 0;

   inline float GetFrameTimeFactor()
   {
      return g_frame_rate_independent ? (std::clamp)(float(kReferenceFrameTime / (std::max)(g_frame_time, 1e-5)), 0.25f, 8.f) : 1.f;
   }
   inline float GetMaxRadiusPercent()
   {
      return (std::clamp)(g_max_radius, 2.f, 10.f);
   }

   inline std::atomic<bool> g_ran_this_frame = false;

   inline bool IsActive()
   {
      return g_mode > 0;
   }

   struct Constants
   {
      SS2MotionFill::Reprojection reprojection;
      uint32_t size[2];
      uint32_t tile_count[2];
      float velocity_scale;
      float max_blur_radius;
      float rcp_max_blur_radius;
      float loop_count;
      uint32_t tile_size;
      float enemy_strength;
      uint32_t debug_view;
      float time;
      float depth_projection[4];
      float object_strength;
      float camera_strength;
      float jitter_ndc[2];
   };
   static_assert(sizeof(Constants) == 336, "b0 layout is fixed by the shader");

   struct State
   {
      ComPtr<ID3D11ShaderResourceView> scene_srv;
      ComPtr<ID3D11Resource> scene_srv_resource;
      ComPtr<ID3D11Texture2D> scene_copy;
      ComPtr<ID3D11ShaderResourceView> scene_copy_srv;
      ComPtr<ID3D11Texture2D> output;
      ComPtr<ID3D11UnorderedAccessView> output_uav;
      ComPtr<ID3D11Texture2D> velocity;
      ComPtr<ID3D11UnorderedAccessView> velocity_uav;
      ComPtr<ID3D11ShaderResourceView> velocity_srv;
      ComPtr<ID3D11Texture2D> tile_max;
      ComPtr<ID3D11UnorderedAccessView> tile_max_uav;
      ComPtr<ID3D11ShaderResourceView> tile_max_srv;
      ComPtr<ID3D11Texture2D> neighbor_max;
      ComPtr<ID3D11UnorderedAccessView> neighbor_max_uav;
      ComPtr<ID3D11ShaderResourceView> neighbor_max_srv;
      ComPtr<ID3D11Buffer> constants;
      ComPtr<ID3D11SamplerState> sampler;
      UINT width = 0, height = 0, tile_size = 0, tiles_x = 0, tiles_y = 0;
      float max_percent = 0.f;
      bool logged_failure = false;
      bool logged_inverse = false;

      void Release()
      {
         *this = State();
      }
   };

   namespace Detail
   {
      inline void Log(reshade::log::level level, const std::string& text)
      {
         reshade::log::message(level, ("[SS2 Motion Blur] " + text).c_str());
      }

      inline bool CreateTexture(ID3D11Device* native_device, DXGI_FORMAT format, UINT width, UINT height, UINT bind_flags, ComPtr<ID3D11Texture2D>& texture, ComPtr<ID3D11ShaderResourceView>* srv, ComPtr<ID3D11UnorderedAccessView>* uav)
      {
         const CD3D11_TEXTURE2D_DESC desc(format, width, height, 1, 1, bind_flags);
         if (FAILED(native_device->CreateTexture2D(&desc, nullptr, texture.put())))
            return false;
         if (srv && FAILED(native_device->CreateShaderResourceView(texture.get(), nullptr, srv->put())))
            return false;
         if (uav && FAILED(native_device->CreateUnorderedAccessView(texture.get(), nullptr, uav->put())))
            return false;
         return true;
      }

      inline bool CreateTiles(ID3D11Device* native_device, State& target, UINT tiles_x, UINT tiles_y)
      {
         const UINT srv_uav = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         return CreateTexture(native_device, DXGI_FORMAT_R16G16_FLOAT, tiles_x, tiles_y, srv_uav, target.tile_max, std::addressof(target.tile_max_srv), std::addressof(target.tile_max_uav)) && CreateTexture(native_device, DXGI_FORMAT_R16G16_FLOAT, tiles_x, tiles_y, srv_uav, target.neighbor_max, std::addressof(target.neighbor_max_srv), std::addressof(target.neighbor_max_uav));
      }

      inline bool EnsureResources(ID3D11Device* native_device, State& state, UINT width, UINT height)
      {
         const float max_percent = GetMaxRadiusPercent();
         const UINT max_blur_pixels = (std::max)(UINT(height * max_percent / 100.f), 1u);
         const UINT tile_size = ((max_blur_pixels - 1) / 8 + 1) * 8;
         const UINT tiles_x = (width + tile_size - 1) / tile_size;
         const UINT tiles_y = (height + tile_size - 1) / tile_size;
         const bool full_ok = state.output && state.velocity && state.width == width && state.height == height && state.constants && state.sampler;
         if (full_ok && state.tile_max && state.neighbor_max && state.max_percent == max_percent)
            return true;

         if (full_ok)
         {
            State tiles;
            if (!CreateTiles(native_device, tiles, tiles_x, tiles_y))
            {
               if (!std::exchange(state.logged_failure, true))
                  Log(reshade::log::level::warning, "can't create the tile textures, motion blur off");
               return false;
            }
            state.tile_max = std::move(tiles.tile_max);
            state.tile_max_uav = std::move(tiles.tile_max_uav);
            state.tile_max_srv = std::move(tiles.tile_max_srv);
            state.neighbor_max = std::move(tiles.neighbor_max);
            state.neighbor_max_uav = std::move(tiles.neighbor_max_uav);
            state.neighbor_max_srv = std::move(tiles.neighbor_max_srv);
            state.max_percent = max_percent;
            state.tile_size = tile_size;
            state.tiles_x = tiles_x;
            state.tiles_y = tiles_y;
            return true;
         }

         State fresh;
         fresh.logged_failure = state.logged_failure;
         fresh.logged_inverse = state.logged_inverse;
         const UINT srv_uav = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         bool ok = CreateTexture(native_device, DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, D3D11_BIND_UNORDERED_ACCESS, fresh.output, nullptr, std::addressof(fresh.output_uav));
         ok = ok && CreateTexture(native_device, DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, srv_uav, fresh.velocity, std::addressof(fresh.velocity_srv), std::addressof(fresh.velocity_uav));
         ok = ok && CreateTiles(native_device, fresh, tiles_x, tiles_y);
         if (ok)
         {
            const CD3D11_BUFFER_DESC constants_desc(sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER);
            ok = SUCCEEDED(native_device->CreateBuffer(&constants_desc, nullptr, fresh.constants.put()));
         }
         if (ok)
         {
            D3D11_SAMPLER_DESC sampler_desc = {};
            sampler_desc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
            sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
            ok = SUCCEEDED(native_device->CreateSamplerState(&sampler_desc, fresh.sampler.put()));
         }
         if (!ok)
         {
            if (!std::exchange(state.logged_failure, true))
               Log(reshade::log::level::warning, "can't create the textures, motion blur off");
            return false;
         }
         fresh.width = width;
         fresh.height = height;
         fresh.max_percent = max_percent;
         fresh.tile_size = tile_size;
         fresh.tiles_x = tiles_x;
         fresh.tiles_y = tiles_y;
         state = std::move(fresh);
         return true;
      }

      inline ID3D11ShaderResourceView* EnsureSceneSRV(ID3D11Device* native_device, State& state, ID3D11Resource* scene, const D3D11_TEXTURE2D_DESC& scene_desc)
      {
         if (state.scene_srv && state.scene_srv_resource.get() == scene)
            return state.scene_srv.get();
         state.scene_srv.reset();
         state.scene_srv_resource.reset();
         if ((scene_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) == 0 || (scene_desc.BindFlags & D3D11_BIND_UNORDERED_ACCESS) != 0)
            return nullptr;
         ComPtr<ID3D11ShaderResourceView> srv;
         if (FAILED(native_device->CreateShaderResourceView(scene, nullptr, srv.put())))
            return nullptr;
         state.scene_srv_resource = scene;
         state.scene_srv = std::move(srv);
         return state.scene_srv.get();
      }

      inline bool EnsureSceneCopy(ID3D11Device* native_device, State& state, UINT width, UINT height)
      {
         if (state.scene_copy && state.scene_copy_srv)
            return true;
         state.scene_copy.reset();
         state.scene_copy_srv.reset();
         return CreateTexture(native_device, DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, D3D11_BIND_SHADER_RESOURCE, state.scene_copy, std::addressof(state.scene_copy_srv), nullptr);
      }
   } // namespace Detail

   inline bool Run(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, SS2MotionHistory::DeviceState& history, SS2MotionVectors::State& mv_state, SS2SceneDepth::State& depth_state, State& state, ID3D11Resource* scene, ID3D11ShaderResourceView* source_srv, ID3D11ComputeShader* const (&cs)[4], uint64_t frame)
   {
      if (!IsActive() || !SS2MotionVectors::IsActive() || !mv_state.sentinel_cleared.load(std::memory_order_relaxed) || g_ran_this_frame.load() || !scene || !cs[0] || !cs[1] || !cs[2] || !cs[3])
         return false;
      if (native_device_context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
         return false;

      ID3D11ShaderResourceView* const depth_srv = SS2SceneDepth::GetSceneDepthSRV(depth_state);
      if (!depth_srv)
         return false;
      ID3D11ShaderResourceView* const mask_srv = SS2SceneDepth::GetViewModelMaskSRV(depth_state);

      ComPtr<ID3D11ShaderResourceView> mv_srv, character_mask_srv;
      UINT mv_width, mv_height;
      {
         const std::lock_guard lock(mv_state.mutex);
         mv_srv = mv_state.srv;
         character_mask_srv = mv_state.character_mask_srv;
         mv_width = mv_state.width;
         mv_height = mv_state.height;
      }
      if (!mv_srv)
         return false;

      ComPtr<ID3D11Texture2D> scene_texture;
      if (FAILED(scene->QueryInterface(scene_texture.put())))
         return false;
      D3D11_TEXTURE2D_DESC scene_desc;
      scene_texture->GetDesc(&scene_desc);
      if (scene_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || scene_desc.SampleDesc.Count != 1 || scene_desc.ArraySize != 1 || scene_desc.Width != mv_width || scene_desc.Height != mv_height || scene_desc.Width != depth_state.scene_width || scene_desc.Height != depth_state.scene_height)
         return false;
      if (!Detail::EnsureResources(native_device, state, scene_desc.Width, scene_desc.Height))
         return false;

      SS2MotionHistory::Camera current, previous;
      if (!SS2MotionFill::Detail::SelectCameras(history, current, previous))
         return false;
      const bool camera_cut = SS2MotionHistory::IsCameraCut(history);
      const float object_strength = camera_cut ? 0.f : (std::clamp)(g_object_strength, 0.f, 4.f);
      const float enemy_strength = camera_cut ? 0.f : (std::clamp)(g_enemy_strength, 0.f, 4.f);
      const float camera_strength = g_mode == 2 && !camera_cut ? (std::clamp)(g_camera_strength, 0.f, 2.f) : 0.f;
      if (object_strength <= 0.f && enemy_strength <= 0.f && camera_strength <= 0.f)
         return false;

      Constants constants = {};
      if (!SS2MotionFill::Detail::BuildReprojection(current, previous, constants.reprojection))
      {
         if (!std::exchange(state.logged_inverse, true))
            Detail::Log(reshade::log::level::warning, "the view projection can't be inverted");
         return false;
      }
      constants.size[0] = state.width;
      constants.size[1] = state.height;
      constants.tile_count[0] = state.tiles_x;
      constants.tile_count[1] = state.tiles_y;
      constants.velocity_scale = (std::clamp)(g_shutter, 0.f, 360.f) / 360.f * GetFrameTimeFactor();
      constants.max_blur_radius = float((std::max)(UINT(state.height * state.max_percent / 100.f), 1u));
      constants.rcp_max_blur_radius = 1.f / constants.max_blur_radius;
      const int sample_count = kSampleCounts[(std::clamp)(g_quality, 0, kQualityCount - 1)];
      constants.loop_count = float((std::clamp)(sample_count / 2, 1, 64));
      constants.tile_size = state.tile_size;
      constants.debug_view = g_debug ? 1 : 0;
      constants.time = float(frame % 64) * (1.f / 60.f);
      constants.depth_projection[0] = current.rows[2][2];
      constants.depth_projection[1] = current.rows[3][2];
      constants.depth_projection[2] = current.rows[2][3];
      constants.depth_projection[3] = current.rows[3][3];
      constants.object_strength = object_strength;
      constants.enemy_strength = enemy_strength;
      constants.camera_strength = camera_strength;
      {
         float jitter_x, jitter_y;
         SS2Jitter::GetJitterPixels(jitter_x, jitter_y);
         constants.jitter_ndc[0] = 2.f * jitter_x / float(state.width);
         constants.jitter_ndc[1] = -2.f * jitter_y / float(state.height);
      }
      native_device_context->UpdateSubresource(state.constants.get(), 0, nullptr, &constants, 0, 0);

      ID3D11ShaderResourceView* scene_srv = source_srv ? source_srv : Detail::EnsureSceneSRV(native_device, state, scene, scene_desc);
      if (!scene_srv)
      {
         if (!Detail::EnsureSceneCopy(native_device, state, state.width, state.height))
            return false;
         native_device_context->CopyResource(state.scene_copy.get(), scene);
         scene_srv = state.scene_copy_srv.get();
      }

      g_ran_this_frame = true;
      {
         native_device_context->OMSetRenderTargets(0, nullptr, nullptr);

         ID3D11Buffer* const constants_buffer = state.constants.get();
         ID3D11SamplerState* const sampler = state.sampler.get();
         native_device_context->CSSetConstantBuffers(0, 1, &constants_buffer);
         native_device_context->CSSetSamplers(0, 1, &sampler);

         auto dispatch = [&](int pass, [[maybe_unused]] const char* name, ID3D11ShaderResourceView* const(&srvs)[7], ID3D11UnorderedAccessView* uav, UINT groups_x, UINT groups_y)
         {
            native_device_context->CSSetShader(cs[pass], nullptr, 0);
            native_device_context->CSSetShaderResources(0, 7, srvs);
            native_device_context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
            native_device_context->Dispatch(groups_x, groups_y, 1);
#if DEVELOPMENT
            Trace::CustomDispatch(native_device_context, name, groups_x, groups_y, 1);
#endif
            ID3D11UnorderedAccessView* const null_uav = nullptr;
            native_device_context->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
            ID3D11ShaderResourceView* const null_srvs[7] = {};
            native_device_context->CSSetShaderResources(0, 7, null_srvs);
         };
         const UINT groups_x = (state.width + 8 - 1) / 8;
         const UINT groups_y = (state.height + 8 - 1) / 8;
         const UINT tile_groups_x = (state.tiles_x + 8 - 1) / 8;
         const UINT tile_groups_y = (state.tiles_y + 8 - 1) / 8;

         dispatch(0, "SS2 Motion Blur Velocity", {mv_srv.get(), depth_srv, mask_srv, nullptr, nullptr, nullptr, character_mask_srv.get()}, state.velocity_uav.get(), groups_x, groups_y);
         dispatch(1, "SS2 Motion Blur TileMax", {nullptr, nullptr, nullptr, state.velocity_srv.get(), nullptr, nullptr, nullptr}, state.tile_max_uav.get(), state.tiles_x, state.tiles_y);
         dispatch(2, "SS2 Motion Blur NeighborMax", {nullptr, nullptr, nullptr, nullptr, state.tile_max_srv.get(), nullptr, nullptr}, state.neighbor_max_uav.get(), tile_groups_x, tile_groups_y);
         dispatch(3, "SS2 Motion Blur Reconstruction", {nullptr, nullptr, nullptr, state.velocity_srv.get(), state.neighbor_max_srv.get(), scene_srv, nullptr}, state.output_uav.get(), groups_x, groups_y);

         native_device_context->CopyResource(scene, state.output.get());
      }
      g_runs_frame++;
      return true;
   }

   inline void OnPresent(State& state)
   {
      static bool was_active = false;
      const bool active = IsActive();
      if (was_active && !active)
         state.Release();
      was_active = active;
      g_runs_last_frame = std::exchange(g_runs_frame, 0);
      LARGE_INTEGER counter, frequency;
      QueryPerformanceCounter(&counter);
      QueryPerformanceFrequency(&frequency);
      if (g_last_present_counter != 0 && frequency.QuadPart > 0)
      {
         const double dt = double(counter.QuadPart - g_last_present_counter) / double(frequency.QuadPart);
         if (dt > 0.0 && dt < 1.0)
            g_frame_time += (dt - g_frame_time) * 0.05;
      }
      g_last_present_counter = counter.QuadPart;
      g_fps_factor_x100 = uint32_t(GetFrameTimeFactor() * 100.f + 0.5f);
      g_ran_this_frame = false;
   }
} // namespace SS2MotionBlur
