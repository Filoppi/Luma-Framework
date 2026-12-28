#pragma once

// GPU-side sprite and particle motion vectors (DarkWS draws, see Luma_SS2_SpriteMV.hlsl and sprite_history.h).

#include <d3d11.h>
#include <include/reshade.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "motion_history.h"
#include "motion_vectors.h"
#include "sprite_history.h"

namespace SS2SpriteMotionVectors
{
   constexpr uint32_t kVertexShaderHash = 0x9A7F695E;
   constexpr uint32_t kPixelShaderHashes[2] = {0x3D545ECB, 0x56F299D6}; // Alpha test off, on
   constexpr uint32_t kVertexShaderName = CompileTimeStringHash("SS2 Sprite MV VS");
   constexpr uint32_t kPixelShaderNames[2] = {CompileTimeStringHash("SS2 Sprite MV PS"), CompileTimeStringHash("SS2 Sprite MV PS Alpha Test")};
   constexpr UINT kPreviousPositionSlot = 1;
   constexpr UINT kBatcherVertexStride = 24;
   constexpr UINT kPreviousPositionStride = 12;
   constexpr int kConstantsSet = 2;
   constexpr size_t kMaxAugmentedLayouts = 256;

   inline bool g_enable = true;
   inline bool g_force = false;
   inline bool g_strict_coverage = false;
   inline uint32_t g_eligible_frame = 0, g_eligible_last_frame = 0;
   inline uint32_t g_drawn_frame = 0, g_drawn_last_frame = 0;
   inline uint32_t g_no_history_frame = 0, g_no_history_last_frame = 0;
   inline uint32_t g_refused_depth_frame = 0, g_refused_depth_last_frame = 0;

   // Guard so ReShade's init_pipeline doesn't capture mod-created input layouts.
   inline thread_local bool g_creating_own_objects = false;
   struct CreatingOwnObjects
   {
      bool previous = g_creating_own_objects;
      CreatingOwnObjects()
      {
         g_creating_own_objects = true;
      }
      ~CreatingOwnObjects()
      {
         g_creating_own_objects = previous;
      }
      CreatingOwnObjects(const CreatingOwnObjects&) = delete;
      CreatingOwnObjects& operator=(const CreatingOwnObjects&) = delete;
   };

   struct InputElement
   {
      std::string semantic;
      D3D11_INPUT_ELEMENT_DESC desc = {};
   };

   struct Capture
   {
      std::mutex mutex;
      std::unordered_map<const ID3D11InputLayout*, std::vector<InputElement>> input_layout_elements;
   };
   inline Capture g_capture;

   inline void LogOnce(reshade::log::level level, const std::string& text)
   {
      static std::mutex mutex;
      static std::unordered_set<std::string> logged;
      const std::lock_guard lock(mutex);
      if (logged.insert(text).second)
         reshade::log::message(level, ("[SS2 Sprite MV] " + text).c_str());
   }

   inline void OnInitPipeline(reshade::api::device* /*device*/, reshade::api::pipeline_layout /*layout*/, uint32_t subobject_count, const reshade::api::pipeline_subobject* subobjects, reshade::api::pipeline pipeline)
   {
      if (g_creating_own_objects)
         return;
      for (uint32_t i = 0; i < subobject_count; i++)
      {
         const reshade::api::pipeline_subobject& subobject = subobjects[i];
         if (subobject.type != reshade::api::pipeline_subobject_type::input_layout || !subobject.data)
            continue;
         std::vector<InputElement> elements;
         const auto* input_elements = static_cast<const reshade::api::input_element*>(subobject.data);
         for (uint32_t j = 0; j < subobject.count; j++)
         {
            const reshade::api::input_element& input = input_elements[j];
            InputElement element;
            element.desc.InputSlot = input.buffer_binding;
            element.desc.Format = DXGI_FORMAT(input.format);
            element.desc.AlignedByteOffset = input.offset;
            element.desc.InputSlotClass = input.instance_step_rate > 0 ? D3D11_INPUT_PER_INSTANCE_DATA : D3D11_INPUT_PER_VERTEX_DATA;
            element.desc.InstanceDataStepRate = input.instance_step_rate;
            element.desc.SemanticIndex = input.semantic_index;
            element.semantic = input.semantic ? input.semantic : "TEXCOORD";
            if (!input.semantic)
               element.desc.SemanticIndex = input.location;
            elements.push_back(std::move(element));
         }
         const std::lock_guard lock(g_capture.mutex);
         g_capture.input_layout_elements[reinterpret_cast<ID3D11InputLayout*>(uintptr_t(pipeline.handle))] = std::move(elements);
         return;
      }
   }

