#pragma once

// 5-pass compute motion blur (Jimenez 2014 / Kino/Motion), run after SR and before bloom/SMAA.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <utility>

#include "camera_history.h"
#include "jitter.h"
#include "motion_vectors.h"
#include "super_resolution.h"

namespace Q2MotionBlur
{
   inline constexpr int kDefaultMode = 1; // 0 off, 1 objects only, 2 objects + camera
   inline constexpr float kDefaultShutter = 180.f;
   inline constexpr int kDefaultQuality = 1;
   inline constexpr bool kDefaultFrameRateIndependent = true;
   inline constexpr float kDefaultObjectStrength = 2.f;
   inline constexpr float kDefaultCameraStrength = 1.f;
   inline constexpr float kDefaultMaxRadius = 4.f; // % of screen height (full blur diameter, matching Dead Rising)
   inline constexpr int kDefaultAlgorithm = 0;     // 0 Jimenez, 1 Kino/Motion
   inline constexpr bool kDefaultCameraBlur = (kDefaultMode == 2);
   inline constexpr float kSoftDepthExtent = 0.02f;

   inline int g_mode = kDefaultMode;
   inline bool g_camera_blur = kDefaultCameraBlur;
   inline float g_shutter = kDefaultShutter;
   inline int g_quality = kDefaultQuality;
   inline bool g_frame_rate_independent = kDefaultFrameRateIndependent;
   inline float g_object_strength = kDefaultObjectStrength;
   inline float g_camera_strength = kDefaultCameraStrength;
   inline float g_max_radius = kDefaultMaxRadius;
   inline int g_algorithm = kDefaultAlgorithm;
   inline bool g_debug = false;

   inline constexpr int kSampleCounts[] = {8, 16, 24, 32};
   inline constexpr int kQualityCount = 4;
   inline constexpr float kReferenceFrameTime = 1.f / 60.f;

   inline uint32_t g_runs_frame = 0, g_runs_last_frame = 0;
   inline uint32_t g_fps_factor_x100 = 100;
#if DEVELOPMENT
   inline uint32_t g_us_p0 = 0, g_us_p1 = 0, g_us_p2 = 0, g_us_p3 = 0, g_us_p4 = 0, g_us_copy = 0, g_us_total = 0;
#endif
   inline double g_frame_time = kReferenceFrameTime;
   inline int64_t g_last_present_counter = 0;

   inline std::atomic<bool> g_ran_this_frame = false;

   inline bool IsActive()
   {
      return g_mode > 0;
   }
   inline float GetFrameTimeFactor()
   {
      return g_frame_rate_independent ? (std::clamp)(float(kReferenceFrameTime / (std::max)(g_frame_time, 1e-5)), 0.25f, 4.f) : 1.f;
   }
   inline float GetMaxRadiusPercent()
   {
      return (std::clamp)(g_max_radius, 2.f, 10.f);
   }

