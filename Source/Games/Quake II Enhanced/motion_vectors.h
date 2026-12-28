#pragma once

// Upgrades native RT1 to R32G32_FLOAT and prepares render-pixel-space MVs, clean R32F depth, and optional viewmodel mask.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <unordered_set>
#include <utility>

#include "camera_history.h"
#include "jitter.h"

namespace Q2MotionVectors
{
   inline std::atomic<bool> g_requested = false;      // Set at present when SR, MB, or Warp Test needs MVs/depth
   inline std::atomic<bool> g_mask_requested = false; // Set at present when MB needs viewmodel mask
#if DEVELOPMENT
   inline bool g_object_motion_enable = false; // Toggled by MV Warp Test
#endif

   // MCP counters (last finished frame)
   inline uint32_t g_prep_runs_frame = 0, g_prep_runs_last_frame = 0;
   inline uint32_t g_rt1_upgrades_last_frame = 0;
   inline uint32_t g_depth_snapshots_frame = 0, g_depth_snapshots_last_frame = 0;
   inline std::atomic<uint32_t> g_rt1_upgrades = 0;

   inline std::mutex g_rt1_mutex;
   inline std::unordered_set<uint64_t> g_mv_resources;
   inline float g_rt1_clear_color[2] = {0.f, 0.f};
   inline std::atomic<bool> g_rt1_cleared_this_frame = false;
   inline thread_local bool t_upgraded_rt1 = false;

   inline bool IsActive()
   {
      return g_requested.load(std::memory_order_relaxed);
   }

   struct PrepConstants
   {
      Q2CameraHistory::Reprojection reprojection; // 256 bytes
      uint32_t render_size[2];                    // 8
      float jitter_ndc[2];                        // 8
      float clear_color[2];                       // 8
      float viewmodel_max_depth;                  // 4
      uint32_t flags;                             // 4
      uint32_t full_size[2];                      // 8
      uint32_t padding[2];                        // 8
   };
   static_assert(sizeof(PrepConstants) == 304, "MVPrepConstants layout is fixed by Luma_Q2_MVPrep.hlsl");

   struct State
   {
      // Per-frame captured game resources (reset in OnPresent)
      ComPtr<ID3D11Resource> scene_resource;
      ComPtr<ID3D11Resource> rt1_resource;
      ComPtr<ID3D11Resource> depth_resource;
      uint32_t world_draws_seen = 0;
      bool world_depth_saved_this_frame = false;
      float viewmodel_max_depth = 1.f;
      float bound_vp_max_depth = 1.f;
      bool has_bound_vp = false;
      std::atomic<bool> prep_ran_this_frame = false;

      // Cached SRVs of game resources (keyed by raw pointer)
      ComPtr<ID3D11Resource> cached_rt1_res;
      ComPtr<ID3D11ShaderResourceView> cached_rt1_srv;
      ComPtr<ID3D11Resource> cached_depth_res;
      ComPtr<ID3D11ShaderResourceView> cached_depth_srv;

      // World depth snapshot before viewmodel draw/clear
      ComPtr<ID3D11Texture2D> world_depth_snapshot;
      ComPtr<ID3D11ShaderResourceView> world_depth_snapshot_srv;
      UINT snapshot_width = 0, snapshot_height = 0;
      DXGI_FORMAT snapshot_format = DXGI_FORMAT_UNKNOWN;

      // Mod-owned outputs
      ComPtr<ID3D11Texture2D> mv;
      ComPtr<ID3D11UnorderedAccessView> mv_uav;
      ComPtr<ID3D11ShaderResourceView> mv_srv;
      ComPtr<ID3D11Texture2D> scene_depth;
      ComPtr<ID3D11UnorderedAccessView> scene_depth_uav;
      ComPtr<ID3D11ShaderResourceView> scene_depth_srv;
      ComPtr<ID3D11Texture2D> viewmodel_mask;
      ComPtr<ID3D11UnorderedAccessView> viewmodel_mask_uav;
      ComPtr<ID3D11ShaderResourceView> viewmodel_mask_srv;
#if DEVELOPMENT
      ComPtr<ID3D11Texture2D> object_motion;
      ComPtr<ID3D11UnorderedAccessView> object_motion_uav;
      ComPtr<ID3D11ShaderResourceView> object_motion_srv;
#endif
      ComPtr<ID3D11Buffer> constants;
      UINT width = 0, height = 0;
      UINT render_width = 0, render_height = 0;
      bool was_active = false;
      bool logged_failure = false;