   inline void OnDestroyPipeline(reshade::api::device* /*device*/, reshade::api::pipeline pipeline)
   {
      if (g_creating_own_objects)
         return;
      const std::lock_guard lock(g_capture.mutex);
      g_capture.input_layout_elements.erase(reinterpret_cast<ID3D11InputLayout*>(uintptr_t(pipeline.handle)));
   }

   inline void RegisterEvents()
   {
      static bool registered = false;
      if (std::exchange(registered, true))
         return;
      reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
      reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
   }

   struct State
   {
      std::mutex mutex;
      ComPtr<ID3D11Buffer> previous_buffer;
      UINT previous_buffer_bytes = 0;
      bool frame_checked = false;
      bool frame_valid = false;
      uint32_t vertex_count = 0;
      bool was_active = false;
      ComPtr<ID3D11RenderTargetView> scene_rtv_cache;
      UINT scene_cache_width = 0, scene_cache_height = 0;
      bool scene_cache_ok = false;
      ComPtr<ID3D11DepthStencilState> depth_state_cache;
      bool depth_state_cache_valid = false;
      bool depth_state_cache_written = false;
      bool depth_state_cache_test = false;
      ComPtr<ID3D11Buffer> vertex_buffer_cache;
      UINT vertex_buffer_cache_bytes = 0;
      struct AugmentedLayout
      {
         ComPtr<ID3D11InputLayout> original;
         ComPtr<ID3D11InputLayout> augmented;
      };
      std::unordered_map<ID3D11InputLayout*, AugmentedLayout> input_layouts;

      void Release()
      {
         const std::lock_guard lock(mutex);
         previous_buffer.reset();
         previous_buffer_bytes = 0;
         input_layouts.clear();
         scene_rtv_cache.reset();
         depth_state_cache.reset();
         vertex_buffer_cache.reset();
         scene_cache_ok = depth_state_cache_valid = depth_state_cache_written = depth_state_cache_test = false;
         scene_cache_width = scene_cache_height = vertex_buffer_cache_bytes = 0;
         frame_checked = frame_valid = false;
      }
   };

