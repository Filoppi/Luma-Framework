#pragma once

// Full-scene depth composite: saves world depth before the view-model clear and patches view-model depth back in (see Luma_SS2_SceneDepth.hlsl).

#include <atomic>

namespace SS2SceneDepth
{
   inline std::atomic<bool> g_requested = false;
   inline std::atomic<bool> g_mask_requested = false;
   inline bool g_toggle = false;
   inline uint32_t g_saved_frame = 0, g_saved_last_frame = 0;
   inline uint32_t g_composited_frame = 0, g_composited_last_frame = 0;

   inline std::atomic<bool> g_saved_this_frame = false;
   inline std::atomic<bool> g_composited_this_frame = false;
   inline std::atomic<bool> g_mask_written_this_frame = false;

   inline bool IsEnabled()
   {
      return g_requested.load(std::memory_order_relaxed) || g_toggle;
   }

   struct Constants
   {
      float view_model_projection[4]; // Pass 1 z/w projection terms (A, B, C, D)
      float world_projection[4];      // Pass 0
      uint32_t size[2];
      uint32_t has_world;
      uint32_t convert;
      uint32_t write_mask;
      uint32_t pad[3];
   };
   static_assert(sizeof(Constants) == 64, "b0 layout is fixed by the shader");

   struct State
   {
      ComPtr<ID3D11Texture2D> world_depth;
      ComPtr<ID3D11ShaderResourceView> world_depth_srv;
      ComPtr<ID3D11UnorderedAccessView> world_depth_uav;
      ComPtr<ID3D11Texture2D> view_model_mask;
      ComPtr<ID3D11UnorderedAccessView> view_model_mask_uav;
      ComPtr<ID3D11ShaderResourceView> view_model_mask_srv;
      ComPtr<ID3D11Resource> depth_resource;
      ComPtr<ID3D11ShaderResourceView> depth_srv;
      ComPtr<ID3D11Buffer> constants;
      UINT world_width = 0, world_height = 0;
      DXGI_FORMAT world_format = DXGI_FORMAT_UNKNOWN;
      UINT scene_width = 0, scene_height = 0;
      bool logged_failure = false;
      bool logged_mask_failure = false;

      void Release()
      {
         *this = State();
      }
   };

   namespace Detail
   {
      inline void Log(reshade::log::level level, const std::string& message)
      {
         reshade::log::message(level, ("System Shock 2 scene depth: " + message).c_str());
      }

      inline ID3D11ShaderResourceView* EnsureDepthSRV(ID3D11Device* native_device, State& state, ID3D11Resource* resource)
      {
         if (state.depth_srv && state.depth_resource.get() == resource)
            return state.depth_srv.get();
         state.depth_srv.reset();
         state.depth_resource.reset();
         ComPtr<ID3D11ShaderResourceView> srv;
         const CD3D11_SHADER_RESOURCE_VIEW_DESC srv_desc(D3D11_SRV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R32_FLOAT, 0, 1);
         if (FAILED(native_device->CreateShaderResourceView(resource, &srv_desc, srv.put())))
         {
            if (!std::exchange(state.logged_failure, true))
               Log(reshade::log::level::warning, "the scene depth can't be read as R32_FLOAT, composite off");
            return nullptr;
         }
         state.depth_resource = resource;
         state.depth_srv = std::move(srv);
         return state.depth_srv.get();
      }