      void ReleaseOutputs()
      {
         cached_rt1_srv.reset();
         cached_rt1_res.reset();
         cached_depth_srv.reset();
         cached_depth_res.reset();
         world_depth_snapshot_srv.reset();
         world_depth_snapshot.reset();
         snapshot_width = snapshot_height = 0;
         snapshot_format = DXGI_FORMAT_UNKNOWN;
         mv_srv.reset();
         mv_uav.reset();
         mv.reset();
         scene_depth_srv.reset();
         scene_depth_uav.reset();
         scene_depth.reset();
         viewmodel_mask_srv.reset();
         viewmodel_mask_uav.reset();
         viewmodel_mask.reset();
#if DEVELOPMENT
         object_motion_srv.reset();
         object_motion_uav.reset();
         object_motion.reset();
#endif
         constants.reset();
         width = height = 0;
         render_width = render_height = 0;
      }

      void ReleaseAll()
      {
         scene_resource.reset();
         rt1_resource.reset();
         depth_resource.reset();
         ReleaseOutputs();
      }
   };

   namespace Detail
   {
      inline DXGI_FORMAT DepthSRVFormat(DXGI_FORMAT tex_format)
      {
         switch (tex_format)
         {
         case DXGI_FORMAT_R24G8_TYPELESS:
         case DXGI_FORMAT_D24_UNORM_S8_UINT:
            return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
         case DXGI_FORMAT_R32_TYPELESS:
         case DXGI_FORMAT_D32_FLOAT:
         case DXGI_FORMAT_R32_FLOAT:
            return DXGI_FORMAT_R32_FLOAT;
         case DXGI_FORMAT_R32G8X24_TYPELESS:
         case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
         default:
            return DXGI_FORMAT_UNKNOWN;
         }
      }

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

      inline bool EnsureWorldDepthSnapshot(ID3D11Device* device, State& state, ID3D11Resource* depth_res)
      {
         ComPtr<ID3D11Texture2D> depth_tex;
         if (FAILED(depth_res->QueryInterface(depth_tex.put())))
            return false;
         D3D11_TEXTURE2D_DESC desc;
         depth_tex->GetDesc(&desc);
         const DXGI_FORMAT srv_fmt = DepthSRVFormat(desc.Format);
         if (srv_fmt == DXGI_FORMAT_UNKNOWN || desc.SampleDesc.Count != 1 || desc.ArraySize != 1)
            return false;

         if (state.world_depth_snapshot && state.world_depth_snapshot_srv &&
             state.snapshot_width == desc.Width && state.snapshot_height == desc.Height && state.snapshot_format == desc.Format)
            return true;

         state.world_depth_snapshot_srv.reset();
         state.world_depth_snapshot.reset();
         D3D11_TEXTURE2D_DESC snap_desc = desc;
         snap_desc.MipLevels = 1;
         snap_desc.ArraySize = 1;
         snap_desc.SampleDesc.Count = 1;
         snap_desc.SampleDesc.Quality = 0;
         snap_desc.Usage = D3D11_USAGE_DEFAULT;
         snap_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
         snap_desc.CPUAccessFlags = 0;
         snap_desc.MiscFlags = 0;
         D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
         srv_desc.Format = srv_fmt;
         srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
         srv_desc.Texture2D.MipLevels = 1;

         ComPtr<ID3D11Texture2D> tex;
         ComPtr<ID3D11ShaderResourceView> srv;
         if (FAILED(device->CreateTexture2D(&snap_desc, nullptr, tex.put())) ||
             FAILED(device->CreateShaderResourceView(tex.get(), &srv_desc, srv.put())))
            return false;
         state.world_depth_snapshot = std::move(tex);
         state.world_depth_snapshot_srv = std::move(srv);
         state.snapshot_width = desc.Width;
         state.snapshot_height = desc.Height;
         state.snapshot_format = desc.Format;
         return true;
      }

