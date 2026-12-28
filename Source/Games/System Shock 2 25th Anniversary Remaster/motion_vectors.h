#pragma once

// Motion vector target (RT1, R16G16_FLOAT, UV space, prev - cur) and per-object model draw interception.

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstring>
#include <functional>
#include <mutex>
#include <unordered_map>

namespace SS2MotionVectors
{
   constexpr DXGI_FORMAT kTargetFormat = DXGI_FORMAT_R16G16_FLOAT;
   constexpr float kSentinel = 32768.f;
   constexpr UINT kConstantsSlot = 10;    // b10, VS and PS
   constexpr UINT kFirstPreviousSlot = 8; // VS t8..t11: prev commands, nodes, t3, remap
   constexpr UINT kPreviousSlots = 4;
   constexpr uint32_t kObjectPixelShaders[] = {0xF9570072, 0xB93962EF};

   inline bool g_enable = true;
   inline std::atomic<bool> g_requested{false};
#if DEVELOPMENT
   inline bool g_dev_force = false;
#endif

   inline bool IsActive()
   {
      if (!g_enable)
         return false;
      if (g_requested.load(std::memory_order_relaxed))
         return true;
#if DEVELOPMENT
      return g_dev_force;
#else
      return false;
#endif
   }
   inline uint32_t g_drawn_frame = 0, g_drawn_last_frame = 0;
   inline uint32_t g_no_object_history_frame = 0, g_no_object_history_last_frame = 0;
   inline uint32_t g_refused_target_frame = 0, g_refused_target_last_frame = 0;
   inline uint32_t g_refused_depth_frame = 0, g_refused_depth_last_frame = 0;
   inline uint32_t g_drawn_blended_frame = 0, g_drawn_blended_last_frame = 0;
   inline uint32_t g_blend_clones = 0;
   inline uint32_t g_passes_last_frame = 0;
   inline uint32_t g_pass1_drawn_frame = 0, g_pass1_drawn_last_frame = 0;
   inline uint32_t g_passes_mask_frame = 0;
   inline uint32_t g_refused_not_custom_frame = 0, g_refused_not_custom_last_frame = 0;
   inline uint32_t g_refused_mismatch_frame = 0, g_refused_mismatch_last_frame = 0;
   inline uint32_t g_camera_differs_frame = 0, g_camera_differs_last_frame = 0;

   constexpr int kMaxPasses = SS2MotionHistory::kMaxPasses;
   constexpr int kConstantsSets = 3; // 0: MD, 1: MM, 2: sprites

   inline std::atomic<uintptr_t> g_scene_dsv = 0;
   inline std::atomic<bool> g_world_seen = false;
   inline std::atomic<uint32_t> g_pass = 0;

   inline void (*g_before_pass_one_clear)(reshade::api::command_list* cmd_list, reshade::api::resource_view dsv) = nullptr;

   inline bool OnClearDepthStencilView(reshade::api::command_list* cmd_list, reshade::api::resource_view dsv, const float* depth, const uint8_t* /*stencil*/, uint32_t /*rect_count*/, const reshade::api::rect* /*rects*/)
   {
      if (depth && dsv.handle != 0 && g_world_seen.load() && dsv.handle == g_scene_dsv.load())
      {
         uint32_t pass = g_pass.load();
         if (pass == 0 && g_before_pass_one_clear && IsActive())
            g_before_pass_one_clear(cmd_list, dsv);
         while (pass < uint32_t(kMaxPasses - 1) && !g_pass.compare_exchange_weak(pass, pass + 1))
         {
         }
      }
      return false;
   }

   inline void RegisterEvents()
   {
      static bool registered = false;
      if (std::exchange(registered, true))
         return;
      SS2MotionHistory::g_is_active = &IsActive;
      SS2ObjectIdentity::g_is_active = &IsActive;
      reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(OnClearDepthStencilView);
   }

   // Composes clip = M * (world, 1) in double from RenderView rows (0-3 projection columns, 4-7 view columns).
   inline void ComposeViewProjection(const float rows[8][4], bool zero_translation, double out[4][4])
   {
      for (int j = 0; j < 4; j++)
      {
         double view_column[4];
         for (int k = 0; k < 4; k++)
            view_column[k] = rows[4 + j][k];
         if (zero_translation && j == 3)
            view_column[0] = view_column[1] = view_column[2] = 0.0;
         for (int i = 0; i < 4; i++)
         {
            double sum = 0.0;
            for (int k = 0; k < 4; k++)
               sum += double(rows[k][i]) * view_column[k];
            out[i][j] = sum;
         }
      }
   }

