#pragma once

// Motion vectors, step e (DEVELOPMENT only): the acceptance test. Once per frame, right before the bloom prefilter, last frame's scene colour is warped
// by this frame's motion vectors and compared with this frame's scene (see "Luma_SS2_MVWarpTest.hlsl"). The per pixel log luminance error, with the
// vectors and without them, is written to "ss2.mv_warp" (MCP): x = error warped, y = error not warped, z = 2 valid and moving independently of the camera (fill's object motion > 0.25 px) / 1 valid / 0.5 off screen / 0 no vector
// written, w = vector length in pixels. Where the vectors are right, x stays well below y except on disocclusions.
// Everything here is compiled out of release builds, and does nothing while "MV Warp Test" is off.

#if DEVELOPMENT

namespace SS2MVWarpTest
{
   inline bool& g_enable = SS2MotionFill::g_object_motion_enable; // "MV Warp Test" (the fill also writes the object motion while it's on)
   inline uint32_t g_runs = 0;   // "mv.warp_runs": dispatches so far

   struct State
   {
      ComPtr<ID3D11Texture2D> previous_scene; // Last frame's scene, same size and format as the scene
      ComPtr<ID3D11ShaderResourceView> previous_scene_srv;
      ComPtr<ID3D11ShaderResourceView> current_scene_srv; // A view of the scene texture itself (cached per resource)
      ComPtr<ID3D11Resource> current_scene_resource;      // The texture it views (kept alive, so its address can't come back for another resource)
      ComPtr<ID3D11Texture2D> current_scene_copy; // Only when the scene can't be read as a shader resource
      ComPtr<ID3D11ShaderResourceView> current_scene_copy_srv;
      ComPtr<ID3D11Texture2D> output;
      ComPtr<ID3D11UnorderedAccessView> output_uav;
      ComPtr<ID3D11Buffer> constants;
      UINT width = 0, height = 0;
      DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
      bool has_previous = false; // previous_scene holds a frame
   };

   namespace Detail
   {
      // (Re)creates the textures at the scene's size and format. Nothing is held across the D3D calls, this is only touched from the draw thread.
      inline bool EnsureTextures(ID3D11Device* native_device, State& state, const D3D11_TEXTURE2D_DESC& scene_desc)
      {
         if (state.previous_scene && state.output && state.constants && state.width == scene_desc.Width && state.height == scene_desc.Height && state.format == scene_desc.Format)
            return true;

         state = State();

         D3D11_TEXTURE2D_DESC previous_desc = scene_desc;
         previous_desc.MipLevels = 1;
         previous_desc.ArraySize = 1;
         previous_desc.SampleDesc.Count = 1;
         previous_desc.SampleDesc.Quality = 0;
         previous_desc.Usage = D3D11_USAGE_DEFAULT;
         previous_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
         previous_desc.CPUAccessFlags = 0;
         previous_desc.MiscFlags = 0;
         const CD3D11_TEXTURE2D_DESC output_desc(DXGI_FORMAT_R16G16B16A16_FLOAT, scene_desc.Width, scene_desc.Height, 1, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
         const CD3D11_BUFFER_DESC constants_desc(16, D3D11_BIND_CONSTANT_BUFFER);

         if (FAILED(native_device->CreateTexture2D(&previous_desc, nullptr, state.previous_scene.put())) || FAILED(native_device->CreateShaderResourceView(state.previous_scene.get(), nullptr, state.previous_scene_srv.put())) || FAILED(native_device->CreateTexture2D(&output_desc, nullptr, state.output.put())) || FAILED(native_device->CreateUnorderedAccessView(state.output.get(), nullptr, state.output_uav.put())) || FAILED(native_device->CreateBuffer(&constants_desc, nullptr, state.constants.put())))
         {
            state = State();
            return false;
         }
         state.width = scene_desc.Width;
         state.height = scene_desc.Height;
         state.format = scene_desc.Format;
         return true;
      }
   } // namespace Detail

