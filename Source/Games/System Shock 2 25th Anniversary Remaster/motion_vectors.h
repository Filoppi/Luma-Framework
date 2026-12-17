#pragma once

// Motion vectors, step c (C++ half): the motion vector target, and the opaque model draws that write it.
// - The target (R16G16_FLOAT, UV space, previous minus current) is the size of the scene render target; the frame's first world draw clears it to a
//   sentinel meaning "no motion written" (the later fill step replaces it with the camera reprojection).
// - An eligible model draw (see "TryDraw()") is drawn with the target at RT1, the previous frame's model buffers at VS t8-t11 and a per renderer
//   constant buffer at b10 (VS and PS), then everything is put back. The shaders expect exactly this layout (see the plan, "Fixed interface").
// Renderer 0 = MD (objects), 1 = MM (characters), as in "object_identity.h" and "motion_history.h".
//
// Threading: "State::mutex" guards the flags and the target handles, never held across a D3D call (ReShade raises events from inside them).

#include <functional>
#include <mutex>

namespace SS2MotionVectors
{
   constexpr DXGI_FORMAT kTargetFormat = DXGI_FORMAT_R16G16_FLOAT;
   constexpr float kSentinel = 32768.f; // Exactly representable in float16
   constexpr UINT kConstantsSlot = 10;  // b10, VS and PS
   constexpr UINT kFirstPreviousSlot = 8; // VS t8 previous draw commands, t9 previous nodes, t10 previous t3 buffer, t11 remap
   constexpr UINT kPreviousSlots = 4;
   constexpr uint32_t kObjectPixelShaders[] = {0xF9570072, 0xB93962EF};

   // The "mv.*" counters (MCP): the last finished frame's values
   inline bool g_enable = true; // "MV Draws": off, nothing here happens
   inline uint32_t g_drawn_frame = 0, g_drawn_last_frame = 0;
   inline uint32_t g_no_object_history_frame = 0, g_no_object_history_last_frame = 0;
   inline uint32_t g_refused_target_frame = 0, g_refused_target_last_frame = 0;
   inline uint32_t g_refused_depth_frame = 0, g_refused_depth_last_frame = 0;
   inline uint32_t g_refused_blend_frame = 0, g_refused_blend_last_frame = 0;
   inline uint32_t g_refused_not_custom_frame = 0, g_refused_not_custom_last_frame = 0;

   // b10 as the shaders read it
   struct Constants
   {
      float cur_view_rows[8][4];  // This frame's "RenderView" rows 0-7
      float prev_view_rows[8][4]; // Last frame's (= current without camera history)
      uint32_t object_history_valid;
      uint32_t pad[3];
   };
   static_assert(sizeof(Constants) == 272, "b10 layout is fixed by the shaders");

   struct State
   {
      std::mutex mutex;
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11RenderTargetView> rtv;
      ComPtr<ID3D11ShaderResourceView> srv;
      ComPtr<ID3D11UnorderedAccessView> uav; // Null without typed load support (the fill needs it)
      UINT width = 0, height = 0;
      bool cleared = false; // The sentinel clear of this frame happened
      ComPtr<ID3D11Buffer> constants_buffer[2];
      bool constants_updated[2] = {}; // Uploaded this frame

      // The device data is going away
      void Release()
      {
         const std::lock_guard lock(mutex);
         uav.reset();
         srv.reset();
         rtv.reset();
         texture.reset();
         constants_buffer[0].reset();
         constants_buffer[1].reset();
         width = height = 0;
         cleared = false;
         constants_updated[0] = constants_updated[1] = false;
      }
   };