      inline bool EnsureWorldDepth(ID3D11Device* native_device, State& state, const D3D11_TEXTURE2D_DESC& desc)
      {
         if (state.world_depth && state.world_width == desc.Width && state.world_height == desc.Height && state.world_format == desc.Format)
            return true;
         state.world_depth_uav.reset();
         state.world_depth_srv.reset();
         state.world_depth.reset();
         D3D11_TEXTURE2D_DESC world_desc = desc;
         // Promote R32-family formats to typed R32_FLOAT so upscalers can create views from the resource format directly.
         if (desc.Format == DXGI_FORMAT_R32_TYPELESS || desc.Format == DXGI_FORMAT_D32_FLOAT || desc.Format == DXGI_FORMAT_R32_FLOAT)
            world_desc.Format = DXGI_FORMAT_R32_FLOAT;
         world_desc.MipLevels = 1;
         world_desc.Usage = D3D11_USAGE_DEFAULT;
         world_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
         world_desc.CPUAccessFlags = 0;
         world_desc.MiscFlags = 0;
         const CD3D11_SHADER_RESOURCE_VIEW_DESC srv_desc(D3D11_SRV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R32_FLOAT, 0, 1);
         const CD3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc(D3D11_UAV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R32_FLOAT);
         if (FAILED(native_device->CreateTexture2D(&world_desc, nullptr, state.world_depth.put())) || FAILED(native_device->CreateShaderResourceView(state.world_depth.get(), &srv_desc, state.world_depth_srv.put())) || FAILED(native_device->CreateUnorderedAccessView(state.world_depth.get(), &uav_desc, state.world_depth_uav.put())))
         {
            state.world_depth_uav.reset();
            state.world_depth_srv.reset();
            state.world_depth.reset();
            if (!std::exchange(state.logged_failure, true))
               Log(reshade::log::level::warning, "can't create the world depth texture");
            return false;
         }
         state.world_width = desc.Width;
         state.world_height = desc.Height;
         state.world_format = desc.Format;
         return true;
      }
   } // namespace Detail

   inline bool SaveWorldDepth(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, State& state, ID3D11DepthStencilView* dsv)
   {
      if (!IsEnabled() || !dsv)
         return false;

      ComPtr<ID3D11Resource> resource;
      dsv->GetResource(resource.put());
      ComPtr<ID3D11Texture2D> texture;
      if (!resource || FAILED(resource->QueryInterface(texture.put())))
         return false;
      D3D11_TEXTURE2D_DESC desc;
      texture->GetDesc(&desc);
      if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1)
         return false;

      if (!Detail::EnsureWorldDepth(native_device, state, desc))
         return false;