   struct Constants
   {
      Q2CameraHistory::Reprojection reprojection; // 256
      uint32_t size[2];                           // 8
      uint32_t tile_count[2];                     // 8
      float velocity_scale;                       // 4
      float max_blur_radius;                      // 4
      float rcp_max_blur_radius;                  // 4
      float loop_count;                           // 4
      uint32_t tile_size;                         // 4
      uint32_t debug_view;                        // 4
      uint32_t padding0;                          // 4
      float soft_depth_extent;                    // 4
      float depth_projection[4];                  // 16
      float object_strength;                      // 4
      float camera_strength;                      // 4
      float jitter_ndc[2];                        // 8
      uint32_t render_size[2];                    // 8
      uint32_t padding1[2];                       // 8
   };
   static_assert(sizeof(Constants) == 352, "MotionBlurConstants layout is fixed by Luma_Q2_MotionBlur.hlsl");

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
      ComPtr<ID3D11Texture2D> len_depth;
      ComPtr<ID3D11UnorderedAccessView> len_depth_uav;
      ComPtr<ID3D11ShaderResourceView> len_depth_srv;
      ComPtr<ID3D11Texture2D> scene_linear;
      ComPtr<ID3D11UnorderedAccessView> scene_linear_uav;
      ComPtr<ID3D11ShaderResourceView> scene_linear_srv;
      ComPtr<ID3D11Texture2D> tile_h;
      ComPtr<ID3D11UnorderedAccessView> tile_h_uav;
      ComPtr<ID3D11ShaderResourceView> tile_h_srv;
      ComPtr<ID3D11Texture2D> tile_max;
      ComPtr<ID3D11UnorderedAccessView> tile_max_uav;
      ComPtr<ID3D11ShaderResourceView> tile_max_srv;
      ComPtr<ID3D11Texture2D> neighbor_max;
      ComPtr<ID3D11UnorderedAccessView> neighbor_max_uav;
      ComPtr<ID3D11ShaderResourceView> neighbor_max_srv;
      ComPtr<ID3D11Buffer> constants;
      ComPtr<ID3D11SamplerState> linear_sampler;
      ComPtr<ID3D11SamplerState> point_sampler;
      UINT width = 0, height = 0, tile_size = 0, tiles_x = 0, tiles_y = 0;
      float max_percent = 0.f;
      bool was_active = false;
      bool logged_failure = false;
#if DEVELOPMENT
      static constexpr UINT kQueryRing = 4;
      ComPtr<ID3D11Query> q_disjoint[kQueryRing];
      ComPtr<ID3D11Query> q_ts[kQueryRing][7];
      bool q_pending[kQueryRing] = {};
      UINT q_cursor = 0;
#endif