   namespace Detail
   {
      // Created or recreated at the scene render target's size. Call without the lock (D3D calls inside).
      inline bool EnsureTarget(ID3D11Device* native_device, State& state, UINT width, UINT height)
      {
         {
            const std::lock_guard lock(state.mutex);
            if (state.texture && state.width == width && state.height == height)
               return state.rtv && state.srv;
         }
         // Typed UAV loads (for the fill) only exist with the format's support
         D3D11_FEATURE_DATA_FORMAT_SUPPORT2 support = {kTargetFormat};
         const bool typed_uav_load = SUCCEEDED(native_device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &support, sizeof(support))) && (support.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0;
         const CD3D11_TEXTURE2D_DESC desc(kTargetFormat, width, height, 1, 1, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | (typed_uav_load ? D3D11_BIND_UNORDERED_ACCESS : 0u));
         ComPtr<ID3D11Texture2D> texture;
         ComPtr<ID3D11RenderTargetView> rtv;
         ComPtr<ID3D11ShaderResourceView> srv;
         ComPtr<ID3D11UnorderedAccessView> uav;
         const bool created = SUCCEEDED(native_device->CreateTexture2D(&desc, nullptr, texture.put())) && SUCCEEDED(native_device->CreateRenderTargetView(texture.get(), nullptr, rtv.put())) && SUCCEEDED(native_device->CreateShaderResourceView(texture.get(), nullptr, srv.put()));
         if (created && typed_uav_load)
            native_device->CreateUnorderedAccessView(texture.get(), nullptr, uav.put()); // Null on failure: only the fill is refused
         const std::lock_guard lock(state.mutex);
         state.texture = created ? std::move(texture) : nullptr;
         state.rtv = created ? std::move(rtv) : nullptr;
         state.srv = created ? std::move(srv) : nullptr;
         state.uav = created ? std::move(uav) : nullptr;
         state.width = created ? width : 0;
         state.height = created ? height : 0;
         state.cleared = false; // A new target holds nothing
         return created;
      }

      inline ID3D11Buffer* EnsureConstantsBuffer(ID3D11Device* native_device, State& state, int r)
      {
         {
            const std::lock_guard lock(state.mutex);
            if (state.constants_buffer[r])
               return state.constants_buffer[r].get();
         }
         D3D11_BUFFER_DESC desc = {};
         desc.ByteWidth = sizeof(Constants);
         desc.Usage = D3D11_USAGE_DEFAULT;
         desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
         ComPtr<ID3D11Buffer> buffer;
         if (FAILED(native_device->CreateBuffer(&desc, nullptr, buffer.put())))
            return nullptr;
         const std::lock_guard lock(state.mutex);
         if (!state.constants_buffer[r])
            state.constants_buffer[r] = std::move(buffer);
         return state.constants_buffer[r].get();
      }
   } // namespace Detail

   // Every graphics draw ("OnDrawOrDispatch()", after "SS2MotionHistory::OnDraw()"): the frame's first world draw (the scene is the render target
   // it draws to) sizes the target and clears it to the sentinel.
   inline void OnDraw(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, State& state, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes)
   {
      if (!g_enable || !original_shader_hashes.Contains(SS2MotionHistory::kWorldVertexShader, reshade::api::shader_stage::vertex))
         return;
      {
         const std::lock_guard lock(state.mutex);
         if (state.cleared)
            return;
      }
      ComPtr<ID3D11RenderTargetView> scene_rtv;
      native_device_context->OMGetRenderTargets(1, scene_rtv.put(), nullptr);
      if (!scene_rtv)
         return;
      ComPtr<ID3D11Resource> scene_resource;
      scene_rtv->GetResource(scene_resource.put());
      ComPtr<ID3D11Texture2D> scene_texture;
      if (!scene_resource || FAILED(scene_resource->QueryInterface(scene_texture.put())))
         return;
      D3D11_TEXTURE2D_DESC scene_desc;
      scene_texture->GetDesc(&scene_desc);
      if (scene_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || scene_desc.SampleDesc.Count != 1) // Not the scene: try the next world draw
         return;
      if (!Detail::EnsureTarget(native_device, state, scene_desc.Width, scene_desc.Height))
         return;
      ComPtr<ID3D11RenderTargetView> mv_rtv;
      {
         const std::lock_guard lock(state.mutex);
         mv_rtv = state.rtv;
         state.cleared = true;
      }
      const float sentinel[4] = {kSentinel, kSentinel, 0.f, 0.f};
      native_device_context->ClearRenderTargetView(mv_rtv.get(), sentinel);
   }