      inline ID3D11ShaderResourceView* EnsureRT1SRV(ID3D11Device* device, State& state, ID3D11Resource* rt1_res)
      {
         if (!rt1_res)
            return nullptr;
         if (state.cached_rt1_res.get() == rt1_res && state.cached_rt1_srv)
            return state.cached_rt1_srv.get();
         state.cached_rt1_srv.reset();
         state.cached_rt1_res.reset();
         ComPtr<ID3D11Texture2D> tex;
         if (FAILED(rt1_res->QueryInterface(tex.put())))
            return nullptr;
         D3D11_TEXTURE2D_DESC desc;
         tex->GetDesc(&desc);
         if ((desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) == 0 || desc.SampleDesc.Count != 1)
            return nullptr;
         ComPtr<ID3D11ShaderResourceView> srv;
         if (FAILED(device->CreateShaderResourceView(rt1_res, nullptr, srv.put())))
            return nullptr;
         state.cached_rt1_res = rt1_res;
         state.cached_rt1_srv = std::move(srv);
         return state.cached_rt1_srv.get();
      }

      inline ID3D11ShaderResourceView* EnsureDepthSRV(ID3D11Device* device, State& state, ID3D11Resource* depth_res)
      {
         if (!depth_res)
            return nullptr;
         if (state.cached_depth_res.get() == depth_res && state.cached_depth_srv)
            return state.cached_depth_srv.get();
         state.cached_depth_srv.reset();
         state.cached_depth_res.reset();
         ComPtr<ID3D11Texture2D> tex;
         if (FAILED(depth_res->QueryInterface(tex.put())))
            return nullptr;
         D3D11_TEXTURE2D_DESC desc;
         tex->GetDesc(&desc);
         const DXGI_FORMAT srv_fmt = DepthSRVFormat(desc.Format);
         if (srv_fmt == DXGI_FORMAT_UNKNOWN || (desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) == 0 || desc.SampleDesc.Count != 1)
            return nullptr;
         D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
         srv_desc.Format = srv_fmt;
         srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
         srv_desc.Texture2D.MipLevels = 1;
         ComPtr<ID3D11ShaderResourceView> srv;
         if (FAILED(device->CreateShaderResourceView(depth_res, &srv_desc, srv.put())))
            return nullptr;
         state.cached_depth_res = depth_res;
         state.cached_depth_srv = std::move(srv);
         return state.cached_depth_srv.get();
      }