      void Release()
      {
         *this = State();
      }
   };

   namespace Detail
   {
      inline bool CreateTex2D(ID3D11Device* device, DXGI_FORMAT fmt, UINT w, UINT h, UINT bind_flags, ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11ShaderResourceView>* srv, ComPtr<ID3D11UnorderedAccessView>* uav)
      {
         const CD3D11_TEXTURE2D_DESC desc(fmt, w, h, 1, 1, bind_flags);
         if (FAILED(device->CreateTexture2D(&desc, nullptr, tex.put())))
            return false;
         if (srv && FAILED(device->CreateShaderResourceView(tex.get(), nullptr, srv->put())))
            return false;
         if (uav && FAILED(device->CreateUnorderedAccessView(tex.get(), nullptr, uav->put())))
            return false;
         return true;
      }

      inline bool CreateTiles(ID3D11Device* device, State& target, UINT tx, UINT ty, UINT h)
      {
         const UINT srv_uav = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         return CreateTex2D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, tx, h, srv_uav, target.tile_h, std::addressof(target.tile_h_srv), std::addressof(target.tile_h_uav)) &&
                CreateTex2D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, tx, ty, srv_uav, target.tile_max, std::addressof(target.tile_max_srv), std::addressof(target.tile_max_uav)) &&
                CreateTex2D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, tx, ty, srv_uav, target.neighbor_max, std::addressof(target.neighbor_max_srv), std::addressof(target.neighbor_max_uav));
      }

      inline bool EnsureResources(ID3D11Device* device, State& state, UINT w, UINT h)
      {
         const float max_pct = GetMaxRadiusPercent();
         // max_px is the full blur diameter; reconstruction gathers +-0.5 * max_px, so TileSize covers the half-blur radius.
         const UINT max_px = (std::max)(UINT(std::lround(h * max_pct / 100.f)), 2u);
         const UINT half_px = (std::max)((max_px + 1u) / 2u, 1u);
         const UINT tile_size = ((half_px - 1u) / 8u + 1u) * 8u;
         const UINT tx = (w + tile_size - 1u) / tile_size;
         const UINT ty = (h + tile_size - 1u) / tile_size;
         const bool full_ok = state.output && state.velocity && state.len_depth && state.scene_linear && state.width == w && state.height == h && state.constants && state.linear_sampler && state.point_sampler;
         if (full_ok && state.tile_h && state.tile_max && state.neighbor_max && state.max_percent == max_pct)
            return true;

         if (full_ok)
         {
            State tiles;
            if (!CreateTiles(device, tiles, tx, ty, h))
               return false;
            state.tile_h = std::move(tiles.tile_h);
            state.tile_h_uav = std::move(tiles.tile_h_uav);
            state.tile_h_srv = std::move(tiles.tile_h_srv);
            state.tile_max = std::move(tiles.tile_max);
            state.tile_max_uav = std::move(tiles.tile_max_uav);
            state.tile_max_srv = std::move(tiles.tile_max_srv);
            state.neighbor_max = std::move(tiles.neighbor_max);
            state.neighbor_max_uav = std::move(tiles.neighbor_max_uav);
            state.neighbor_max_srv = std::move(tiles.neighbor_max_srv);
            state.max_percent = max_pct;
            state.tile_size = tile_size;
            state.tiles_x = tx;
            state.tiles_y = ty;
            return true;
         }

         State fresh;
         fresh.logged_failure = state.logged_failure;
         const UINT srv_uav = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         bool ok = CreateTex2D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, w, h, D3D11_BIND_UNORDERED_ACCESS, fresh.output, nullptr, std::addressof(fresh.output_uav)) &&
                   CreateTex2D(device, DXGI_FORMAT_R16G16_FLOAT, w, h, srv_uav, fresh.velocity, std::addressof(fresh.velocity_srv), std::addressof(fresh.velocity_uav)) &&
                   CreateTex2D(device, DXGI_FORMAT_R16G16_FLOAT, w, h, srv_uav, fresh.len_depth, std::addressof(fresh.len_depth_srv), std::addressof(fresh.len_depth_uav)) &&
                   (CreateTex2D(device, DXGI_FORMAT_R11G11B10_FLOAT, w, h, srv_uav, fresh.scene_linear, std::addressof(fresh.scene_linear_srv), std::addressof(fresh.scene_linear_uav)) ||
                      CreateTex2D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, w, h, srv_uav, fresh.scene_linear, std::addressof(fresh.scene_linear_srv), std::addressof(fresh.scene_linear_uav))) &&
                   CreateTiles(device, fresh, tx, ty, h);
         if (ok)
         {
            const CD3D11_BUFFER_DESC cb_desc(sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER);
            ok = SUCCEEDED(device->CreateBuffer(&cb_desc, nullptr, fresh.constants.put()));
         }
         if (ok)
         {
            D3D11_SAMPLER_DESC sd = {};
            sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
            sd.MaxLOD = D3D11_FLOAT32_MAX;
            ok = SUCCEEDED(device->CreateSamplerState(&sd, fresh.linear_sampler.put()));
            if (ok)
            {
               sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
               ok = SUCCEEDED(device->CreateSamplerState(&sd, fresh.point_sampler.put()));
            }
         }
         if (!ok)
         {
            if (!std::exchange(state.logged_failure, true))
               reshade::log::message(reshade::log::level::warning, "[Q2 Motion Blur] Failed to create motion blur textures");
            return false;
         }
         fresh.width = w;
         fresh.height = h;
         fresh.max_percent = max_pct;
         fresh.tile_size = tile_size;
         fresh.tiles_x = tx;
         fresh.tiles_y = ty;
         state = std::move(fresh);
         return true;
      }

      inline ID3D11ShaderResourceView* EnsureSceneSRV(ID3D11Device* device, State& state, ID3D11Resource* scene, const D3D11_TEXTURE2D_DESC& desc)
      {
         if (state.scene_srv && state.scene_srv_resource.get() == scene)
            return state.scene_srv.get();
         state.scene_srv.reset();
         state.scene_srv_resource.reset();
         if ((desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) == 0 || (desc.BindFlags & D3D11_BIND_UNORDERED_ACCESS) != 0)
            return nullptr;
         ComPtr<ID3D11ShaderResourceView> srv;
         if (FAILED(device->CreateShaderResourceView(scene, nullptr, srv.put())))
            return nullptr;
         state.scene_srv_resource = scene;
         state.scene_srv = std::move(srv);
         return state.scene_srv.get();
      }

      inline bool EnsureSceneCopy(ID3D11Device* device, State& state, UINT w, UINT h)
      {
         if (state.scene_copy && state.scene_copy_srv)
            return true;
         state.scene_copy.reset();
         state.scene_copy_srv.reset();
         return CreateTex2D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, w, h, D3D11_BIND_SHADER_RESOURCE, state.scene_copy, std::addressof(state.scene_copy_srv), nullptr);
      }
   } // namespace Detail

   // cs[0..4] = Velocity, TileMaxH, TileMaxV, NeighborMax, Reconstruction
   inline bool Run(ID3D11Device* device, ID3D11DeviceContext* ctx, const Q2CameraHistory::DeviceState& history, const Q2MotionVectors::State& mv_state, State& state, ID3D11Resource* scene, ID3D11ShaderResourceView* source_srv, ID3D11ComputeShader* const (&cs)[5], uint64_t frame)
   {
      if (!IsActive() || !mv_state.prep_ran_this_frame.load() || g_ran_this_frame.load() || !scene || !cs[0] || !cs[1] || !cs[2] || !cs[3] || !cs[4])
         return false;
      if (ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
         return false;
      if (!mv_state.mv_srv || !mv_state.scene_depth_srv)
         return false;

      ComPtr<ID3D11Texture2D> scene_tex;
      if (FAILED(scene->QueryInterface(scene_tex.put())))
         return false;
      D3D11_TEXTURE2D_DESC scene_desc;
      scene_tex->GetDesc(&scene_desc);
      if (scene_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || scene_desc.SampleDesc.Count != 1 || scene_desc.ArraySize != 1)
         return false;
      if (!Detail::EnsureResources(device, state, scene_desc.Width, scene_desc.Height))
         return false;

      Q2CameraHistory::Camera current, previous;
      if (!Q2CameraHistory::SelectCameras(history, current, previous))
         return false;
      const bool cut = Q2CameraHistory::IsCameraCut(history);
      const float obj_str = cut ? 0.f : (std::clamp)(g_object_strength, 0.f, 4.f);
      const float cam_str = (g_mode == 2 && !cut) ? (std::clamp)(g_camera_strength, 0.f, 2.f) : 0.f;
      if (!g_debug && obj_str <= 0.f && cam_str <= 0.f)
         return false;

      Constants cb = {};
      if (!Q2CameraHistory::BuildReprojection(current, previous, cb.reprojection))
         return false;
      cb.size[0] = state.width;
      cb.size[1] = state.height;
      cb.tile_count[0] = state.tiles_x;
      cb.tile_count[1] = state.tiles_y;
      cb.velocity_scale = (std::clamp)(g_shutter, 0.f, 360.f) / 360.f * GetFrameTimeFactor();
      cb.max_blur_radius = float((std::max)(UINT(std::lround(state.height * state.max_percent / 100.f)), 2u));
      cb.rcp_max_blur_radius = 1.f / cb.max_blur_radius;
      const int sample_count = kSampleCounts[(std::clamp)(g_quality, 0, kQualityCount - 1)];
      cb.loop_count = float((std::clamp)(sample_count / 2, 1, 32));
      cb.tile_size = state.tile_size;
      cb.debug_view = g_debug ? 1u : 0u;
      cb.padding0 = 0u;
      cb.soft_depth_extent = kSoftDepthExtent;
      cb.depth_projection[0] = current.rows[2][2];
      cb.depth_projection[1] = current.rows[3][2];
      cb.depth_projection[2] = current.rows[2][3];
      cb.depth_projection[3] = current.rows[3][3];
      cb.object_strength = obj_str;
      cb.camera_strength = cam_str;
      const UINT ren_w = (mv_state.render_width >= 1) ? mv_state.render_width : state.width;
      const UINT ren_h = (mv_state.render_height >= 1) ? mv_state.render_height : state.height;
      cb.render_size[0] = ren_w;
      cb.render_size[1] = ren_h;
      cb.padding1[0] = (std::memcmp(current.rows, previous.rows, sizeof(current.rows)) != 0) ? 1u : 0u;
      {
         float jx = 0.f, jy = 0.f;
         Q2Jitter::GetJitterPixels(jx, jy);
         cb.jitter_ndc[0] = 2.f * jx / float(ren_w);
         cb.jitter_ndc[1] = -2.f * jy / float(ren_h);
      }
      ctx->UpdateSubresource(state.constants.get(), 0, nullptr, &cb, 0, 0);

      ID3D11ShaderResourceView* scene_srv = source_srv ? source_srv : Detail::EnsureSceneSRV(device, state, scene, scene_desc);
      if (!scene_srv)
      {
         if (!Detail::EnsureSceneCopy(device, state, state.width, state.height))
            return false;
         ctx->CopyResource(state.scene_copy.get(), scene);
         scene_srv = state.scene_copy_srv.get();
      }

      g_ran_this_frame = true;
      ctx->OMSetRenderTargets(0, nullptr, nullptr);
      ID3D11Buffer* const cb_ptr = state.constants.get();
      ID3D11SamplerState* const samplers[2] = {state.linear_sampler.get(), state.point_sampler.get()};
      ctx->CSSetConstantBuffers(0, 1, &cb_ptr);
      ctx->CSSetSamplers(0, 2, samplers);

      auto dispatch = [&](int pass, [[maybe_unused]] const char* name, ID3D11ShaderResourceView* const(&srvs)[6], ID3D11UnorderedAccessView* uav0, ID3D11UnorderedAccessView* uav1, ID3D11UnorderedAccessView* uav2, UINT gx, UINT gy)
      {
         ID3D11UnorderedAccessView* const uavs[3] = {uav0, uav1, uav2};
         const UINT uav_count = uav2 ? 3u : (uav1 ? 2u : 1u);
         ctx->CSSetShader(cs[pass], nullptr, 0);
         ctx->CSSetShaderResources(0, 6, srvs);
         ctx->CSSetUnorderedAccessViews(0, uav_count, uavs, nullptr);
         ctx->Dispatch(gx, gy, 1);
#if DEVELOPMENT
         Trace::CustomDispatch(ctx, name, gx, gy, 1);
#endif
         ID3D11UnorderedAccessView* const null_uavs[3] = {};
         ID3D11ShaderResourceView* const null_srvs[6] = {};
         ctx->CSSetUnorderedAccessViews(0, 3, null_uavs, nullptr);
         ctx->CSSetShaderResources(0, 6, null_srvs);
      };

      const UINT gx = (state.width + 7u) / 8u;
      const UINT gy = (state.height + 7u) / 8u;
      const UINT tgx = (state.tiles_x + 7u) / 8u;
      const UINT tgy = (state.tiles_y + 7u) / 8u;

#if DEVELOPMENT
      const UINT qi = state.q_cursor;
      bool ts_active = false;
      if (Q2SR::g_profile_gpu)
      {
         if (!state.q_disjoint[qi])
         {
            const D3D11_QUERY_DESC dd = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
            const D3D11_QUERY_DESC td = {D3D11_QUERY_TIMESTAMP, 0};
            device->CreateQuery(&dd, state.q_disjoint[qi].put());
            for (int k = 0; k < 7; ++k)
               device->CreateQuery(&td, state.q_ts[qi][k].put());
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
                  UINT64 t[7] = {};
                  bool all_ok = true;
                  for (int k = 0; k < 7; ++k)
                     all_ok = all_ok && (ctx->GetData(state.q_ts[qr][k].get(), &t[k], sizeof(UINT64), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK);
                  if (all_ok)
                  {
                     const auto to_us = [&](UINT64 a, UINT64 b) -> uint32_t
                     {
                        return (b > a) ? uint32_t(double(b - a) * 1e6 / double(dj.Frequency) + 0.5) : 0u;
                     };
                     g_us_p0 = to_us(t[0], t[1]);
                     g_us_p1 = to_us(t[1], t[2]);
                     g_us_p2 = to_us(t[2], t[3]);
                     g_us_p3 = to_us(t[3], t[4]);
                     g_us_p4 = to_us(t[4], t[5]);
                     g_us_copy = to_us(t[5], t[6]);
                     g_us_total = to_us(t[0], t[6]);
                  }
               }
            }
         }
         ts_active = state.q_disjoint[qi] && state.q_ts[qi][6] && !state.q_pending[qi];
         if (ts_active)
         {
            ctx->Begin(state.q_disjoint[qi].get());
            ctx->End(state.q_ts[qi][0].get());
         }
      }
#endif

      dispatch(0, "Q2 Motion Blur Velocity", {mv_state.mv_srv.get(), mv_state.scene_depth_srv.get(), mv_state.viewmodel_mask_srv.get(), nullptr, nullptr, scene_srv}, state.velocity_uav.get(), state.scene_linear_uav.get(), state.len_depth_uav.get(), gx, gy);
#if DEVELOPMENT
      if (ts_active) ctx->End(state.q_ts[qi][1].get());
#endif
      dispatch(1, "Q2 Motion Blur TileMax H", {nullptr, nullptr, nullptr, state.velocity_srv.get(), nullptr, nullptr}, state.tile_h_uav.get(), nullptr, nullptr, tgx, gy);
#if DEVELOPMENT
      if (ts_active) ctx->End(state.q_ts[qi][2].get());
#endif
      dispatch(2, "Q2 Motion Blur TileMax V", {nullptr, nullptr, nullptr, nullptr, state.tile_h_srv.get(), nullptr}, state.tile_max_uav.get(), nullptr, nullptr, tgx, tgy);
#if DEVELOPMENT
      if (ts_active) ctx->End(state.q_ts[qi][3].get());
#endif
      dispatch(3, "Q2 Motion Blur NeighborMax", {nullptr, nullptr, nullptr, nullptr, state.tile_max_srv.get(), nullptr}, state.neighbor_max_uav.get(), nullptr, nullptr, tgx, tgy);
#if DEVELOPMENT
      if (ts_active) ctx->End(state.q_ts[qi][4].get());
#endif
      dispatch(4, "Q2 Motion Blur Reconstruction", {scene_srv, nullptr, state.len_depth_srv.get(), state.velocity_srv.get(), state.neighbor_max_srv.get(), state.scene_linear_srv.get()}, state.output_uav.get(), nullptr, nullptr, gx, gy);
#if DEVELOPMENT
      if (ts_active) ctx->End(state.q_ts[qi][5].get());
#endif

      ctx->CopyResource(scene, state.output.get());
#if DEVELOPMENT
      if (ts_active)
      {
         ctx->End(state.q_ts[qi][6].get());
         ctx->End(state.q_disjoint[qi].get());
         state.q_pending[qi] = true;
         state.q_cursor = (qi + 1u) % State::kQueryRing;
      }
#endif
      g_runs_frame++;
      return true;
   }

   inline void OnPresent(State& state)
   {
      const bool active = IsActive();
      if (state.was_active && !active)
         state.Release();
      state.was_active = active;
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
} // namespace Q2MotionBlur