   struct Constants
   {
      float cur_view_proj[4][4];
      float prev_view_proj[4][4];
      uint32_t object_history_valid;
      uint32_t enabled;
      uint32_t character; // 1 for MM creatures in pass 0 (writes RT2 character mask)
      uint32_t pad;
   };
   static_assert(sizeof(Constants) == 144, "b10 layout is fixed by the shaders");
   static_assert(offsetof(Constants, prev_view_proj) == 64 && offsetof(Constants, object_history_valid) == 128 && offsetof(Constants, enabled) == 132, "b10 layout is fixed by the shaders");

   namespace Detail
   {
      struct BlendClone
      {
         ComPtr<ID3D11BlendState> original;
         ComPtr<ID3D11BlendState> clone;
      };
      inline std::mutex g_blend_clones_mutex;
      inline std::unordered_map<ID3D11BlendState*, BlendClone> g_blend_clones;
      constexpr size_t kMaxBlendClones = 512;

      inline void ReleaseBlendClones()
      {
         std::unordered_map<ID3D11BlendState*, BlendClone> dropped;
         const std::lock_guard lock(g_blend_clones_mutex);
         dropped.swap(g_blend_clones);
      }
   } // namespace Detail

   struct State
   {
      std::mutex mutex;
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11RenderTargetView> rtv;
      ComPtr<ID3D11ShaderResourceView> srv;
      ComPtr<ID3D11UnorderedAccessView> uav;
      ComPtr<ID3D11Texture2D> character_mask;
      ComPtr<ID3D11RenderTargetView> character_mask_rtv;
      ComPtr<ID3D11ShaderResourceView> character_mask_srv;
      UINT width = 0, height = 0;
      std::atomic<bool> cleared = false;
      std::atomic<bool> sentinel_cleared = false;
      ComPtr<ID3D11DepthStencilView> scene_dsv;
      ComPtr<ID3D11Resource> scene_resource;
      bool was_active = false;
      ComPtr<ID3D11Buffer> constants_buffer[kConstantsSets][kMaxPasses];
      bool constants_updated[kConstantsSets][kMaxPasses] = {};

      void Release()
      {
         const std::lock_guard lock(mutex);
         uav.reset();
         character_mask_srv.reset();
         character_mask_rtv.reset();
         character_mask.reset();
         srv.reset();
         rtv.reset();
         texture.reset();
         scene_dsv.reset();
         scene_resource.reset();
         for (int r = 0; r < kConstantsSets; r++)
         {
            for (int p = 0; p < kMaxPasses; p++)
            {
               constants_buffer[r][p].reset();
               constants_updated[r][p] = false;
            }
         }
         width = height = 0;
         cleared = false;
         sentinel_cleared = false;
         Detail::ReleaseBlendClones();
      }
   };

   namespace Detail
   {
      // Per-frame pointer caches (low bit = result); refs kept alive until present to prevent address reuse.
      inline std::atomic<uintptr_t> g_target_cache = 0;
      inline std::atomic<uintptr_t> g_depth_cache = 0;
      inline std::atomic<uintptr_t> g_nonscene_target = 0;
      inline ComPtr<ID3D11RenderTargetView> g_target_cache_ref;
      inline ComPtr<ID3D11DepthStencilState> g_depth_cache_ref;
      inline ComPtr<ID3D11RenderTargetView> g_nonscene_target_ref;
      inline void DropCaches()
      {
         g_target_cache = 0;
         g_depth_cache = 0;
         g_nonscene_target = 0;
         g_target_cache_ref.reset();
         g_depth_cache_ref.reset();
         g_nonscene_target_ref.reset();
      }