      inline bool EnsureOutputs(ID3D11Device* device, State& state, UINT w, UINT h, bool need_mask, bool need_object_motion)
      {
         const UINT srv_uav = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         if (!state.mv || !state.scene_depth || !state.constants || state.width != w || state.height != h)
         {
            state.mv_srv.reset();
            state.mv_uav.reset();
            state.mv.reset();
            state.scene_depth_srv.reset();
            state.scene_depth_uav.reset();
            state.scene_depth.reset();
            state.viewmodel_mask_srv.reset();
            state.viewmodel_mask_uav.reset();
            state.viewmodel_mask.reset();
#if DEVELOPMENT
            state.object_motion_srv.reset();
            state.object_motion_uav.reset();
            state.object_motion.reset();
#endif
            state.constants.reset();
            const CD3D11_BUFFER_DESC cb_desc(sizeof(PrepConstants), D3D11_BIND_CONSTANT_BUFFER);
            if (!CreateTex2D(device, DXGI_FORMAT_R16G16_FLOAT, w, h, srv_uav, state.mv, std::addressof(state.mv_srv), std::addressof(state.mv_uav)) ||
                !CreateTex2D(device, DXGI_FORMAT_R32_FLOAT, w, h, srv_uav, state.scene_depth, std::addressof(state.scene_depth_srv), std::addressof(state.scene_depth_uav)) ||
                FAILED(device->CreateBuffer(&cb_desc, nullptr, state.constants.put())))
            {
               if (!std::exchange(state.logged_failure, true))
                  reshade::log::message(reshade::log::level::warning, "[Q2 MV] Failed to create MV/Depth prep textures");
               return false;
            }
            state.width = w;
            state.height = h;
         }
         if (need_mask && !state.viewmodel_mask)
         {
            if (!CreateTex2D(device, DXGI_FORMAT_R8_UNORM, w, h, srv_uav, state.viewmodel_mask, std::addressof(state.viewmodel_mask_srv), std::addressof(state.viewmodel_mask_uav)))
            {
               state.viewmodel_mask_srv.reset();
               state.viewmodel_mask_uav.reset();
               state.viewmodel_mask.reset();
            }
         }
#if DEVELOPMENT
         if (need_object_motion && !state.object_motion)
         {
            if (!CreateTex2D(device, DXGI_FORMAT_R16_FLOAT, w, h, srv_uav, state.object_motion, std::addressof(state.object_motion_srv), std::addressof(state.object_motion_uav)))
            {
               state.object_motion_srv.reset();
               state.object_motion_uav.reset();
               state.object_motion.reset();
            }
         }
#else
         (void)need_object_motion;
#endif
         return true;
      }

      inline bool IsRT1Upgraded(uint64_t handle)
      {
         const std::lock_guard lock(g_rt1_mutex);
         return g_mv_resources.contains(handle);
      }
   } // namespace Detail

   inline bool OnCreateResource(reshade::api::device* device, reshade::api::resource_desc& desc, reshade::api::subresource_data* initial_data, reshade::api::resource_usage /*initial_state*/)
   {
      t_upgraded_rt1 = false;
      if (!device || device->get_api() != reshade::api::device_api::d3d11)
         return false;
      if (initial_data != nullptr)
         return false;
      if (desc.type != reshade::api::resource_type::texture_2d)
         return false;
      if (desc.texture.format != reshade::api::format::r16g16_float)
         return false;
      if ((desc.usage & reshade::api::resource_usage::render_target) == 0)
         return false;
      if ((desc.usage & reshade::api::resource_usage::unordered_access) != 0)
         return false;
      if ((desc.flags & reshade::api::resource_flags::shared) != 0)
         return false;
      if (desc.texture.levels != 1 || desc.texture.samples != 1 || desc.texture.depth_or_layers != 1)
         return false;
      if (desc.texture.width < 256 || desc.texture.height < 256)
         return false;

      desc.texture.format = reshade::api::format::r32g32_float;
      t_upgraded_rt1 = true;
      return true;
   }

   inline void OnInitResource(reshade::api::device* device, const reshade::api::resource_desc& desc, const reshade::api::subresource_data* /*initial_data*/, reshade::api::resource_usage /*initial_state*/, reshade::api::resource resource)
   {
      const bool upgraded = std::exchange(t_upgraded_rt1, false);
      if (!upgraded || device->get_api() != reshade::api::device_api::d3d11 || resource.handle == 0)
         return;
      if (desc.type == reshade::api::resource_type::texture_2d &&
          desc.texture.format == reshade::api::format::r32g32_float)
      {
         const std::lock_guard lock(g_rt1_mutex);
         if (g_mv_resources.insert(resource.handle).second)
            g_rt1_upgrades++;
      }
   }

   inline bool OnCreateResourceView(reshade::api::device* device, reshade::api::resource resource, reshade::api::resource_usage /*usage_type*/, reshade::api::resource_view_desc& desc)
   {
      if (device->get_api() != reshade::api::device_api::d3d11 || resource.handle == 0)
         return false;
      if (desc.format == reshade::api::format::r16g16_float && Detail::IsRT1Upgraded(resource.handle))
      {
         desc.format = reshade::api::format::r32g32_float;
         return true;
      }
      return false;
   }