   // "scene_resource": the frame's scene render target. "mv_srv": the motion vector target (its size is checked against the scene's), "mv_state": its state (optional: when given, the sentinel clear is required).
   inline void Run(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, State& state, ID3D11Resource* scene_resource, ID3D11ShaderResourceView* mv_srv, ID3D11ShaderResourceView* object_motion_srv, ID3D11ComputeShader* cs, ID3D11SamplerState* linear_clamp_sampler, const SS2MotionVectors::State* mv_state = nullptr)
   {
      // The motion vectors are only valid while they are produced (the host also passes a target only after this frame's sentinel clear)
      if (!g_enable || !SS2MotionVectors::IsActive() || (mv_state && !mv_state->sentinel_cleared.load(std::memory_order_relaxed)) || !scene_resource || !mv_srv || !object_motion_srv || !cs || !linear_clamp_sampler)
         return;

      ComPtr<ID3D11Texture2D> scene_texture;
      if (FAILED(scene_resource->QueryInterface(scene_texture.put())))
         return;
      D3D11_TEXTURE2D_DESC scene_desc;
      scene_texture->GetDesc(&scene_desc);
      if (scene_desc.SampleDesc.Count != 1)
         return;

      ComPtr<ID3D11Resource> mv_resource;
      mv_srv->GetResource(mv_resource.put());
      ComPtr<ID3D11Texture2D> mv_texture;
      if (!mv_resource || FAILED(mv_resource->QueryInterface(mv_texture.put())))
         return;
      D3D11_TEXTURE2D_DESC mv_desc;
      mv_texture->GetDesc(&mv_desc);
      if (mv_desc.Width != scene_desc.Width || mv_desc.Height != scene_desc.Height)
         return;

      if (!Detail::EnsureTextures(native_device, state, scene_desc))
         return;

      // The current scene as a shader resource (the view is cached per texture): the previous copy has the same desc, so when the scene can't be read directly
      // it's copied to a readable texture first
      ID3D11ShaderResourceView* current_srv = nullptr;
      if (state.current_scene_srv && state.current_scene_resource.get() == scene_texture.get())
         current_srv = state.current_scene_srv.get();
      else
      {
         state.current_scene_srv.reset();
         state.current_scene_resource.reset();
         ComPtr<ID3D11ShaderResourceView> srv;
         if ((scene_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0 && SUCCEEDED(native_device->CreateShaderResourceView(scene_texture.get(), nullptr, srv.put())))
         {
            state.current_scene_resource = scene_texture.get();
            state.current_scene_srv = std::move(srv);
            current_srv = state.current_scene_srv.get();
         }
      }
      if (!current_srv)
      {
         if (!state.current_scene_copy)
         {
            D3D11_TEXTURE2D_DESC copy_desc;
            state.previous_scene->GetDesc(&copy_desc);
            if (FAILED(native_device->CreateTexture2D(&copy_desc, nullptr, state.current_scene_copy.put())) || FAILED(native_device->CreateShaderResourceView(state.current_scene_copy.get(), nullptr, state.current_scene_copy_srv.put())))
            {
               state.current_scene_copy.reset();
               state.current_scene_copy_srv.reset();
               return;
            }
         }
         native_device_context->CopyResource(state.current_scene_copy.get(), scene_texture.get());
         current_srv = state.current_scene_copy_srv.get();
      }

      if (state.has_previous)
      {
         const uint32_t constants[4] = {scene_desc.Width, scene_desc.Height, 0, 0};
         native_device_context->UpdateSubresource(state.constants.get(), 0, nullptr, constants, 0, 0);

         // The scene and the motion vectors are bound render targets (and can't be read while they are): the output merger is emptied and put back after
         const UINT uav_max_count = (native_device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1) ? D3D11_1_UAV_SLOT_COUNT : D3D11_PS_CS_UAV_REGISTER_COUNT;
         DrawStateStack<DrawStateStackType::FullGraphics> graphics_state;
         graphics_state.Cache(native_device_context, uav_max_count);
         DrawStateStack<DrawStateStackType::Compute> compute_state;
         compute_state.Cache(native_device_context, 4); // Only u0 is touched

         native_device_context->OMSetRenderTargets(0, nullptr, nullptr);
         ID3D11ShaderResourceView* const srvs[4] = {current_srv, state.previous_scene_srv.get(), mv_srv, object_motion_srv};
         ID3D11UnorderedAccessView* const uav = state.output_uav.get();
         ID3D11Buffer* const constants_buffer = state.constants.get();
         native_device_context->CSSetShader(cs, nullptr, 0);
         native_device_context->CSSetShaderResources(0, 4, srvs);
         native_device_context->CSSetSamplers(0, 1, &linear_clamp_sampler);
         native_device_context->CSSetConstantBuffers(0, 1, &constants_buffer);
         native_device_context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
         const UINT groups_x = (scene_desc.Width + 8 - 1) / 8;
         const UINT groups_y = (scene_desc.Height + 8 - 1) / 8;
         native_device_context->Dispatch(groups_x, groups_y, 1);
         Trace::CustomDispatch(native_device_context, "SS2 MV Warp Test", groups_x, groups_y, 1);
         ID3D11UnorderedAccessView* const null_uav = nullptr;
         native_device_context->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
         ID3D11ShaderResourceView* const null_srvs[4] = {nullptr, nullptr, nullptr, nullptr};
         native_device_context->CSSetShaderResources(0, 4, null_srvs);

         compute_state.Restore(native_device_context);
         graphics_state.Restore(native_device_context);
         g_runs++;
      }

      native_device_context->CopyResource(state.previous_scene.get(), scene_texture.get());
      state.has_previous = true;
   }
} // namespace SS2MVWarpTest

#endif