      inline bool EnsureTarget(ID3D11Device* native_device, State& state, UINT width, UINT height)
      {
         {
            const std::lock_guard lock(state.mutex);
            if (state.texture && state.width == width && state.height == height)
               return state.rtv && state.srv;
         }
         D3D11_FEATURE_DATA_FORMAT_SUPPORT2 support = {kTargetFormat};
         const bool typed_uav_load = SUCCEEDED(native_device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &support, sizeof(support))) && (support.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0;
         const CD3D11_TEXTURE2D_DESC desc(kTargetFormat, width, height, 1, 1, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | (typed_uav_load ? D3D11_BIND_UNORDERED_ACCESS : 0u));
         ComPtr<ID3D11Texture2D> texture;
         ComPtr<ID3D11RenderTargetView> rtv;
         ComPtr<ID3D11ShaderResourceView> srv;
         ComPtr<ID3D11UnorderedAccessView> uav;
         ComPtr<ID3D11Texture2D> mask_texture;
         ComPtr<ID3D11RenderTargetView> mask_rtv;
         ComPtr<ID3D11ShaderResourceView> mask_srv;
         const bool created = SUCCEEDED(native_device->CreateTexture2D(&desc, nullptr, texture.put())) && SUCCEEDED(native_device->CreateRenderTargetView(texture.get(), nullptr, rtv.put())) && SUCCEEDED(native_device->CreateShaderResourceView(texture.get(), nullptr, srv.put()));
         const CD3D11_TEXTURE2D_DESC mask_desc(DXGI_FORMAT_R8_UNORM, width, height, 1, 1, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
         const bool mask_created = created && SUCCEEDED(native_device->CreateTexture2D(&mask_desc, nullptr, mask_texture.put())) && SUCCEEDED(native_device->CreateRenderTargetView(mask_texture.get(), nullptr, mask_rtv.put())) && SUCCEEDED(native_device->CreateShaderResourceView(mask_texture.get(), nullptr, mask_srv.put()));
         if (created && typed_uav_load)
            native_device->CreateUnorderedAccessView(texture.get(), nullptr, uav.put());
         const std::lock_guard lock(state.mutex);
         state.texture = created ? std::move(texture) : nullptr;
         state.rtv = created ? std::move(rtv) : nullptr;
         state.srv = created ? std::move(srv) : nullptr;
         state.uav = created ? std::move(uav) : nullptr;
         state.character_mask = mask_created ? std::move(mask_texture) : nullptr;
         state.character_mask_rtv = mask_created ? std::move(mask_rtv) : nullptr;
         state.character_mask_srv = mask_created ? std::move(mask_srv) : nullptr;
         state.width = created ? width : 0;
         state.height = created ? height : 0;
         state.cleared = false;
         state.sentinel_cleared = false;
         g_target_cache = 0;
         g_target_cache_ref.reset();
         return created;
      }

      inline ID3D11Buffer* EnsureConstantsBuffer(ID3D11Device* native_device, State& state, int r, int pass)
      {
         {
            const std::lock_guard lock(state.mutex);
            if (state.constants_buffer[r][pass])
               return state.constants_buffer[r][pass].get();
         }
         D3D11_BUFFER_DESC desc = {};
         desc.ByteWidth = sizeof(Constants);
         desc.Usage = D3D11_USAGE_DEFAULT;
         desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
         ComPtr<ID3D11Buffer> buffer;
         if (FAILED(native_device->CreateBuffer(&desc, nullptr, buffer.put())))
            return nullptr;
         const std::lock_guard lock(state.mutex);
         if (!state.constants_buffer[r][pass])
            state.constants_buffer[r][pass] = std::move(buffer);
         return state.constants_buffer[r][pass].get();
      }

      inline ID3D11BlendState* GetBlendClone(ID3D11Device* native_device, ID3D11BlendState* original, const D3D11_BLEND_DESC& original_desc, ComPtr<ID3D11BlendState>& holder)
      {
         {
            const std::lock_guard lock(g_blend_clones_mutex);
            const auto it = g_blend_clones.find(original);
            if (it != g_blend_clones.end())
            {
               holder = it->second.clone;
               return holder.get();
            }
         }
         D3D11_BLEND_DESC desc = original_desc;
         desc.IndependentBlendEnable = TRUE;
         for (UINT i = 2; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; i++)
            desc.RenderTarget[i] = original_desc.IndependentBlendEnable ? original_desc.RenderTarget[i] : original_desc.RenderTarget[0];
         desc.RenderTarget[0] = original_desc.RenderTarget[0];
         D3D11_RENDER_TARGET_BLEND_DESC& mv = desc.RenderTarget[1];
         mv = {};
         mv.BlendEnable = FALSE;
         mv.SrcBlend = mv.SrcBlendAlpha = D3D11_BLEND_ONE;
         mv.DestBlend = mv.DestBlendAlpha = D3D11_BLEND_ZERO;
         mv.BlendOp = mv.BlendOpAlpha = D3D11_BLEND_OP_ADD;
         mv.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN;
         D3D11_RENDER_TARGET_BLEND_DESC& character = desc.RenderTarget[2];
         character = mv;
         character.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED;
         ComPtr<ID3D11BlendState> clone;
         if (FAILED(native_device->CreateBlendState(&desc, clone.put())))
            return nullptr;
         std::unordered_map<ID3D11BlendState*, BlendClone> dropped;
         {
            const std::lock_guard lock(g_blend_clones_mutex);
            if (g_blend_clones.size() >= kMaxBlendClones)
               dropped.insert(g_blend_clones.extract(g_blend_clones.begin()));
            BlendClone& entry = g_blend_clones[original];
            if (!entry.clone)
            {
               entry.original = original;
               entry.clone = clone;
            }
            holder = entry.clone;
         }
         return holder.get();
      }
   } // namespace Detail