   namespace Detail
   {
      inline bool UploadPreviousPositions(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, State& state)
      {
         {
            const std::lock_guard lock(state.mutex);
            if (std::exchange(state.frame_checked, true))
               return state.frame_valid;
         }
         uint32_t count = 0;
         bool valid = SS2SpriteHistory::PeekPrevPositionCount(count) && count > 0;
         if (valid)
         {
            const UINT bytes = count * kPreviousPositionStride;
            ComPtr<ID3D11Buffer> buffer;
            bool create;
            {
               const std::lock_guard lock(state.mutex);
               buffer = state.previous_buffer;
               create = !buffer || state.previous_buffer_bytes < bytes;
            }
            if (create)
            {
               const UINT capacity = (std::max)(bytes + bytes / 2, UINT(64 * 1024));
               D3D11_BUFFER_DESC desc = {};
               desc.ByteWidth = capacity;
               desc.Usage = D3D11_USAGE_DYNAMIC;
               desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
               desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
               buffer.reset();
               if (SUCCEEDED(native_device->CreateBuffer(&desc, nullptr, buffer.put())))
               {
                  const std::lock_guard lock(state.mutex);
                  state.previous_buffer = buffer;
                  state.previous_buffer_bytes = capacity;
               }
               else
                  valid = false;
            }
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            if (valid && SUCCEEDED(native_device_context->Map(buffer.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            {
               const bool copied = SS2SpriteHistory::CopyPrevPositions(mapped.pData, count);
               native_device_context->Unmap(buffer.get(), 0);
               valid = copied;
            }
            else
               valid = false;
         }
         const std::lock_guard lock(state.mutex);
         state.frame_valid = valid;
         state.vertex_count = valid ? count : 0;
         return valid;
      }

      inline ComPtr<ID3D11InputLayout> GetAugmentedLayout(ID3D11Device* native_device, State& state, const ComPtr<ID3D11InputLayout>& original)
      {
         {
            const std::lock_guard lock(state.mutex);
            if (const auto it = state.input_layouts.find(original.get()); it != state.input_layouts.end())
               return it->second.augmented;
         }
         std::vector<InputElement> elements;
         {
            const std::lock_guard lock(g_capture.mutex);
            const auto it = g_capture.input_layout_elements.find(original.get());
            if (it == g_capture.input_layout_elements.end())
               return nullptr;
            elements = it->second;
         }
         for (const InputElement& element : elements)
         {
            if (element.desc.InputSlot == kPreviousPositionSlot)
            {
               LogOnce(reshade::log::level::warning, "the game's input layout already uses vertex buffer slot 1: sprites with it get no motion vectors");
               const std::lock_guard lock(state.mutex);
               state.input_layouts.try_emplace(original.get(), State::AugmentedLayout{original, {}});
               return nullptr;
            }
         }
         std::vector<uint8_t> bytecode;
         {
            const std::shared_lock lock(s_mutex_loading);
            const auto it = custom_shaders_cache.find(Shader::ShiftHash32ToHash64(kVertexShaderName));
            if (it != custom_shaders_cache.end() && it->second)
               bytecode = it->second->code;
         }
         ComPtr<ID3D11InputLayout> augmented;
         if (!bytecode.empty())
         {
            const CreatingOwnObjects creating_own_objects;
            std::vector<D3D11_INPUT_ELEMENT_DESC> descs;
            descs.reserve(elements.size() + 1);
            for (const InputElement& element : elements)
            {
               D3D11_INPUT_ELEMENT_DESC desc = element.desc;
               desc.SemanticName = element.semantic.c_str();
               descs.push_back(desc);
            }
            D3D11_INPUT_ELEMENT_DESC added = {};
            added.SemanticName = "PREVPOS";
            added.SemanticIndex = 0;
            added.Format = DXGI_FORMAT_R32G32B32_FLOAT;
            added.InputSlot = kPreviousPositionSlot;
            added.AlignedByteOffset = 0;
            added.InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
            descs.push_back(added);
            if (FAILED(native_device->CreateInputLayout(descs.data(), UINT(descs.size()), bytecode.data(), bytecode.size(), augmented.put())))
            {
               LogOnce(reshade::log::level::warning, "input layout refused (the game's layout doesn't match the mod's vertex shader inputs)");
               augmented.reset();
            }
         }
         else
            return nullptr;
         decltype(state.input_layouts) dropped;
         {
            const std::lock_guard lock(state.mutex);
            if (state.input_layouts.size() >= kMaxAugmentedLayouts)
               dropped.swap(state.input_layouts);
            state.input_layouts.try_emplace(original.get(), State::AugmentedLayout{original, augmented});
         }
         return augmented;
      }
   } // namespace Detail

   inline DrawOrDispatchOverrideType TryDraw(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceData& device_data, SS2MotionHistory::DeviceState& history, SS2MotionVectors::State& mv_state, State& state, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, const std::function<void()>& original_draw_dispatch_func)
   {
      if (!g_enable || !SS2MotionVectors::IsActive() || !mv_state.sentinel_cleared.load(std::memory_order_relaxed) || !original_draw_dispatch_func || !original_shader_hashes.Contains(kVertexShaderHash, reshade::api::shader_stage::vertex))
         return DrawOrDispatchOverrideType::None;
      int variant = -1;
      for (int i = 0; i < 2; i++)
      {
         if (original_shader_hashes.Contains(kPixelShaderHashes[i], reshade::api::shader_stage::pixel))
         {
            variant = i;
            break;
         }
      }
      if (variant < 0)
         return DrawOrDispatchOverrideType::None;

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
      if (!original_rtv || !dsv || other_targets)
         return DrawOrDispatchOverrideType::None;
      ComPtr<ID3D11RenderTargetView> mv_rtv;
      UINT mv_width, mv_height;
      {
         const std::lock_guard lock(mv_state.mutex);
         mv_rtv = mv_state.rtv;
         mv_width = mv_state.width;
         mv_height = mv_state.height;
      }
      if (!mv_rtv)
         return DrawOrDispatchOverrideType::None;
      bool is_scene;
      bool scene_cached;
      {
         const std::lock_guard lock(state.mutex);
         scene_cached = state.scene_rtv_cache.get() == original_rtv.get() && state.scene_cache_width == mv_width && state.scene_cache_height == mv_height;
         is_scene = scene_cached && state.scene_cache_ok;
      }
      if (!scene_cached)
      {
         ComPtr<ID3D11Resource> resource;
         original_rtv->GetResource(resource.put());
         ComPtr<ID3D11Texture2D> texture;
         D3D11_TEXTURE2D_DESC desc = {};
         if (!resource || FAILED(resource->QueryInterface(texture.put())))
            return DrawOrDispatchOverrideType::None;
         texture->GetDesc(&desc);
         is_scene = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && desc.SampleDesc.Count == 1 && desc.Width == mv_width && desc.Height == mv_height;
         const std::lock_guard lock(state.mutex);
         state.scene_rtv_cache = original_rtv;
         state.scene_cache_width = mv_width;
         state.scene_cache_height = mv_height;
         state.scene_cache_ok = is_scene;
      }
      if (!is_scene)
         return DrawOrDispatchOverrideType::None;
      g_eligible_frame++;

      ComPtr<ID3D11DepthStencilState> depth_state;
      {
         UINT stencil_ref;
         native_device_context->OMGetDepthStencilState(depth_state.put(), &stencil_ref);
      }
      bool depth_cached, depth_enabled = false, depth_test_on = false;
      {
         const std::lock_guard lock(state.mutex);
         depth_cached = state.depth_state_cache_valid && state.depth_state_cache.get() == depth_state.get();
         if (depth_cached)
         {
            depth_enabled = state.depth_state_cache_written;
            depth_test_on = state.depth_state_cache_test;
         }
      }
      if (!depth_cached)
      {
         D3D11_DEPTH_STENCIL_DESC depth_desc = {};
         if (depth_state)
            depth_state->GetDesc(&depth_desc);
         else
            depth_desc = CD3D11_DEPTH_STENCIL_DESC(D3D11_DEFAULT);
         depth_enabled = depth_desc.DepthEnable && depth_desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL;
         depth_test_on = depth_desc.DepthEnable;
         const std::lock_guard lock(state.mutex);
         state.depth_state_cache = depth_state;
         state.depth_state_cache_valid = true;
         state.depth_state_cache_written = depth_enabled;
         state.depth_state_cache_test = depth_test_on;
      }
      const bool depth_ok = depth_enabled || (g_force && depth_test_on);
      if (!depth_ok)
      {
         g_refused_depth_frame++;
         return DrawOrDispatchOverrideType::None;
      }

      const auto vertex_shader = device_data.native_vertex_shaders.find(kVertexShaderName);
      const auto pixel_shader = device_data.native_pixel_shaders.find(kPixelShaderNames[variant]);
      if (vertex_shader == device_data.native_vertex_shaders.end() || pixel_shader == device_data.native_pixel_shaders.end() || !vertex_shader->second || !pixel_shader->second)
      {
         g_no_history_frame++;
         return DrawOrDispatchOverrideType::None;
      }

      SS2SpriteHistory::NoteWanted();
      if (!Detail::UploadPreviousPositions(native_device, native_device_context, state))
      {
         g_no_history_frame++;
         return DrawOrDispatchOverrideType::None;
      }
      ComPtr<ID3D11Buffer> previous_buffer;
      uint32_t vertex_count;
      {
         const std::lock_guard lock(state.mutex);
         previous_buffer = state.previous_buffer;
         vertex_count = state.vertex_count;
      }
      ID3D11Buffer* bound_vertex_buffer_raw = nullptr;
      UINT bound_stride = 0, bound_offset = 0;
      native_device_context->IAGetVertexBuffers(0, 1, &bound_vertex_buffer_raw, &bound_stride, &bound_offset);
      ComPtr<ID3D11Buffer> bound_vertex_buffer;
      bound_vertex_buffer.attach(bound_vertex_buffer_raw);
      if (!previous_buffer || !bound_vertex_buffer || bound_stride != kBatcherVertexStride)
      {
         g_no_history_frame++;
         return DrawOrDispatchOverrideType::None;
      }
      if (bound_offset != 0)
      {
         LogOnce(reshade::log::level::warning, "a sprite draw binds its vertex buffer at a non zero offset: no motion vectors for it (the previous positions assume offset 0)");
         g_no_history_frame++;
         return DrawOrDispatchOverrideType::None;
      }
      if (g_strict_coverage)
      {
         UINT byte_width = 0;
         bool size_cached;
         {
            const std::lock_guard lock(state.mutex);
            size_cached = state.vertex_buffer_cache.get() == bound_vertex_buffer.get();
            byte_width = state.vertex_buffer_cache_bytes;
         }
         if (!size_cached)
         {
            D3D11_BUFFER_DESC vertex_buffer_desc = {};
            bound_vertex_buffer->GetDesc(&vertex_buffer_desc);
            byte_width = vertex_buffer_desc.ByteWidth;
            const std::lock_guard lock(state.mutex);
            state.vertex_buffer_cache = bound_vertex_buffer;
            state.vertex_buffer_cache_bytes = byte_width;
         }
         const uint32_t bound_vertices = byte_width / kBatcherVertexStride;
         if (vertex_count < bound_vertices)
         {
            g_no_history_frame++;
            return DrawOrDispatchOverrideType::None;
         }
      }

      ComPtr<ID3D11InputLayout> original_layout;
      native_device_context->IAGetInputLayout(original_layout.put());
      const ComPtr<ID3D11InputLayout> draw_layout = original_layout ? Detail::GetAugmentedLayout(native_device, state, original_layout) : nullptr;
      if (!draw_layout)
      {
         g_no_history_frame++;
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
      if (!SS2MotionVectors::Detail::GetBlendClone(native_device, original_blend_state.get(), blend_desc, blend_clone))
         return DrawOrDispatchOverrideType::None;

      const int pass = int((std::min)(SS2MotionVectors::g_pass.load(), uint32_t(SS2MotionVectors::kMaxPasses - 1)));
      ID3D11Buffer* const constants_buffer = SS2MotionVectors::GetPassConstants(native_device, native_device_context, history, mv_state, kConstantsSet, pass, false);
      if (!constants_buffer)
         return DrawOrDispatchOverrideType::None;

      ID3D11Buffer* saved_slot_one_buffer = nullptr;
      UINT saved_slot_one_stride = 0, saved_slot_one_offset = 0;
      native_device_context->IAGetVertexBuffers(kPreviousPositionSlot, 1, &saved_slot_one_buffer, &saved_slot_one_stride, &saved_slot_one_offset);
      ID3D11VertexShader* saved_vertex_shader = nullptr;
      ID3D11PixelShader* saved_pixel_shader = nullptr;
      native_device_context->VSGetShader(&saved_vertex_shader, nullptr, nullptr);
      native_device_context->PSGetShader(&saved_pixel_shader, nullptr, nullptr);
      ID3D11Buffer* saved_vs_constants = nullptr;
      ID3D11Buffer* saved_ps_constants = nullptr;
      native_device_context->VSGetConstantBuffers(SS2MotionVectors::kConstantsSlot, 1, &saved_vs_constants);
      native_device_context->PSGetConstantBuffers(SS2MotionVectors::kConstantsSlot, 1, &saved_ps_constants);

      ID3D11RenderTargetView* const draw_rtvs[2] = {original_rtv.get(), mv_rtv.get()};
      native_device_context->OMSetRenderTargetsAndUnorderedAccessViews(2, draw_rtvs, dsv.get(), 0, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
      native_device_context->OMSetBlendState(blend_clone.get(), blend_factor, sample_mask);
      ID3D11Buffer* const previous_buffer_raw = previous_buffer.get();
      const UINT previous_stride = kPreviousPositionStride, previous_offset = 0;
      native_device_context->IASetInputLayout(draw_layout.get());
      native_device_context->IASetVertexBuffers(kPreviousPositionSlot, 1, &previous_buffer_raw, &previous_stride, &previous_offset);
      native_device_context->VSSetShader(vertex_shader->second.get(), nullptr, 0);
      native_device_context->PSSetShader(pixel_shader->second.get(), nullptr, 0);
      native_device_context->VSSetConstantBuffers(SS2MotionVectors::kConstantsSlot, 1, &constants_buffer);
      native_device_context->PSSetConstantBuffers(SS2MotionVectors::kConstantsSlot, 1, &constants_buffer);

      original_draw_dispatch_func();
      g_drawn_frame++;

      ID3D11RenderTargetView* const restore_rtv = original_rtv.get();
      native_device_context->OMSetRenderTargetsAndUnorderedAccessViews(1, &restore_rtv, dsv.get(), 0, D3D11_KEEP_UNORDERED_ACCESS_VIEWS, nullptr, nullptr);
      native_device_context->OMSetBlendState(original_blend_state.get(), blend_factor, sample_mask);
      native_device_context->IASetInputLayout(original_layout.get());
      native_device_context->IASetVertexBuffers(kPreviousPositionSlot, 1, &saved_slot_one_buffer, &saved_slot_one_stride, &saved_slot_one_offset);
      native_device_context->VSSetShader(saved_vertex_shader, nullptr, 0);
      native_device_context->PSSetShader(saved_pixel_shader, nullptr, 0);
      native_device_context->VSSetConstantBuffers(SS2MotionVectors::kConstantsSlot, 1, &saved_vs_constants);
      native_device_context->PSSetConstantBuffers(SS2MotionVectors::kConstantsSlot, 1, &saved_ps_constants);
      if (saved_slot_one_buffer)
         saved_slot_one_buffer->Release();
      if (saved_vertex_shader)
         saved_vertex_shader->Release();
      if (saved_pixel_shader)
         saved_pixel_shader->Release();
      if (saved_vs_constants)
         saved_vs_constants->Release();
      if (saved_ps_constants)
         saved_ps_constants->Release();
      return DrawOrDispatchOverrideType::Replaced;
   }

   inline void OnPresent(State& state)
   {
      g_eligible_last_frame = std::exchange(g_eligible_frame, 0);
      g_drawn_last_frame = std::exchange(g_drawn_frame, 0);
      g_no_history_last_frame = std::exchange(g_no_history_frame, 0);
      g_refused_depth_last_frame = std::exchange(g_refused_depth_frame, 0);
      const bool active = g_enable && SS2MotionVectors::IsActive();
      ComPtr<ID3D11Buffer> dropped_buffer, dropped_vertex_buffer;
      ComPtr<ID3D11RenderTargetView> dropped_rtv;
      ComPtr<ID3D11DepthStencilState> dropped_depth_state;
      decltype(state.input_layouts) dropped_layouts;
      const std::lock_guard lock(state.mutex);
      state.frame_checked = false;
      state.frame_valid = false;
      if (std::exchange(state.was_active, active) && !active)
      {
         dropped_buffer = std::move(state.previous_buffer);
         dropped_vertex_buffer = std::move(state.vertex_buffer_cache);
         dropped_rtv = std::move(state.scene_rtv_cache);
         dropped_depth_state = std::move(state.depth_state_cache);
         dropped_layouts.swap(state.input_layouts);
         state.previous_buffer_bytes = 0;
         state.vertex_count = 0;
         state.vertex_buffer_cache_bytes = 0;
         state.scene_cache_width = state.scene_cache_height = 0;
         state.scene_cache_ok = state.depth_state_cache_valid = state.depth_state_cache_written = state.depth_state_cache_test = false;
      }
   }
} // namespace SS2SpriteMotionVectors
