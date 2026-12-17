#pragma once

// Full scene depth for a future upscaler. The game clears the scene depth mid frame, before drawing the first person view model (the hand and held item),
// so by the end of the frame the depth buffer only holds the view model. Two steps (see "Luma_SS2_SceneDepth.hlsl"):
// - Right before the mid frame clear (pass 0 -> 1): the world depth is copied to a mod texture.
// - Right before the bloom prefilter: the composite. Pixels the view model wrote (depth < 1) are converted from the view model's projection (pass 1) to the world's
//   (pass 0) along the same view space z, every other pixel takes the saved world depth. Without a mid frame clear this frame, the current depth is copied as is.
// Runs only when "g_requested" (set by the consumers) or the DEVELOPMENT toggle "Scene Depth Composite" asks for it.
//
// Threading: everything here runs on the thread of the events that call it; no mutex is held across a D3D call (the cameras are copied out first).

#include <atomic>

namespace SS2SceneDepth
{
   inline bool g_requested = false; // Set by the consumers of the scene depth
#if DEVELOPMENT
   inline bool g_toggle = true; // "Scene Depth Composite"
#else
   inline bool g_toggle = false;
#endif
   // The "depth.*" counters (MCP): the last finished frame's values
   inline uint32_t g_saved_frame = 0, g_saved_last_frame = 0;
   inline uint32_t g_composited_frame = 0, g_composited_last_frame = 0;

   // Set by the steps (any thread), reset at present
   inline std::atomic<bool> g_saved_this_frame = false;
   inline std::atomic<bool> g_composited_this_frame = false;

   inline bool IsEnabled() { return g_requested || g_toggle; }

   // b0 as the shader reads it
   struct Constants
   {
      float view_model_projection[4]; // Pass 1: z row's z and w (projection rows 2 and 3): A, B, C, D of z_clip = A * z + B, w_clip = C * z + D
      float world_projection[4];      // Pass 0
      uint32_t size[2];
      uint32_t has_world;             // The saved world depth is valid this frame
      uint32_t convert;               // Both cameras are known
   };
   static_assert(sizeof(Constants) == 48, "b0 layout is fixed by the shader");

   struct State
   {
      ComPtr<ID3D11Texture2D> world_depth; // The scene depth as it was before the mid frame clear
      ComPtr<ID3D11ShaderResourceView> world_depth_srv;
      ComPtr<ID3D11Texture2D> scene_depth; // The composite
      ComPtr<ID3D11UnorderedAccessView> scene_depth_uav;
      ComPtr<ID3D11ShaderResourceView> scene_depth_srv;
      ComPtr<ID3D11Resource> depth_resource; // The depth buffer the SRV views (kept alive, so its address can't come back for another resource)
      ComPtr<ID3D11ShaderResourceView> depth_srv;
      ComPtr<ID3D11Buffer> constants;
      UINT world_width = 0, world_height = 0;
      DXGI_FORMAT world_format = DXGI_FORMAT_UNKNOWN;
      UINT scene_width = 0, scene_height = 0;
      bool logged_failure = false;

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

      // The depth buffer as a shader resource (cached per resource)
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
   } // namespace Detail

   // Right before the mid frame depth clear: copies the world depth. "dsv": the scene's depth view.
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

      if (!state.world_depth || state.world_width != desc.Width || state.world_height != desc.Height || state.world_format != desc.Format)
      {
         state.world_depth_srv.reset();
         state.world_depth.reset();
         D3D11_TEXTURE2D_DESC world_desc = desc;
         world_desc.MipLevels = 1;
         world_desc.Usage = D3D11_USAGE_DEFAULT;
         world_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
         world_desc.CPUAccessFlags = 0;
         world_desc.MiscFlags = 0;
         const CD3D11_SHADER_RESOURCE_VIEW_DESC srv_desc(D3D11_SRV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R32_FLOAT, 0, 1);
         if (FAILED(native_device->CreateTexture2D(&world_desc, nullptr, state.world_depth.put())) || FAILED(native_device->CreateShaderResourceView(state.world_depth.get(), &srv_desc, state.world_depth_srv.put())))
         {
            state.world_depth_srv.reset();
            state.world_depth.reset();
            if (!std::exchange(state.logged_failure, true))
               Detail::Log(reshade::log::level::warning, "can't create the world depth texture");
            return false;
         }
         state.world_width = desc.Width;
         state.world_height = desc.Height;
         state.world_format = desc.Format;
      }