   // A model draw (the caller has not drawn it yet): if it is eligible it is drawn here with the motion vector outputs and this returns "Replaced",
   // else it returns "None" and the caller draws it normally. "before_draw" runs right before the draw (the core's per draw setup of a replaced draw).
   inline DrawOrDispatchOverrideType TryDraw(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, SS2MotionHistory::DeviceState& history, State& state, CommandListData& cmd_list_data, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, const std::function<void()>& original_draw_dispatch_func, const std::function<void()>& before_draw)
   {
      if (!g_enable || !original_draw_dispatch_func)
         return DrawOrDispatchOverrideType::None;
      const int r = SS2MotionHistory::Detail::RendererOfVertexShader(original_shader_hashes);
      if (r < 0)
         return DrawOrDispatchOverrideType::None;

      // The renderer's b10: uploaded once per frame, at its first model draw (the history flags were set by "SS2MotionHistory::OnDraw()" just before)
      ID3D11Buffer* constants_buffer = nullptr;
      bool upload;
      {
         const std::lock_guard lock(state.mutex);
         upload = !std::exchange(state.constants_updated[r], true);
      }
      ComPtr<ID3D11ShaderResourceView> previous_srvs[kPreviousSlots];
      bool object_history_valid;
      {
         const std::lock_guard lock(history.mutex);
         const SS2MotionHistory::RendererState& renderer = history.renderers[r];
         for (UINT i = 0; i < SS2MotionHistory::kModelSlots; i++)
            previous_srvs[i] = renderer.previous_srv[i];
         previous_srvs[3] = renderer.remap_srv;
         object_history_valid = renderer.prev_valid && renderer.remap_valid && previous_srvs[0] && previous_srvs[1] && previous_srvs[2] && previous_srvs[3];
      }
      constants_buffer = Detail::EnsureConstantsBuffer(native_device, state, r);
      if (upload && constants_buffer)
      {
         Constants constants = {};
         {
            const std::lock_guard lock(history.mutex);
            const SS2MotionHistory::Camera& current = history.current_camera;
            const SS2MotionHistory::Camera& previous = history.previous_camera.valid ? history.previous_camera : history.current_camera;
            std::memcpy(constants.cur_view_rows, current.rows, sizeof(constants.cur_view_rows));
            std::memcpy(constants.prev_view_rows, previous.rows, sizeof(constants.prev_view_rows));
         }
         constants.object_history_valid = object_history_valid ? 1 : 0;
         native_device_context->UpdateSubresource(constants_buffer, 0, nullptr, &constants, 0, 0);
      }

      // Only the object pixel shaders write the motion vector output, and only their replaced versions (the replaced vertex shader's extra output must reach them)
      bool object_pixel_shader = false;
      for (const uint32_t hash : kObjectPixelShaders)
         object_pixel_shader |= original_shader_hashes.Contains(hash, reshade::api::shader_stage::pixel);
      if (!object_pixel_shader)
         return DrawOrDispatchOverrideType::None;
      if (!cmd_list_data.pipeline_state_has_custom_vertex_shader || !cmd_list_data.pipeline_state_has_custom_pixel_shader)
      {
         g_refused_not_custom_frame++;
         return DrawOrDispatchOverrideType::None;
      }

      // The output merger: RT0 must be the scene (the target's size and the scene's format, nothing else bound), depth tested and written, no blending
      ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      ID3D11DepthStencilView* dsv_raw = nullptr;
      native_device_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv_raw);
      ComPtr<ID3D11RenderTargetView> original_rtv;
      original_rtv.attach(rtvs[0]);
      ComPtr<ID3D11DepthStencilView> dsv;
      dsv.attach(dsv_raw);
      bool other_targets = false;
      for (UINT i = 1; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; i++)
      {
         other_targets |= rtvs[i] != nullptr;
         if (rtvs[i])
            rtvs[i]->Release();
      }

      ComPtr<ID3D11RenderTargetView> mv_rtv;
      UINT mv_width, mv_height;
      {
         const std::lock_guard lock(state.mutex);
         mv_rtv = state.rtv;
         mv_width = state.width;
         mv_height = state.height;
      }
      bool scene_target = original_rtv && mv_rtv && !other_targets;
      if (scene_target)
      {
         ComPtr<ID3D11Resource> resource;
         original_rtv->GetResource(resource.put());
         ComPtr<ID3D11Texture2D> texture;
         D3D11_TEXTURE2D_DESC desc = {};
         if (resource && SUCCEEDED(resource->QueryInterface(texture.put())))
            texture->GetDesc(&desc);
         scene_target = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && desc.SampleDesc.Count == 1 && desc.Width == mv_width && desc.Height == mv_height;
      }
      if (!scene_target)
      {
         g_refused_target_frame++;
         return DrawOrDispatchOverrideType::None;
      }