   inline void OnDraw(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, State& state, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes)
   {
      if (!g_enable || state.cleared.load(std::memory_order_relaxed) || !original_shader_hashes.Contains(SS2MotionHistory::kWorldVertexShader, reshade::api::shader_stage::vertex))
         return;
      ComPtr<ID3D11RenderTargetView> scene_rtv;
      ComPtr<ID3D11DepthStencilView> scene_dsv;
      native_device_context->OMGetRenderTargets(1, scene_rtv.put(), scene_dsv.put());
      if (!scene_rtv)
         return;
      if (uintptr_t(scene_rtv.get()) == Detail::g_nonscene_target.load(std::memory_order_relaxed))
         return;
      ComPtr<ID3D11Resource> scene_resource;
      scene_rtv->GetResource(scene_resource.put());
      ComPtr<ID3D11Texture2D> scene_texture;
      if (!scene_resource || FAILED(scene_resource->QueryInterface(scene_texture.put())))
         return;
      D3D11_TEXTURE2D_DESC scene_desc;
      scene_texture->GetDesc(&scene_desc);
      if (scene_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || scene_desc.SampleDesc.Count != 1)
      {
         Detail::g_nonscene_target = uintptr_t(scene_rtv.get());
         Detail::g_nonscene_target_ref = scene_rtv;
         return;
      }
      const bool active = IsActive();
      if (active && !Detail::EnsureTarget(native_device, state, scene_desc.Width, scene_desc.Height))
         return;
      ComPtr<ID3D11RenderTargetView> mv_rtv, mask_rtv;
      {
         const std::lock_guard lock(state.mutex);
         mv_rtv = state.rtv;
         mask_rtv = state.character_mask_rtv;
         state.scene_dsv = active ? scene_dsv : nullptr;
         state.scene_resource = scene_resource;
         state.cleared = true;
      }
      g_pass = 0;
      g_scene_dsv = uintptr_t(scene_dsv.get());
      g_world_seen = true;
      if (!active)
         return;
      const float sentinel[4] = {kSentinel, kSentinel, 0.f, 0.f};
      native_device_context->ClearRenderTargetView(mv_rtv.get(), sentinel);
      if (mask_rtv)
      {
         const float no_character[4] = {};
         native_device_context->ClearRenderTargetView(mask_rtv.get(), no_character);
      }
      state.sentinel_cleared = true;
   }

   inline ID3D11Buffer* GetPassConstants(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, SS2MotionHistory::DeviceState& history, State& state, int r, int pass, bool object_history_valid)
   {
      ID3D11Buffer* const constants_buffer = Detail::EnsureConstantsBuffer(native_device, state, r, pass);
      if (!constants_buffer)
         return nullptr;
      bool upload;
      {
         const std::lock_guard lock(state.mutex);
         upload = !std::exchange(state.constants_updated[r][pass], true);
      }
      if (upload)
      {
         SS2MotionHistory::Camera current = SS2MotionHistory::Detail::ReadBoundCamera(native_device_context);
         Constants constants = {};
         {
            const std::lock_guard lock(history.mutex);
            if (!current.valid)
               current = history.current_camera;
            SS2MotionHistory::Camera& record = history.pass_current[pass];
            if (!record.valid)
               record = current;
            else if (current.valid && std::memcmp(record.rows, current.rows, sizeof(record.rows)) != 0)
               g_camera_differs_frame++;
            const SS2MotionHistory::Camera& previous = history.pass_previous[pass].valid ? history.pass_previous[pass] : current;
            double view_proj[4][4];
            ComposeViewProjection(current.rows, false, view_proj);
            for (int i = 0; i < 4; i++)
            {
               for (int j = 0; j < 4; j++)
                  constants.cur_view_proj[i][j] = float(view_proj[i][j]);
            }
            ComposeViewProjection(previous.rows, false, view_proj);
            for (int i = 0; i < 4; i++)
            {
               for (int j = 0; j < 4; j++)
                  constants.prev_view_proj[i][j] = float(view_proj[i][j]);
            }
         }
         constants.object_history_valid = object_history_valid ? 1 : 0;
         constants.enabled = 1;
         constants.character = (r == 1 && pass == 0) ? 1 : 0;
         native_device_context->UpdateSubresource(constants_buffer, 0, nullptr, &constants, 0, 0);
      }
      return constants_buffer;
   }

