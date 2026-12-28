#pragma once

// DEVELOPMENT-only MV acceptance test (see Luma_Q2_MVWarpTest.hlsl).
#if DEVELOPMENT

#include "motion_vectors.h"

namespace Q2MVWarpTest
{
   inline bool& g_enable = Q2MotionVectors::g_object_motion_enable;
   inline uint32_t g_runs = 0;

   struct State
   {
      ComPtr<ID3D11Texture2D> previous_scene;
      ComPtr<ID3D11ShaderResourceView> previous_scene_srv;
      ComPtr<ID3D11ShaderResourceView> current_scene_srv;
      ComPtr<ID3D11Resource> current_scene_resource;
      ComPtr<ID3D11Texture2D> current_scene_copy;
      ComPtr<ID3D11ShaderResourceView> current_scene_copy_srv;
      ComPtr<ID3D11Texture2D> output;
      ComPtr<ID3D11UnorderedAccessView> output_uav;
      ComPtr<ID3D11Buffer> constants;
      UINT width = 0, height = 0;
      DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
      bool has_previous = false;
   };

   namespace Detail
   {
      inline bool EnsureTextures(ID3D11Device* device, State& state, const D3D11_TEXTURE2D_DESC& scene_desc)
      {
         if (state.previous_scene && state.output && state.constants && state.width == scene_desc.Width && state.height == scene_desc.Height && state.format == scene_desc.Format)
            return true;
         state = State();
         D3D11_TEXTURE2D_DESC prev_desc = scene_desc;
         prev_desc.MipLevels = 1;
         prev_desc.ArraySize = 1;
         prev_desc.SampleDesc.Count = 1;
         prev_desc.SampleDesc.Quality = 0;
         prev_desc.Usage = D3D11_USAGE_DEFAULT;
         prev_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
         prev_desc.CPUAccessFlags = 0;
         prev_desc.MiscFlags = 0;
         const CD3D11_TEXTURE2D_DESC out_desc(DXGI_FORMAT_R16G16B16A16_FLOAT, scene_desc.Width, scene_desc.Height, 1, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
         const CD3D11_BUFFER_DESC cb_desc(16, D3D11_BIND_CONSTANT_BUFFER);
         if (FAILED(device->CreateTexture2D(&prev_desc, nullptr, state.previous_scene.put())) ||
             FAILED(device->CreateShaderResourceView(state.previous_scene.get(), nullptr, state.previous_scene_srv.put())) ||
             FAILED(device->CreateTexture2D(&out_desc, nullptr, state.output.put())) ||
             FAILED(device->CreateUnorderedAccessView(state.output.get(), nullptr, state.output_uav.put())) ||
             FAILED(device->CreateBuffer(&cb_desc, nullptr, state.constants.put())))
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

   inline void Run(ID3D11Device* device, ID3D11DeviceContext* ctx, State& state, ID3D11Resource* scene_resource, ID3D11ShaderResourceView* mv_srv, ID3D11ShaderResourceView* obj_motion_srv, UINT render_width, UINT render_height, ID3D11ComputeShader* cs, ID3D11SamplerState* linear_clamp_sampler)
   {
      if (!g_enable || !Q2MotionVectors::IsActive() || !scene_resource || !mv_srv || !obj_motion_srv || !cs || !linear_clamp_sampler)
         return;
      ComPtr<ID3D11Texture2D> scene_tex;
      if (FAILED(scene_resource->QueryInterface(scene_tex.put())))
         return;
      D3D11_TEXTURE2D_DESC scene_desc;
      scene_tex->GetDesc(&scene_desc);
      if (scene_desc.SampleDesc.Count != 1)
         return;
      if (!Detail::EnsureTextures(device, state, scene_desc))
         return;

      ID3D11ShaderResourceView* current_srv = nullptr;
      if (state.current_scene_srv && state.current_scene_resource.get() == scene_tex.get())
      {
         current_srv = state.current_scene_srv.get();
      }
      else
      {
         state.current_scene_srv.reset();
         state.current_scene_resource.reset();
         ComPtr<ID3D11ShaderResourceView> srv;
         if ((scene_desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0 && SUCCEEDED(device->CreateShaderResourceView(scene_tex.get(), nullptr, srv.put())))
         {
            state.current_scene_resource = scene_tex.get();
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
            if (FAILED(device->CreateTexture2D(&copy_desc, nullptr, state.current_scene_copy.put())) ||
                FAILED(device->CreateShaderResourceView(state.current_scene_copy.get(), nullptr, state.current_scene_copy_srv.put())))
            {
               state.current_scene_copy.reset();
               state.current_scene_copy_srv.reset();
               return;
            }
         }
         ctx->CopyResource(state.current_scene_copy.get(), scene_tex.get());
         current_srv = state.current_scene_copy_srv.get();
      }

      if (state.has_previous)
      {
         const UINT rw = (render_width >= 1 && render_width <= scene_desc.Width) ? render_width : scene_desc.Width;
         const UINT rh = (render_height >= 1 && render_height <= scene_desc.Height) ? render_height : scene_desc.Height;
         const uint32_t constants[4] = {scene_desc.Width, scene_desc.Height, rw, rh};
         ctx->UpdateSubresource(state.constants.get(), 0, nullptr, constants, 0, 0);

         const UINT uav_max = (device->GetFeatureLevel() >= D3D_FEATURE_LEVEL_11_1) ? D3D11_1_UAV_SLOT_COUNT : D3D11_PS_CS_UAV_REGISTER_COUNT;
         DrawStateStack<DrawStateStackType::FullGraphics> gs;
         gs.Cache(ctx, uav_max);
         DrawStateStack<DrawStateStackType::Compute> cs_stack;
         cs_stack.Cache(ctx, 4);

         ctx->OMSetRenderTargets(0, nullptr, nullptr);
         ID3D11ShaderResourceView* const srvs[4] = {current_srv, state.previous_scene_srv.get(), mv_srv, obj_motion_srv};
         ID3D11UnorderedAccessView* const uav = state.output_uav.get();
         ID3D11Buffer* const cb_ptr = state.constants.get();
         ctx->CSSetShader(cs, nullptr, 0);
         ctx->CSSetShaderResources(0, 4, srvs);
         ctx->CSSetSamplers(0, 1, &linear_clamp_sampler);
         ctx->CSSetConstantBuffers(0, 1, &cb_ptr);
         ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
         const UINT gx = (scene_desc.Width + 7) / 8;
         const UINT gy = (scene_desc.Height + 7) / 8;
         ctx->Dispatch(gx, gy, 1);
         Trace::CustomDispatch(ctx, "Q2 MV Warp Test", gx, gy, 1);
         ID3D11UnorderedAccessView* const null_uav = nullptr;
         ID3D11ShaderResourceView* const null_srvs[4] = {};
         ctx->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
         ctx->CSSetShaderResources(0, 4, null_srvs);

         cs_stack.Restore(ctx);
         gs.Restore(ctx);
         g_runs++;
      }

      ctx->CopyResource(state.previous_scene.get(), scene_tex.get());
      state.has_previous = true;
   }

   inline void OnPresent(State& state)
   {
      if (!g_enable && (state.previous_scene || state.output))
         state = State();
   }
} // namespace Q2MVWarpTest

#endif