      bool depth_written = false;
      if (dsv)
      {
         ComPtr<ID3D11DepthStencilState> depth_state;
         UINT stencil_ref;
         native_device_context->OMGetDepthStencilState(depth_state.put(), &stencil_ref);
         D3D11_DEPTH_STENCIL_DESC depth_desc = {};
         if (depth_state)
            depth_state->GetDesc(&depth_desc);
         else
            depth_desc = CD3D11_DEPTH_STENCIL_DESC(D3D11_DEFAULT); // The default state: depth on, written
         depth_written = depth_desc.DepthEnable && depth_desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL;
      }
      if (!depth_written)
      {
         g_refused_depth_frame++;
         return DrawOrDispatchOverrideType::None;
      }

      {
         ComPtr<ID3D11BlendState> blend_state;
         FLOAT blend_factor[4];
         UINT sample_mask;
         native_device_context->OMGetBlendState(blend_state.put(), blend_factor, &sample_mask);
         D3D11_BLEND_DESC blend_desc = {};
         if (blend_state)
            blend_state->GetDesc(&blend_desc);
         if (blend_desc.RenderTarget[0].BlendEnable)
         {
            g_refused_blend_frame++;
            return DrawOrDispatchOverrideType::None;
         }
      }

      if (!constants_buffer)
         return DrawOrDispatchOverrideType::None;
      if (!object_history_valid)
         g_no_object_history_frame++;

      // Save what is overwritten
      ID3D11ShaderResourceView* saved_srvs[kPreviousSlots] = {};
      native_device_context->VSGetShaderResources(kFirstPreviousSlot, kPreviousSlots, saved_srvs);
      ID3D11Buffer* saved_vs_constants = nullptr;
      ID3D11Buffer* saved_ps_constants = nullptr;
      native_device_context->VSGetConstantBuffers(kConstantsSlot, 1, &saved_vs_constants);
      native_device_context->PSGetConstantBuffers(kConstantsSlot, 1, &saved_ps_constants);

      // RT0 unchanged, RT1 the motion vectors. The UAVs stay (the boost mask lives at u2/u3, after both targets).
      ID3D11RenderTargetView* const draw_rtvs[2] = {original_rtv.get(), mv_rtv.get()};
      native_device_context->OMSetRenderTargetsAndUnorderedAccessViews(2, draw_rtvs, dsv.get(), 0, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
      ID3D11ShaderResourceView* const raw_previous_srvs[kPreviousSlots] = {previous_srvs[0].get(), previous_srvs[1].get(), previous_srvs[2].get(), previous_srvs[3].get()};
      native_device_context->VSSetShaderResources(kFirstPreviousSlot, kPreviousSlots, raw_previous_srvs);
      native_device_context->VSSetConstantBuffers(kConstantsSlot, 1, &constants_buffer);
      native_device_context->PSSetConstantBuffers(kConstantsSlot, 1, &constants_buffer);

      if (before_draw)
         before_draw();
      original_draw_dispatch_func();
      g_drawn_frame++;

      // Put everything back
      ID3D11RenderTargetView* const restore_rtv = original_rtv.get();
      native_device_context->OMSetRenderTargetsAndUnorderedAccessViews(1, &restore_rtv, dsv.get(), 0, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
      native_device_context->VSSetShaderResources(kFirstPreviousSlot, kPreviousSlots, saved_srvs);
      native_device_context->VSSetConstantBuffers(kConstantsSlot, 1, &saved_vs_constants);
      native_device_context->PSSetConstantBuffers(kConstantsSlot, 1, &saved_ps_constants);
      for (ID3D11ShaderResourceView* srv : saved_srvs)
      {
         if (srv)
            srv->Release();
      }
      if (saved_vs_constants)
         saved_vs_constants->Release();
      if (saved_ps_constants)
         saved_ps_constants->Release();
      return DrawOrDispatchOverrideType::Replaced;
   }

   // At present: the frame's counters are published, the per frame flags reset.
   inline void OnPresent(State& state)
   {
      g_drawn_last_frame = std::exchange(g_drawn_frame, 0);
      g_no_object_history_last_frame = std::exchange(g_no_object_history_frame, 0);
      g_refused_target_last_frame = std::exchange(g_refused_target_frame, 0);
      g_refused_depth_last_frame = std::exchange(g_refused_depth_frame, 0);
      g_refused_blend_last_frame = std::exchange(g_refused_blend_frame, 0);
      g_refused_not_custom_last_frame = std::exchange(g_refused_not_custom_frame, 0);
      const std::lock_guard lock(state.mutex);
      state.cleared = false;
      state.constants_updated[0] = state.constants_updated[1] = false;
   }
} // namespace SS2MotionVectors