      native_device_context->CopyResource(state.world_depth.get(), texture.get());
      g_saved_this_frame = true;
      g_saved_frame++;
      return true;
   }

   inline bool Composite(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, SS2MotionHistory::DeviceState& history, State& state, ID3D11ComputeShader* cs, ID3D11DepthStencilView* dsv)
   {
      if (!IsEnabled() || !cs || !dsv || g_composited_this_frame.load())
         return false;

      ComPtr<ID3D11Resource> resource;
      dsv->GetResource(resource.put());
      ComPtr<ID3D11Texture2D> texture;
      if (!resource || FAILED(resource->QueryInterface(texture.put())))
         return false;
      D3D11_TEXTURE2D_DESC desc;
      texture->GetDesc(&desc);
      if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1)
         return false;

      ID3D11ShaderResourceView* const depth_srv = Detail::EnsureDepthSRV(native_device, state, resource.get());
      if (!depth_srv)
         return false;

      if (!Detail::EnsureWorldDepth(native_device, state, desc))
         return false;
      if (state.scene_width != desc.Width || state.scene_height != desc.Height)
      {
         state.view_model_mask_srv.reset();
         state.view_model_mask_uav.reset();
         state.view_model_mask.reset();
         state.scene_width = desc.Width;
         state.scene_height = desc.Height;
         state.logged_mask_failure = false;
      }
      const bool want_mask = g_mask_requested.load(std::memory_order_relaxed);
      if (want_mask && !state.view_model_mask && !state.logged_mask_failure)
      {
         const CD3D11_TEXTURE2D_DESC mask_desc(DXGI_FORMAT_R8_UNORM, desc.Width, desc.Height, 1, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
         if (FAILED(native_device->CreateTexture2D(&mask_desc, nullptr, state.view_model_mask.put())) || FAILED(native_device->CreateUnorderedAccessView(state.view_model_mask.get(), nullptr, state.view_model_mask_uav.put())) || FAILED(native_device->CreateShaderResourceView(state.view_model_mask.get(), nullptr, state.view_model_mask_srv.put())))
         {
            state.view_model_mask_srv.reset();
            state.view_model_mask_uav.reset();
            state.view_model_mask.reset();
            state.logged_mask_failure = true;
            Detail::Log(reshade::log::level::warning, "can't create the view model mask texture");
         }
      }
      const bool write_mask = want_mask && state.view_model_mask_uav;
      if (!state.constants)
      {
         const CD3D11_BUFFER_DESC constants_desc(sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER);
         if (FAILED(native_device->CreateBuffer(&constants_desc, nullptr, state.constants.put())))
            return false;
      }

      SS2MotionHistory::Camera world_camera, view_model_camera;
      {
         const std::lock_guard lock(history.mutex);
         world_camera = history.pass_current[0];
         view_model_camera = history.pass_current[1];
      }

      const bool has_world = g_saved_this_frame.load() && state.world_depth_srv && state.world_width == desc.Width && state.world_height == desc.Height;
      Constants constants = {};
      constants.size[0] = desc.Width;
      constants.size[1] = desc.Height;
      constants.has_world = has_world ? 1 : 0;
      constants.convert = has_world && world_camera.valid && view_model_camera.valid ? 1 : 0;
      constants.write_mask = write_mask ? 1 : 0;
      if (constants.convert)
      {
         constants.world_projection[0] = world_camera.rows[2][2];
         constants.world_projection[1] = world_camera.rows[3][2];
         constants.world_projection[2] = world_camera.rows[2][3];
         constants.world_projection[3] = world_camera.rows[3][3];
         constants.view_model_projection[0] = view_model_camera.rows[2][2];
         constants.view_model_projection[1] = view_model_camera.rows[3][2];
         constants.view_model_projection[2] = view_model_camera.rows[2][3];
         constants.view_model_projection[3] = view_model_camera.rows[3][3];
      }
      native_device_context->UpdateSubresource(state.constants.get(), 0, nullptr, &constants, 0, 0);

      if (!has_world)
         native_device_context->CopyResource(state.world_depth.get(), texture.get());

      if (has_world || write_mask)
      {
         native_device_context->OMSetRenderTargets(0, nullptr, nullptr);
         ID3D11UnorderedAccessView* const uavs[2] = {state.world_depth_uav.get(), write_mask ? state.view_model_mask_uav.get() : nullptr};
         ID3D11Buffer* const constants_buffer = state.constants.get();
         native_device_context->CSSetShader(cs, nullptr, 0);
         native_device_context->CSSetShaderResources(0, 1, &depth_srv);
         native_device_context->CSSetConstantBuffers(0, 1, &constants_buffer);
         native_device_context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
         const UINT groups_x = (desc.Width + 8 - 1) / 8;
         const UINT groups_y = (desc.Height + 8 - 1) / 8;
         native_device_context->Dispatch(groups_x, groups_y, 1);
#if DEVELOPMENT
         Trace::CustomDispatch(native_device_context, "SS2 Scene Depth", groups_x, groups_y, 1);
#endif
         ID3D11UnorderedAccessView* const null_uavs[2] = {nullptr, nullptr};
         native_device_context->CSSetUnorderedAccessViews(0, 2, null_uavs, nullptr);
         ID3D11ShaderResourceView* const null_srv = nullptr;
         native_device_context->CSSetShaderResources(0, 1, &null_srv);
      }
      g_mask_written_this_frame = write_mask;
      g_composited_this_frame = true;
      g_composited_frame++;
      return true;
   }

   inline ID3D11ShaderResourceView* GetSceneDepthSRV(const State& state)
   {
      return g_composited_this_frame.load() ? state.world_depth_srv.get() : nullptr;
   }

   inline ID3D11ShaderResourceView* GetViewModelMaskSRV(const State& state)
   {
      return g_composited_this_frame.load() && g_mask_written_this_frame.load() ? state.view_model_mask_srv.get() : nullptr;
   }

   inline void OnPresent(State& state)
   {
      static bool was_enabled = false;
      const bool enabled = IsEnabled();
      if (was_enabled && !enabled)
         state.Release();
      was_enabled = enabled;
      g_saved_last_frame = std::exchange(g_saved_frame, 0);
      g_composited_last_frame = std::exchange(g_composited_frame, 0);
      g_saved_this_frame = false;
      g_composited_this_frame = false;
      g_mask_written_this_frame = false;
   }
} // namespace SS2SceneDepth