   inline void OnDestroyResource(reshade::api::device* /*device*/, reshade::api::resource resource)
   {
      if (resource.handle == 0)
         return;
      const std::lock_guard lock(g_rt1_mutex);
      g_mv_resources.erase(resource.handle);
   }

   inline bool OnClearRenderTargetView(reshade::api::command_list* cmd_list, reshade::api::resource_view rtv, const float color[4], uint32_t /*rect_count*/, const reshade::api::rect* /*rects*/)
   {
      if (!color || !cmd_list || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11)
         return false;
      const reshade::api::resource res = cmd_list->get_device()->get_resource_from_view(rtv);
      if (res.handle != 0 && Detail::IsRT1Upgraded(res.handle))
      {
         const std::lock_guard lock(g_rt1_mutex);
         g_rt1_clear_color[0] = color[0];
         g_rt1_clear_color[1] = color[1];
         g_rt1_cleared_this_frame = true;
      }
      return false;
   }

   inline void OnClearDepthStencilView(reshade::api::command_list* cmd_list, reshade::api::resource_view dsv, const float* depth, State& state)
   {
      if (!depth || !IsActive() || !cmd_list || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d11)
         return;
      if (state.world_draws_seen == 0 || state.world_depth_saved_this_frame || !state.depth_resource)
         return;
      const reshade::api::resource res = cmd_list->get_device()->get_resource_from_view(dsv);
      if (res.handle != uint64_t(uintptr_t(state.depth_resource.get())))
         return;
      auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
      if (!ctx || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
         return;
      ID3D11Device* dev = nullptr;
      ctx->GetDevice(&dev);
      if (!dev)
         return;
      const bool ok = Detail::EnsureWorldDepthSnapshot(dev, state, state.depth_resource.get());
      dev->Release();
      if (ok)
      {
         ctx->CopyResource(state.world_depth_snapshot.get(), state.depth_resource.get());
         state.world_depth_saved_this_frame = true;
         state.viewmodel_max_depth = 1.f;
         g_depth_snapshots_frame++;
      }
   }

   inline void OnGeometryDraw(ID3D11Device* device, ID3D11DeviceContext* ctx, State& state, ID3D11RenderTargetView* rtv0, ID3D11RenderTargetView* rtv1, ID3D11DepthStencilView* dsv)
   {
      if (rtv0 && !state.scene_resource)
         rtv0->GetResource(state.scene_resource.put());
      if (rtv1 && !state.rt1_resource)
         rtv1->GetResource(state.rt1_resource.put());
      if (dsv && !state.depth_resource)
         dsv->GetResource(state.depth_resource.put());

      // Detect Quake RF_DEPTHHACK viewmodel viewport (MaxDepth < 0.999) and snapshot world depth once before it draws.
      if (state.world_draws_seen > 0 && !state.world_depth_saved_this_frame && state.depth_resource && IsActive() && ctx->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE)
      {
         float vp_max_depth = state.bound_vp_max_depth;
         if (!state.has_bound_vp)
         {
            UINT vp_count = 1;
            D3D11_VIEWPORT vp = {};
            ctx->RSGetViewports(&vp_count, &vp);
            vp_max_depth = (vp_count >= 1) ? vp.MaxDepth : 1.f;
         }
         if (vp_max_depth < 0.999f)
         {
            if (Detail::EnsureWorldDepthSnapshot(device, state, state.depth_resource.get()))
            {
               ctx->CopyResource(state.world_depth_snapshot.get(), state.depth_resource.get());
               state.world_depth_saved_this_frame = true;
               state.viewmodel_max_depth = vp_max_depth;
               g_depth_snapshots_frame++;
            }
         }
      }
      state.world_draws_seen++;
   }

   // Runs Luma_Q2_MVPrep.hlsl once per frame. Caller manages DrawStateStack cache/restore.
   inline bool RunPrep(ID3D11Device* device, ID3D11DeviceContext* ctx, const Q2CameraHistory::DeviceState& history, State& state, ID3D11ComputeShader* cs)
   {
      if (!IsActive() || state.prep_ran_this_frame.load() || !cs || !state.depth_resource)
         return false;
      if (ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
         return false;

      ComPtr<ID3D11Texture2D> depth_tex;
      if (FAILED(state.depth_resource->QueryInterface(depth_tex.put())))
         return false;
      D3D11_TEXTURE2D_DESC depth_desc;
      depth_tex->GetDesc(&depth_desc);
      if (depth_desc.Width < 1 || depth_desc.Height < 1 || depth_desc.SampleDesc.Count != 1)
         return false;

      const bool need_mask = g_mask_requested.load(std::memory_order_relaxed);
#if DEVELOPMENT
      const bool need_obj_motion = g_object_motion_enable;
#else
      const bool need_obj_motion = false;
#endif
      if (!Detail::EnsureOutputs(device, state, depth_desc.Width, depth_desc.Height, need_mask, need_obj_motion))
         return false;

      ID3D11ShaderResourceView* const depth_srv = Detail::EnsureDepthSRV(device, state, state.depth_resource.get());
      if (!depth_srv)
      {
         if (!std::exchange(state.logged_failure, true))
         {
            reshade::log::message(reshade::log::level::warning,
               std::format("[Q2 MV] EnsureDepthSRV failed (fmt={}, bind=0x{:X}, samples={}, {}x{})",
                  int(depth_desc.Format), depth_desc.BindFlags, depth_desc.SampleDesc.Count, depth_desc.Width, depth_desc.Height)
                  .c_str());
         }
         return false;
      }
      ID3D11ShaderResourceView* const rt1_srv = Detail::EnsureRT1SRV(device, state, state.rt1_resource.get());

      float scale_x = 1.f, scale_y = 1.f;
      {
         const std::lock_guard lock(history.mutex);
         scale_x = history.render_scale_x;
         scale_y = history.render_scale_y;
      }
      const UINT render_w = (std::clamp)(UINT(std::lrintf(float(depth_desc.Width) * scale_x)), 1u, depth_desc.Width);
      const UINT render_h = (std::clamp)(UINT(std::lrintf(float(depth_desc.Height) * scale_y)), 1u, depth_desc.Height);
      state.render_width = render_w;
      state.render_height = render_h;

      PrepConstants cb = {};
      Q2CameraHistory::Camera cur_cam, prev_cam;
      const bool has_cam = Q2CameraHistory::SelectCameras(history, cur_cam, prev_cam);
      const bool is_cut = has_cam ? Q2CameraHistory::IsCameraCut(history) : false;
      if (has_cam)
         Q2CameraHistory::BuildReprojection(cur_cam, prev_cam, cb.reprojection);

      cb.render_size[0] = render_w;
      cb.render_size[1] = render_h;
      cb.full_size[0] = depth_desc.Width;
      cb.full_size[1] = depth_desc.Height;
      {
         float jx = 0.f, jy = 0.f;
         Q2Jitter::GetJitterPixels(jx, jy);
         cb.jitter_ndc[0] = 2.f * jx / float(render_w);
         cb.jitter_ndc[1] = -2.f * jy / float(render_h);
      }
      {
         const std::lock_guard lock(g_rt1_mutex);
         cb.clear_color[0] = g_rt1_clear_color[0];
         cb.clear_color[1] = g_rt1_clear_color[1];
      }
      cb.viewmodel_max_depth = state.viewmodel_max_depth;

      const bool has_zero_clear = g_rt1_cleared_this_frame.load() && std::abs(cb.clear_color[0]) < 1e-4f && std::abs(cb.clear_color[1]) < 1e-4f;
      const bool has_snapshot = state.world_depth_saved_this_frame && state.world_depth_snapshot_srv != nullptr;
      uint32_t flags = 0;
      if (has_zero_clear) flags |= 1u;
      if (has_snapshot) flags |= 2u;
      if (need_mask && state.viewmodel_mask_uav) flags |= 4u;
#if DEVELOPMENT
      if (need_obj_motion && state.object_motion_uav) flags |= 8u;
#endif
      if (is_cut) flags |= 16u;
      if (!rt1_srv) flags |= 32u;
      cb.flags = flags;

      ctx->UpdateSubresource(state.constants.get(), 0, nullptr, &cb, 0, 0);

      ctx->OMSetRenderTargets(0, nullptr, nullptr);
      ID3D11ShaderResourceView* const srvs[3] = {rt1_srv, depth_srv, has_snapshot ? state.world_depth_snapshot_srv.get() : nullptr};
      ID3D11UnorderedAccessView* const uavs[4] = {
         state.mv_uav.get(),
         state.scene_depth_uav.get(),
         (flags & 4u) ? state.viewmodel_mask_uav.get() : nullptr,
#if DEVELOPMENT
         (flags & 8u) ? state.object_motion_uav.get() : nullptr,
#else
         nullptr,
#endif
      };
      ID3D11Buffer* const cb_ptr = state.constants.get();
      ctx->CSSetShader(cs, nullptr, 0);
      ctx->CSSetConstantBuffers(0, 1, &cb_ptr);
      ctx->CSSetShaderResources(0, 3, srvs);
      ctx->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
      const UINT gx = (render_w + 7) / 8;
      const UINT gy = (render_h + 7) / 8;
      ctx->Dispatch(gx, gy, 1);
#if DEVELOPMENT
      Trace::CustomDispatch(ctx, "Q2 MV Prep", gx, gy, 1);
#endif
      ID3D11UnorderedAccessView* const null_uavs[4] = {};
      ID3D11ShaderResourceView* const null_srvs[3] = {};
      ctx->CSSetUnorderedAccessViews(0, 4, null_uavs, nullptr);
      ctx->CSSetShaderResources(0, 3, null_srvs);

      state.prep_ran_this_frame = true;
      g_prep_runs_frame++;
      return true;
   }

   inline void OnPresent(State& state)
   {
      const bool active = IsActive();
      if (state.was_active && !active)
         state.ReleaseAll();
      state.was_active = active;

      g_prep_runs_last_frame = std::exchange(g_prep_runs_frame, 0);
      g_rt1_upgrades_last_frame = g_rt1_upgrades.load(std::memory_order_relaxed);
      g_depth_snapshots_last_frame = std::exchange(g_depth_snapshots_frame, 0);
      g_rt1_cleared_this_frame = false;

      state.scene_resource.reset();
      state.rt1_resource.reset();
      state.depth_resource.reset();
      state.world_draws_seen = 0;
      state.world_depth_saved_this_frame = false;
      state.viewmodel_max_depth = 1.f;
      state.prep_ran_this_frame = false;
   }

   inline void RegisterEvents()
   {
      reshade::register_event<reshade::addon_event::create_resource>(OnCreateResource);
      reshade::register_event<reshade::addon_event::init_resource>(OnInitResource);
      reshade::register_event<reshade::addon_event::create_resource_view>(OnCreateResourceView);
      reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
      reshade::register_event<reshade::addon_event::clear_render_target_view>(OnClearRenderTargetView);
   }

   inline void UnregisterEvents()
   {
      reshade::unregister_event<reshade::addon_event::create_resource>(OnCreateResource);
      reshade::unregister_event<reshade::addon_event::init_resource>(OnInitResource);
      reshade::unregister_event<reshade::addon_event::create_resource_view>(OnCreateResourceView);
      reshade::unregister_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
      reshade::unregister_event<reshade::addon_event::clear_render_target_view>(OnClearRenderTargetView);
   }
} // namespace Q2MotionVectors