   inline DrawOrDispatchOverrideType TryDraw(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, SS2MotionHistory::DeviceState& history, State& state, CommandListData& cmd_list_data, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, const std::function<void()>& original_draw_dispatch_func, const std::function<void()>& before_draw)
   {
      if (!original_draw_dispatch_func || !IsActive())
         return DrawOrDispatchOverrideType::None;
      const int r = SS2MotionHistory::Detail::RendererOfVertexShader(original_shader_hashes);
      if (r < 0)
         return DrawOrDispatchOverrideType::None;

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

      ComPtr<ID3D11RenderTargetView> mv_rtv, mask_rtv;
      UINT mv_width, mv_height;
      {
         const std::lock_guard lock(state.mutex);
         mv_rtv = state.rtv;
         mask_rtv = state.character_mask_rtv;
         mv_width = state.width;
         mv_height = state.height;
      }
      bool scene_target = original_rtv && mv_rtv && !other_targets && state.sentinel_cleared.load(std::memory_order_relaxed);
      if (scene_target)
      {
         const uintptr_t key = uintptr_t(original_rtv.get());
         const uintptr_t cached = Detail::g_target_cache.load(std::memory_order_relaxed);
         if ((cached & ~uintptr_t(1)) == key)
         {
            scene_target = (cached & 1) != 0;
         }
         else
         {
            ComPtr<ID3D11Resource> resource;
            original_rtv->GetResource(resource.put());
            ComPtr<ID3D11Texture2D> texture;
            D3D11_TEXTURE2D_DESC desc = {};
            if (resource && SUCCEEDED(resource->QueryInterface(texture.put())))
               texture->GetDesc(&desc);
            scene_target = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && desc.SampleDesc.Count == 1 && desc.Width == mv_width && desc.Height == mv_height;
            Detail::g_target_cache = key | (scene_target ? 1u : 0u);
            Detail::g_target_cache_ref = original_rtv;
         }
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
         const uintptr_t key = uintptr_t(depth_state.get());
         const uintptr_t cached = Detail::g_depth_cache.load(std::memory_order_relaxed);
         if (depth_state && (cached & ~uintptr_t(1)) == key)
         {
            depth_written = (cached & 1) != 0;
         }
         else
         {
            D3D11_DEPTH_STENCIL_DESC depth_desc = {};
            if (depth_state)
               depth_state->GetDesc(&depth_desc);
            else
               depth_desc = CD3D11_DEPTH_STENCIL_DESC(D3D11_DEFAULT);
            depth_written = depth_desc.DepthEnable && depth_desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL;
            if (depth_state)
            {
               Detail::g_depth_cache = key | (depth_written ? 1u : 0u);
               Detail::g_depth_cache_ref = depth_state;
            }
         }
      }
      if (!depth_written)
      {
         g_refused_depth_frame++;
         return DrawOrDispatchOverrideType::None;
      }

      ComPtr<ID3D11BlendState> original_blend_state;
      FLOAT blend_factor[4];
      UINT sample_mask;
      native_device_context->OMGetBlendState(original_blend_state.put(), blend_factor, &sample_mask);
      D3D11_BLEND_DESC blend_desc = CD3D11_BLEND_DESC(D3D11_DEFAULT);
      if (original_blend_state)
         original_blend_state->GetDesc(&blend_desc);
      ComPtr<ID3D11BlendState> blend_clone;
      if (!Detail::GetBlendClone(native_device, original_blend_state.get(), blend_desc, blend_clone))
         return DrawOrDispatchOverrideType::None;
      const bool original_blended = blend_desc.RenderTarget[0].BlendEnable != 0;

      const int pass = int((std::min)(g_pass.load(), uint32_t(kMaxPasses - 1)));
      ComPtr<ID3D11ShaderResourceView> previous_srvs[kPreviousSlots];
      bool object_history_valid;
      bool buffer_mismatch;
      {
         const std::lock_guard lock(history.mutex);
         const SS2MotionHistory::RendererState& renderer = history.renderers[r];
         for (UINT i = 0; i < SS2MotionHistory::kModelSlots; i++)
            previous_srvs[i] = renderer.previous_srv[i];
         previous_srvs[3] = renderer.remap_srv;
         object_history_valid = renderer.prev_valid && renderer.remap_valid && previous_srvs[0] && previous_srvs[1] && previous_srvs[2] && previous_srvs[3];
         buffer_mismatch = renderer.draw_mismatch;
      }
      if (buffer_mismatch)
      {
         g_refused_mismatch_frame++;
         return DrawOrDispatchOverrideType::None;
      }
      ID3D11Buffer* const constants_buffer = GetPassConstants(native_device, native_device_context, history, state, r, pass, object_history_valid);
      if (!constants_buffer)
         return DrawOrDispatchOverrideType::None;
      if (!object_history_valid)
         g_no_object_history_frame++;

      ID3D11ShaderResourceView* saved_srvs[kPreviousSlots] = {};
      native_device_context->VSGetShaderResources(kFirstPreviousSlot, kPreviousSlots, saved_srvs);
      ID3D11Buffer* saved_vs_constants = nullptr;
      ID3D11Buffer* saved_ps_constants = nullptr;
      native_device_context->VSGetConstantBuffers(kConstantsSlot, 1, &saved_vs_constants);
      native_device_context->PSGetConstantBuffers(kConstantsSlot, 1, &saved_ps_constants);

      ID3D11RenderTargetView* const draw_rtvs[3] = {original_rtv.get(), mv_rtv.get(), mask_rtv.get()};
      native_device_context->OMSetRenderTargetsAndUnorderedAccessViews(mask_rtv ? 3 : 2, draw_rtvs, dsv.get(), 0, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
      native_device_context->OMSetBlendState(blend_clone.get(), blend_factor, sample_mask);
      ID3D11ShaderResourceView* const raw_previous_srvs[kPreviousSlots] = {previous_srvs[0].get(), previous_srvs[1].get(), previous_srvs[2].get(), previous_srvs[3].get()};
      native_device_context->VSSetShaderResources(kFirstPreviousSlot, kPreviousSlots, raw_previous_srvs);
      native_device_context->VSSetConstantBuffers(kConstantsSlot, 1, &constants_buffer);
      native_device_context->PSSetConstantBuffers(kConstantsSlot, 1, &constants_buffer);

      if (before_draw)
         before_draw();
      original_draw_dispatch_func();
      g_drawn_frame++;
      g_drawn_blended_frame += original_blended ? 1 : 0;
      g_pass1_drawn_frame += pass == 1 ? 1 : 0;
      g_passes_mask_frame |= 1u << pass;

      ID3D11RenderTargetView* const restore_rtv = original_rtv.get();
      native_device_context->OMSetRenderTargetsAndUnorderedAccessViews(1, &restore_rtv, dsv.get(), 0, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
      native_device_context->OMSetBlendState(original_blend_state.get(), blend_factor, sample_mask);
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

   inline void OnPresent(State& state)
   {
      const bool active = IsActive();
      if (state.was_active && !active)
         state.Release();
      state.was_active = active;
      g_camera_differs_last_frame = std::exchange(g_camera_differs_frame, 0);
      g_drawn_last_frame = std::exchange(g_drawn_frame, 0);
      g_no_object_history_last_frame = std::exchange(g_no_object_history_frame, 0);
      g_refused_target_last_frame = std::exchange(g_refused_target_frame, 0);
      g_refused_depth_last_frame = std::exchange(g_refused_depth_frame, 0);
      g_drawn_blended_last_frame = std::exchange(g_drawn_blended_frame, 0);
      g_pass1_drawn_last_frame = std::exchange(g_pass1_drawn_frame, 0);
      g_passes_last_frame = uint32_t(std::popcount(std::exchange(g_passes_mask_frame, 0u)));
      {
         const std::lock_guard lock(Detail::g_blend_clones_mutex);
         g_blend_clones = uint32_t(Detail::g_blend_clones.size());
      }
      g_pass = 0;
      g_world_seen = false;
      g_refused_not_custom_last_frame = std::exchange(g_refused_not_custom_frame, 0);
      g_refused_mismatch_last_frame = std::exchange(g_refused_mismatch_frame, 0);
      Detail::DropCaches();
      const std::lock_guard lock(state.mutex);
      state.cleared = false;
      state.sentinel_cleared = false;
      state.scene_dsv.reset();
      state.scene_resource.reset();
      for (auto& updated : state.constants_updated)
         std::fill(std::begin(updated), std::end(updated), false);
   }
} // namespace SS2MotionVectors