      native_device_context->CopyResource(state.world_depth.get(), texture.get());
      g_saved_this_frame = true;
      g_saved_frame++;
      return true;
   }

   // Right before the bloom prefilter, once per frame. "dsv": the scene's depth view. Returns whether the dispatch ran.
   inline bool Composite(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, SS2MotionHistory::DeviceState& history, State& state, ID3D11ComputeShader* cs, ID3D11DepthStencilView* dsv, UINT uav_max_count)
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

      if (!state.scene_depth || state.scene_width != desc.Width || state.scene_height != desc.Height)
      {
         state.scene_depth_srv.reset();
         state.scene_depth_uav.reset();
         state.scene_depth.reset();
         const CD3D11_TEXTURE2D_DESC scene_desc(DXGI_FORMAT_R32_FLOAT, desc.Width, desc.Height, 1, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
         if (FAILED(native_device->CreateTexture2D(&scene_desc, nullptr, state.scene_depth.put())) || FAILED(native_device->CreateUnorderedAccessView(state.scene_depth.get(), nullptr, state.scene_depth_uav.put())) || FAILED(native_device->CreateShaderResourceView(state.scene_depth.get(), nullptr, state.scene_depth_srv.put())))
         {
            state.scene_depth_srv.reset();
            state.scene_depth_uav.reset();
            state.scene_depth.reset();
            if (!std::exchange(state.logged_failure, true))
               Detail::Log(reshade::log::level::warning, "can't create the scene depth texture");
            return false;
         }
         state.scene_width = desc.Width;
         state.scene_height = desc.Height;
      }
      if (!state.constants)
      {
         const CD3D11_BUFFER_DESC constants_desc(sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER);
         if (FAILED(native_device->CreateBuffer(&constants_desc, nullptr, state.constants.put())))
            return false;
      }

      // The projections of pass 1 (the view model) and pass 0 (the world)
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

      {
         // The depth (a DSV) can't be bound for the dispatch: the output merger is emptied and put back after
         DrawStateStack<DrawStateStackType::FullGraphics> graphics_state;
         graphics_state.Cache(native_device_context, uav_max_count);
         DrawStateStack<DrawStateStackType::Compute> compute_state;
         compute_state.Cache(native_device_context, 1); // Only u0 is touched

         native_device_context->OMSetRenderTargets(0, nullptr, nullptr);
         ID3D11ShaderResourceView* const srvs[2] = {depth_srv, has_world ? state.world_depth_srv.get() : nullptr};
         ID3D11UnorderedAccessView* const uav = state.scene_depth_uav.get();
         ID3D11Buffer* const constants_buffer = state.constants.get();
         native_device_context->CSSetShader(cs, nullptr, 0);
         native_device_context->CSSetShaderResources(0, 2, srvs);
         native_device_context->CSSetConstantBuffers(0, 1, &constants_buffer);
         native_device_context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
         const UINT groups_x = (desc.Width + 8 - 1) / 8;
         const UINT groups_y = (desc.Height + 8 - 1) / 8;
         native_device_context->Dispatch(groups_x, groups_y, 1);
#if DEVELOPMENT
         Trace::CustomDispatch(native_device_context, "SS2 Scene Depth", groups_x, groups_y, 1);
#endif
         ID3D11UnorderedAccessView* const null_uav = nullptr;
         native_device_context->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
         ID3D11ShaderResourceView* const null_srvs[2] = {nullptr, nullptr};
         native_device_context->CSSetShaderResources(0, 2, null_srvs);

         compute_state.Restore(native_device_context);
         graphics_state.Restore(native_device_context);
      }
      g_composited_this_frame = true;
      g_composited_frame++;
      return true;
   }

   // The composite (R32_FLOAT, standard depth: near 0, far 1), null until it ran this frame
   inline ID3D11ShaderResourceView* GetSceneDepthSRV(const State& state)
   {
      return g_composited_this_frame.load() ? state.scene_depth_srv.get() : nullptr;
   }

   // At present: the frame's counters are published, the per frame flags reset.
   inline void OnPresent()
   {
      g_saved_last_frame = std::exchange(g_saved_frame, 0);
      g_composited_last_frame = std::exchange(g_composited_frame, 0);
      g_saved_this_frame = false;
      g_composited_this_frame = false;
   }
} // namespace SS2SceneDepth
