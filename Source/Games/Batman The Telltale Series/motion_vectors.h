#pragma once

// Motion vectors, stage b2: the scene draws (recorded by "constant_capture.h", before the bloom prefilter) are drawn again with patched shaders,
// which write the motion vectors of every pixel to an extra target (RT slot 4). Everything else draws normally. No upscaler reads it yet.
// Runs in every build (see "main.cpp"). The input layouts' elements are captured by the mod (see "InputElement"), the shader bytecode is the pipeline cache's.

#include <cctype>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "constant_capture.h"
#include "light_cap_patch.h"
#include "motion_vector_patch.h"
#include "perf_timers.h"
#include "prepass_family.h"

namespace BatmanMotionVectors
{
   // Set while the mod creates its own D3D objects (on this thread): ReShade raises init_pipeline for the shaders and input layouts created,
   // and those must not be captured (the handlers return at once). RAII, nestable.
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
   // The layout of the patches (see "motion_vector_patch.h"): the previous frame's constants at b10-b13, the zero jitter at b9, the motion vector target at RT slot 4
   inline const MotionVectorPatch::Layout kLayout = MotionVectorPatch::Batman::MakeLayout();
   // The vertex input slot of the previous position (the added input element reads it)
   constexpr UINT kPreviousPositionInputSlot = 15;
   // A constant buffer's size limit (4096 constants of 16 bytes)
   constexpr UINT kMaxConstantBytes = 4096 * 16;
   constexpr UINT kVertexSlots = ConstantCapture::kVertexSlots;

   // The value the target is cleared to at the frame's first scene draw: pixels no draw wrote keep it, and the fill (see "Fill()") replaces it before DLSS
   constexpr float kSentinel = 65504.f;
   // The fill's native compute shader (see "Luma_Batman_MVFill.hlsl" and "main.cpp")
   constexpr uint32_t kFillShaderName = CompileTimeStringHash("Batman Motion Vector Fill CS");

   // Dev toggle and counters (MCP): the "mv.*" counters are the last finished frame's values
   inline bool g_enable = true;
   inline bool g_fill_enable = true; // "mv.fill": off, the sentinel pixels are only zeroed
   inline uint32_t g_fill_dispatches_frame = 0, g_fill_dispatches_last_frame = 0;
   inline uint32_t g_drawn_frame = 0, g_drawn_last_frame = 0;
   inline uint32_t g_refused_target_frame = 0, g_refused_target_last_frame = 0; // a scene size target that isn't single sampled
   inline uint32_t g_refused_blend_frame = 0, g_refused_blend_last_frame = 0;
   inline uint32_t g_refused_shader_frame = 0, g_refused_shader_last_frame = 0;
   inline uint32_t g_skinned_prev_bound_frame = 0, g_skinned_prev_bound_last_frame = 0;

   // One element of an input layout, as the game created it. The semantic name is owned here (the layout's own pointers aren't kept).
   struct InputElement
   {
      std::string semantic;
      D3D11_INPUT_ELEMENT_DESC desc = {};
   };

   // A failure reason or a notable event, logged once per distinct text (all builds)
   inline void LogOnce(reshade::log::level level, const std::string& text)
   {
      static std::mutex mutex;
      static std::unordered_set<std::string> logged;
      const std::lock_guard lock(mutex);
      if (logged.insert(text).second)
         reshade::log::message(level, text.c_str());
   }

   // The pipeline capture (see "OnInitPipelineInputLayout()", "OnInitPipelineShaderBytecode()"): its own mutex, held only for map accesses (never across a D3D call,
   // and never taken while "State::mutex" is held)
   struct Capture
   {
      std::mutex mutex;
      // The elements of every input layout created by the game, keyed by the layout (erased at destruction)
      std::unordered_map<const ID3D11InputLayout*, std::vector<InputElement>> input_layout_elements;
      // The bytecode of every VS/PS pipeline created by the game, keyed by the pipeline handle (erased at destruction). Core's pipeline cache is the fallback
      std::unordered_map<uint64_t, std::vector<uint8_t>> pipeline_bytecode;
      // The pixel shader pipelines classified as the depth prepass family at creation (see "prepass_family.h")
      std::unordered_set<uint64_t> prepass_family;
   };

   struct PatchedVertexShader
   {
      ComPtr<ID3D11VertexShader> shader;                    // null if refused
      std::shared_ptr<const std::vector<uint8_t>> bytecode; // the patched container (the input layouts are created against it)
      MotionVectorPatch::PreviousInputRedirect redirect;
   };
   struct PatchedPixelShader
   {
      ComPtr<ID3D11PixelShader> shader; // null if refused
   };

   // Everything the motion vector draws keep (in the game device data), guarded by "mutex" for the caches
   struct State
   {
      std::mutex mutex;
      // The motion vector target: R16G16_FLOAT at the output size, cleared at the first scene draw of each frame
      ComPtr<ID3D11Texture2D> texture;
      ComPtr<ID3D11RenderTargetView> rtv;
      ComPtr<ID3D11ShaderResourceView> srv;
      ComPtr<ID3D11UnorderedAccessView> uav; // null if the format has no typed loads (then the fill can't run)
      bool cleared = false;
      // b9: zeros (the jitter), and the dynamic copies of the previous frame's constants at b10-b13 (per vertex slot)
      ComPtr<ID3D11Buffer> jitter;
      ComPtr<ID3D11Buffer> previous[kVertexSlots];
      // The fill's constants (see "Fill()"), a default buffer updated per fill
      ComPtr<ID3D11Buffer> fill_constants;
      // Patched shaders by the original hash (null if refused)
      std::unordered_map<uint32_t, PatchedVertexShader> vertex_shaders;
      std::unordered_map<uint32_t, PatchedPixelShader> pixel_shaders;
      // Augmented input layouts by (original layout, patched vertex shader hash). The original is held so its address isn't reused.
      struct AugmentedLayout
      {
         ComPtr<ID3D11InputLayout> original;
         ComPtr<ID3D11InputLayout> augmented; // null if it couldn't be created, or if the source element isn't in the original layout
         UINT source_input_slot = 0;          // the source element's InputSlot (read by TryDraw), valid when "augmented" is set
      };
      std::map<std::pair<ID3D11InputLayout*, uint32_t>, AugmentedLayout> input_layouts;
      // Patched blend states for scene draws whose RT4 blend/write mask would block motion vector writes
      struct MVBlendState
      {
         ComPtr<ID3D11BlendState> original;
         ComPtr<ID3D11BlendState> patched;
      };
      std::unordered_map<ID3D11BlendState*, MVBlendState> mv_blend_states;
      // The pipeline capture (own mutex)
      Capture capture;
   };

   // Once per present: the counters of the finished frame, and the target is cleared again next frame
   inline void OnPresent(State& state)
   {
      {
         const std::lock_guard lock(state.mutex);
         state.cleared = false;
      }
      g_drawn_last_frame = g_drawn_frame;
      g_drawn_frame = 0;
      g_refused_target_last_frame = g_refused_target_frame;
      g_refused_target_frame = 0;
      g_refused_blend_last_frame = g_refused_blend_frame;
      g_refused_blend_frame = 0;
      g_refused_shader_last_frame = g_refused_shader_frame;
      g_refused_shader_frame = 0;
      g_skinned_prev_bound_last_frame = g_skinned_prev_bound_frame;
      g_skinned_prev_bound_frame = 0;
      g_fill_dispatches_last_frame = g_fill_dispatches_frame;
      g_fill_dispatches_frame = 0;
   }

   // Native references of the output merger's targets (the getter AddRefs them)
   struct NativeTargets
   {
      ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      ID3D11DepthStencilView* dsv = nullptr;

      ~NativeTargets()
      {
         for (ID3D11RenderTargetView* rtv : rtvs)
         {
            if (rtv)
               rtv->Release();
         }
         if (dsv)
            dsv->Release();
      }
   };

   // The output merger's state of the draw being recorded: each accessor queries D3D on its first call only, and the struct releases what it got.
   // Valid only while the context's render targets and depth state are the ones it was filled from (fill it before the mod changes them, or use a new one).
   struct DrawTargets
   {
      DrawTargets() = default;
      DrawTargets(const DrawTargets&) = delete;
      DrawTargets& operator=(const DrawTargets&) = delete;

      // All 8 RTVs and the DSV
      const NativeTargets& Targets(ID3D11DeviceContext* native_device_context)
      {
         if (!targets_filled)
         {
            native_device_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets.rtvs, &targets.dsv);
            targets_filled = true;
         }
         return targets;
      }

      // RT0's resource (null without RT0)
      ID3D11Resource* Color0Resource(ID3D11DeviceContext* native_device_context)
      {
         if (!color0_resource_filled)
         {
            color0_resource_filled = true;
            const NativeTargets& current = Targets(native_device_context);
            if (current.rtvs[0])
               current.rtvs[0]->GetResource(color0_resource.put());
         }
         return color0_resource.get();
      }

      // RT0's desc if its resource is a 2D texture, else null
      const D3D11_TEXTURE2D_DESC* Color0Desc(ID3D11DeviceContext* native_device_context)
      {
         if (!color0_desc_filled)
         {
            color0_desc_filled = true;
            if (ID3D11Resource* resource = Color0Resource(native_device_context))
            {
               ComPtr<ID3D11Texture2D> texture;
               if (SUCCEEDED(resource->QueryInterface(IID_PPV_ARGS(texture.put()))))
               {
                  texture->GetDesc(&color0_desc);
                  has_color0_desc = true;
               }
            }
         }
         return has_color0_desc ? &color0_desc : nullptr;
      }

      // The depth test of the depth state (a null state is the default one: depth on)
      bool DepthTestEnabled(ID3D11DeviceContext* native_device_context)
      {
         if (!depth_test_filled)
         {
            depth_test_filled = true;
            ComPtr<ID3D11DepthStencilState> depth_state;
            UINT stencil_ref = 0;
            native_device_context->OMGetDepthStencilState(depth_state.put(), &stencil_ref);
            D3D11_DEPTH_STENCIL_DESC depth_desc = {};
            depth_desc.DepthEnable = TRUE;
            if (depth_state.get())
               depth_state->GetDesc(&depth_desc);
            depth_test_enabled = depth_desc.DepthEnable != FALSE;
         }
         return depth_test_enabled;
      }

   private:
      NativeTargets targets;
      ComPtr<ID3D11Resource> color0_resource;
      D3D11_TEXTURE2D_DESC color0_desc = {};
      bool has_color0_desc = false;
      bool depth_test_enabled = false;
      bool targets_filled = false;
      bool color0_resource_filled = false;
      bool color0_desc_filled = false;
      bool depth_test_filled = false;
   };

   // Native references of the vertex shader constant buffers of a range of slots (the getter AddRefs them)
   template <UINT Count>
   struct BoundConstantBuffers
   {
      ID3D11Buffer* buffers[Count] = {};
      UINT first[Count] = {};
      UINT num[Count] = {};

      ~BoundConstantBuffers()
      {
         for (ID3D11Buffer* buffer : buffers)
         {
            if (buffer)
               buffer->Release();
         }
      }
   };

   enum class SceneTargetStatus : uint8_t
   {
      NotScene,
      NonSingleSampled,
      Valid,
   };

   // Shared target check for scene draws: RT0 at output size, no target bound at or above kLayout.target_slot, depth stencil bound with depth test enabled.
   inline SceneTargetStatus CheckSceneTargets(ID3D11DeviceContext* native_device_context, DrawTargets& draw_targets, DeviceData& device_data, UINT& width, UINT& height, ComPtr<ID3D11Resource>* depth_out = nullptr)
   {
      if (depth_out)
         depth_out->reset();
      const NativeTargets& targets = draw_targets.Targets(native_device_context);
      if (!targets.rtvs[0] || !targets.dsv)
         return SceneTargetStatus::NotScene;
      for (UINT slot = kLayout.target_slot; slot < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; slot++)
      {
         if (targets.rtvs[slot])
            return SceneTargetStatus::NotScene;
      }
      if (!draw_targets.DepthTestEnabled(native_device_context))
         return SceneTargetStatus::NotScene;
      const D3D11_TEXTURE2D_DESC* color_desc = draw_targets.Color0Desc(native_device_context);
      if (!color_desc)
         return SceneTargetStatus::NotScene;
      width = UINT(device_data.output_resolution.x + 0.5f);
      height = UINT(device_data.output_resolution.y + 0.5f);
      if (color_desc->Width != width || color_desc->Height != height)
         return SceneTargetStatus::NotScene;
      if (color_desc->SampleDesc.Count != 1 || color_desc->ArraySize != 1)
         return SceneTargetStatus::NonSingleSampled;
      if (depth_out)
      {
         targets.dsv->GetResource(depth_out->put());
         if (!depth_out->get())
            return SceneTargetStatus::NotScene;
      }
      return SceneTargetStatus::Valid;
   }

   // Whether the draw being recorded is a scene draw; returns its depth resource in "depth".
   inline bool IsSceneDraw(ID3D11DeviceContext* native_device_context, DrawTargets& draw_targets, DeviceData& device_data, ComPtr<ID3D11Resource>& depth)
   {
      UINT width = 0, height = 0;
      return CheckSceneTargets(native_device_context, draw_targets, device_data, width, height, std::addressof(depth)) == SceneTargetStatus::Valid;
   }

   inline bool EnsureTarget(ID3D11Device* device, State& state, UINT width, UINT height)
   {
      const CreatingOwnObjects creating_own_objects; // the D3D objects below are the mod's (see "g_creating_own_objects")
      if (state.texture.get())
      {
         D3D11_TEXTURE2D_DESC desc = {};
         state.texture->GetDesc(&desc);
         if (desc.Width == width && desc.Height == height)
            return state.rtv.get() != nullptr && state.srv.get() != nullptr;
      }
      state.rtv.reset();
      state.srv.reset();
      state.uav.reset();
      state.texture.reset();
      // The fill reads and writes the target through a UAV (typed loads, as the BL2 fill does): only with the format's support
      D3D11_FEATURE_DATA_FORMAT_SUPPORT2 support = {DXGI_FORMAT_R16G16_FLOAT};
      const bool typed_uav_load = SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &support, sizeof(support))) && (support.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0;
      const CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_R16G16_FLOAT, width, height, 1, 1, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | (typed_uav_load ? D3D11_BIND_UNORDERED_ACCESS : 0u));
      if (FAILED(device->CreateTexture2D(&desc, nullptr, state.texture.put())) || FAILED(device->CreateRenderTargetView(state.texture.get(), nullptr, state.rtv.put())) || FAILED(device->CreateShaderResourceView(state.texture.get(), nullptr, state.srv.put())))
      {
         state.texture.reset();
         state.rtv.reset();
         state.srv.reset();
         return false;
      }
      if (typed_uav_load)
         device->CreateUnorderedAccessView(state.texture.get(), nullptr, state.uav.put()); // null on failure, the fill is then refused
      {
         const std::lock_guard lock(state.mutex); // no D3D call under it
         state.cleared = false;
      }
      return true;
   }

   // b9: zeros, until the jitter is applied
   inline ID3D11Buffer* GetJitterBuffer(ID3D11Device* device, State& state)
   {
      const CreatingOwnObjects creating_own_objects; // the D3D objects below are the mod's (see "g_creating_own_objects")
      if (!state.jitter.get())
      {
         D3D11_BUFFER_DESC desc = {};
         desc.ByteWidth = 16;
         desc.Usage = D3D11_USAGE_DEFAULT;
         desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
         const float zero[4] = {};
         D3D11_SUBRESOURCE_DATA data = {};
         data.pSysMem = zero;
         if (FAILED(device->CreateBuffer(&desc, &data, state.jitter.put())))
            return nullptr;
      }
      return state.jitter.get();
   }

   // The dynamic copy of the previous frame's constants of one vertex slot (b10 + slot)
   inline ID3D11Buffer* GetPreviousBuffer(ID3D11Device* device, State& state, UINT slot)
   {
      const CreatingOwnObjects creating_own_objects; // the D3D objects below are the mod's (see "g_creating_own_objects")
      if (!state.previous[slot].get())
      {
         D3D11_BUFFER_DESC desc = {};
         desc.ByteWidth = kMaxConstantBytes;
         desc.Usage = D3D11_USAGE_DYNAMIC;
         desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
         desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
         if (FAILED(device->CreateBuffer(&desc, nullptr, state.previous[slot].put())))
            return nullptr;
      }
      return state.previous[slot].get();
   }

   // The original shader's bytecode of a pipeline: the mod's copy first, then Core's pipeline cache (the caller holds "s_mutex_generic" shared). Copied into "out".
   inline bool FindPipelineBytecode(DeviceData& device_data, State& state, reshade::api::pipeline pipeline, std::vector<uint8_t>& out)
   {
      {
         const std::lock_guard lock(state.capture.mutex);
         if (const auto it = state.capture.pipeline_bytecode.find(pipeline.handle); it != state.capture.pipeline_bytecode.end() && !it->second.empty())
         {
            out = it->second;
            return true;
         }
      }
      const auto it = device_data.pipeline_cache_by_pipeline_handle.find(pipeline.handle);
      if (it == device_data.pipeline_cache_by_pipeline_handle.end() || !it->second->subobjects_cache)
         return false;
      // One shader per DX11 pipeline: the first shader subobject (an input layout may come before it)
      for (uint32_t i = 0; i < it->second->subobject_count; i++)
      {
         const reshade::api::pipeline_subobject& subobject = it->second->subobjects_cache[i];
         if (subobject.type != reshade::api::pipeline_subobject_type::vertex_shader && subobject.type != reshade::api::pipeline_subobject_type::pixel_shader)
            continue;
         const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
         if (!desc->code || desc->code_size == 0)
            return false;
         const auto* code = static_cast<const uint8_t*>(desc->code);
         out.assign(code, code + desc->code_size);
         return true;
      }
      return false;
   }

   // The patched vertex shader of a hash (lazily, once), refused ones are kept as null. Returned by value so callers never hold a map reference across locks.
   inline PatchedVertexShader GetVertexShader(ID3D11Device* device, DeviceData& device_data, State& state, reshade::api::pipeline pipeline, uint32_t hash)
   {
      const CreatingOwnObjects creating_own_objects; // the D3D objects below are the mod's (see "g_creating_own_objects")
      {
         const std::lock_guard lock(state.mutex);
         if (const auto it = state.vertex_shaders.find(hash); it != state.vertex_shaders.end())
            return it->second;
      }
      PatchedVertexShader patched;
      std::string error = "no bytecode";
      std::vector<uint8_t> bytecode;
      {
         const std::shared_lock lock(s_mutex_generic);
         std::vector<uint8_t> original;
         if (FindPipelineBytecode(device_data, state, pipeline, original))
            bytecode = MotionVectorPatch::PatchVertexShader(original.data(), original.size(), kLayout, &error, &patched.redirect);
      }
      if (!bytecode.empty())
      {
         if (FAILED(device->CreateVertexShader(bytecode.data(), bytecode.size(), nullptr, patched.shader.put())))
         {
            error = "create";
            patched.shader.reset();
            bytecode.clear();
         }
         else
         {
            patched.bytecode = std::make_shared<const std::vector<uint8_t>>(std::move(bytecode));
         }
      }
      if (!patched.shader.get())
         LogOnce(reshade::log::level::warning, std::format("Batman: motion vectors VS 0x{:08X} patch refused ({})", hash, error));
#if DEVELOPMENT
      reshade::log::message(patched.shader.get() ? reshade::log::level::info : reshade::log::level::warning, std::format("[Batman MV] VS 0x{:08X} {}", hash, patched.shader.get() ? std::string("patched") : error).c_str());
#endif
      const std::lock_guard lock(state.mutex);
      return state.vertex_shaders.try_emplace(hash, std::move(patched)).first->second;
   }

   // The patched pixel shader of a hash (lazily, once), refused ones are kept as null. Returned by value so callers never hold a map reference across locks.
   inline PatchedPixelShader GetPixelShader(ID3D11Device* device, DeviceData& device_data, State& state, reshade::api::pipeline pipeline, uint32_t hash)
   {
      const CreatingOwnObjects creating_own_objects; // the D3D objects below are the mod's (see "g_creating_own_objects")
      {
         const std::lock_guard lock(state.mutex);
         if (const auto it = state.pixel_shaders.find(hash); it != state.pixel_shaders.end())
            return it->second;
      }
      PatchedPixelShader patched;
      std::string error = "no bytecode";
      std::vector<uint8_t> bytecode;
      {
         const std::shared_lock lock(s_mutex_generic);
         std::vector<uint8_t> original;
         if (FindPipelineBytecode(device_data, state, pipeline, original))
         {
            // The original container still has the 4.0 light clamp: lift its program first (see "light_cap_patch.h"). "DXBC::WriteChunks"
            // rebuilds the container with a fresh checksum.
            std::vector<DXBC::Chunk> chunks;
            if (DXBC::ReadChunks(original.data(), original.size(), &chunks))
            {
               if (DXBC::Chunk* program = DXBC::FindChunk(&chunks, DXBC::FourCC("SHEX"), DXBC::FourCC("SHDR")); program && BatmanLightCap::Lift(program->data.data(), program->data.size()) != 0)
               {
                  original = DXBC::WriteChunks(chunks);
               }
            }
            bytecode = MotionVectorPatch::PatchPixelShader(original.data(), original.size(), kLayout, &error);
         }
      }
      if (!bytecode.empty())
      {
         if (FAILED(device->CreatePixelShader(bytecode.data(), bytecode.size(), nullptr, patched.shader.put())))
         {
            error = "create";
            patched.shader.reset();
         }
      }
      if (!patched.shader.get())
         LogOnce(reshade::log::level::warning, std::format("Batman: motion vectors PS 0x{:08X} patch refused ({})", hash, error));
#if DEVELOPMENT
      reshade::log::message(patched.shader.get() ? reshade::log::level::info : reshade::log::level::warning, std::format("[Batman MV] PS 0x{:08X} {}", hash, patched.shader.get() ? std::string("patched") : error).c_str());
#endif
      const std::lock_guard lock(state.mutex);
      return state.pixel_shaders.try_emplace(hash, std::move(patched)).first->second;
   }

   // The game's input layout plus the previous position element (see "PreviousInputRedirect"), cached by the original layout and the vertex shader. Null if it can't be created.
   inline ComPtr<ID3D11InputLayout> GetAugmentedInputLayout(ID3D11Device* device, State& state, const ComPtr<ID3D11InputLayout>& original, uint32_t vertex_hash, const std::vector<D3D11_INPUT_ELEMENT_DESC>& descs, const D3D11_INPUT_ELEMENT_DESC& source, const PatchedVertexShader& vertex)
   {
      const CreatingOwnObjects creating_own_objects; // the D3D objects below are the mod's (see "g_creating_own_objects")
      const auto key = std::make_pair(original.get(), vertex_hash);
      {
         const std::lock_guard lock(state.mutex);
         if (const auto it = state.input_layouts.find(key); it != state.input_layouts.end())
            return it->second.augmented;
      }
      if (!vertex.bytecode || vertex.bytecode->empty())
         return {};
      // Format, offset and class of the redirected element, read from the previous frame's copy of the vertex buffer (slot 15)
      D3D11_INPUT_ELEMENT_DESC added = source;
      added.SemanticName = vertex.redirect.added_semantic.data();
      added.SemanticIndex = vertex.redirect.added_index;
      added.InputSlot = kPreviousPositionInputSlot;
      std::vector<D3D11_INPUT_ELEMENT_DESC> augmented_descs = descs;
      augmented_descs.push_back(added);
      ComPtr<ID3D11InputLayout> augmented;
      if (FAILED(device->CreateInputLayout(augmented_descs.data(), UINT(augmented_descs.size()), vertex.bytecode->data(), vertex.bytecode->size(), augmented.put())))
      {
         LogOnce(reshade::log::level::warning, "Batman: motion vectors input layout refused");
         augmented.reset();
      }
      const std::lock_guard lock(state.mutex);
      state.input_layouts.try_emplace(key, State::AugmentedLayout{original, augmented, source.InputSlot});
      return augmented;
   }

   // Cached blend state clone with RT kLayout.target_slot forced to opaque RG writes (leaves all other targets unchanged)
   inline ComPtr<ID3D11BlendState> GetMVBlendState(ID3D11Device* device, State& state, const ComPtr<ID3D11BlendState>& original, const D3D11_BLEND_DESC& original_desc)
   {
      const CreatingOwnObjects creating_own_objects;
      {
         const std::lock_guard lock(state.mutex);
         if (const auto it = state.mv_blend_states.find(original.get()); it != state.mv_blend_states.end())
            return it->second.patched;
      }
      D3D11_BLEND_DESC desc = original_desc;
      if (!desc.IndependentBlendEnable)
      {
         for (UINT i = 1; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; i++)
            desc.RenderTarget[i] = desc.RenderTarget[0];
         desc.IndependentBlendEnable = TRUE;
      }
      D3D11_RENDER_TARGET_BLEND_DESC& mv_rt = desc.RenderTarget[kLayout.target_slot];
      mv_rt.BlendEnable = FALSE;
      mv_rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN;
      ComPtr<ID3D11BlendState> patched;
      if (FAILED(device->CreateBlendState(&desc, patched.put())))
         return {};
      const std::lock_guard lock(state.mutex);
      return state.mv_blend_states.try_emplace(original.get(), State::MVBlendState{original, patched}).first->second.patched;
   }

   // The semantic name of an element (case insensitive, as DirectX matches them)
   inline bool SemanticEquals(const char* name, std::string_view semantic)
   {
      if (!name)
         return false;
      size_t i = 0;
      for (; i < semantic.size(); i++)
      {
         if (name[i] == '\0' || std::toupper((unsigned char)name[i]) != std::toupper((unsigned char)semantic[i]))
            return false;
      }
      return name[i] == '\0';
   }

   // Row-major 4x4 inverse in double precision (Gauss-Jordan, partial pivoting). False if singular.
   inline bool Invert4x4(const double in[16], double out[16])
   {
      double a[4][8] = {};
      for (int i = 0; i < 4; i++)
      {
         for (int j = 0; j < 4; j++)
            a[i][j] = in[i * 4 + j];
         a[i][4 + i] = 1.0;
      }
      for (int col = 0; col < 4; col++)
      {
         int pivot = col;
         for (int row = col + 1; row < 4; row++)
         {
            if (std::fabs(a[row][col]) > std::fabs(a[pivot][col]))
               pivot = row;
         }
         if (a[pivot][col] == 0.0)
            return false;
         if (pivot != col)
         {
            for (int j = 0; j < 8; j++)
               std::swap(a[pivot][j], a[col][j]);
         }
         const double d = a[col][col];
         for (int j = 0; j < 8; j++)
            a[col][j] /= d;
         for (int row = 0; row < 4; row++)
         {
            if (row == col)
               continue;
            const double f = a[row][col];
            for (int j = 0; j < 8; j++)
               a[row][j] -= f * a[col][j];
         }
      }
      for (int i = 0; i < 4; i++)
      {
         for (int j = 0; j < 4; j++)
            out[i * 4 + j] = a[i][4 + j];
      }
      return true;
   }

   // The reprojection of the fill (row vectors, see "Luma_Batman_MVFill.hlsl"): inverse(current VP) * previous VP, in double, so a point's
   // device depth at the current camera times it gives its clip at the previous one. Convention check: with previous == current the product is
   // the identity, so the motion vectors are exactly zero. Identity (zero camera motion) without a camera pair or if it can't be inverted.
   inline void GetReprojection(float out[16])
   {
      for (int i = 0; i < 16; i++)
         out[i] = (i % 5 == 0) ? 1.f : 0.f;
      float current_f[16] = {}, previous_f[16] = {};
      if (!ConstantCapture::GetCameraViewProjections(current_f, previous_f))
         return;
      double current[16], previous[16], inverse[16];
      for (int i = 0; i < 16; i++)
      {
         current[i] = double(current_f[i]);
         previous[i] = double(previous_f[i]);
      }
      if (!Invert4x4(current, inverse))
         return;
      double reprojection[16];
      for (int i = 0; i < 4; i++)
      {
         for (int j = 0; j < 4; j++)
         {
            double sum = 0.0;
            for (int k = 0; k < 4; k++)
               sum += inverse[i * 4 + k] * previous[k * 4 + j];
            reprojection[i * 4 + j] = sum;
         }
      }
      for (int i = 0; i < 16; i++)
      {
         if (!std::isfinite(reprojection[i]))
            return; // identity
      }
      for (int i = 0; i < 16; i++)
         out[i] = float(reprojection[i]);
   }

   // Fills the sentinel pixels of the target before DLSS (see "Luma_Batman_MVFill.hlsl"): reprojected from the scene depth "depth" (R32G8X24 typeless,
   // read as R32_FLOAT) when the toggle is on, else zeroed. Recorded on the context's current compute and output state: the caller restores
   // it. "width" and "height" are the render size. False if the fill can't run, then DLSS must not run either (the sentinel would reach it).
   inline bool Fill(ID3D11Device* device, ID3D11DeviceContext* context, State& state, ID3D11Resource* depth, ID3D11ComputeShader* shader, UINT width, UINT height)
   {
      const CreatingOwnObjects creating_own_objects; // the D3D objects below are the mod's (see "g_creating_own_objects")
      if (!shader || !state.texture.get() || !state.uav.get())
         return false;
      struct FillConstants
      {
         float reprojection[16];
         UINT reproject;
         UINT render_size[2]; // The render size (width, height): the fill covers the top left of the target (see the render scale in "main.cpp")
         UINT padding;
      };
      static_assert(sizeof(FillConstants) == 80, "The constant buffer is 5 float4");
      ComPtr<ID3D11ShaderResourceView> depth_srv;
      if (g_fill_enable && depth)
      {
         ComPtr<ID3D11Texture2D> depth_texture;
         if (SUCCEEDED(depth->QueryInterface(IID_PPV_ARGS(depth_texture.put()))))
         {
            D3D11_TEXTURE2D_DESC desc = {};
            depth_texture->GetDesc(&desc);
            if (desc.Format == DXGI_FORMAT_R32G8X24_TYPELESS)
            {
               const D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {.Format = DXGI_FORMAT_R32_FLOAT, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = {.MostDetailedMip = 0, .MipLevels = 1}};
               // Fails for a non typeless depth texture: the fill then only zeroes the sentinel pixels
               const HRESULT hr = device->CreateShaderResourceView(depth, &srv_desc, depth_srv.put());
               if (FAILED(hr))
                  LogOnce(reshade::log::level::warning, std::format("Batman: motion vectors fill depth SRV creation failed (0x{:08X}), zeroing the sentinel pixels instead of reprojecting", static_cast<unsigned int>(hr)));
            }
            else
            {
               LogOnce(reshade::log::level::warning, std::format("Batman: motion vectors fill depth format {} not accepted (expected R32G8X24 typeless), zeroing the sentinel pixels instead of reprojecting", int(desc.Format)));
            }
         }
      }
      const bool reproject = depth_srv.get() != nullptr;
      FillConstants constants = {};
      if (reproject)
         GetReprojection(constants.reprojection);
      else
      {
         for (int i = 0; i < 16; i++)
            constants.reprojection[i] = (i % 5 == 0) ? 1.f : 0.f;
      }
      constants.reproject = reproject ? 1u : 0u;
      constants.render_size[0] = width;
      constants.render_size[1] = height;

      if (!state.fill_constants.get())
      {
         const CD3D11_BUFFER_DESC desc(sizeof(FillConstants), D3D11_BIND_CONSTANT_BUFFER);
         if (FAILED(device->CreateBuffer(&desc, nullptr, state.fill_constants.put())))
            return false;
      }
      context->UpdateSubresource(state.fill_constants.get(), 0, nullptr, &constants, 0, 0);

      // The target is written through its UAV: unbind the output merger (the scene and the motion vectors may be bound as targets)
      context->OMSetRenderTargets(0, nullptr, nullptr);
      ID3D11Buffer* const buffer = state.fill_constants.get();
      ID3D11ShaderResourceView* const srv = depth_srv.get();
      ID3D11UnorderedAccessView* const uav = state.uav.get();
      context->CSSetConstantBuffers(0, 1, &buffer);
      context->CSSetShaderResources(0, 1, &srv);
      context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
      context->CSSetShader(shader, nullptr, 0);
      context->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
      ID3D11UnorderedAccessView* const null_uav = nullptr;
      ID3D11ShaderResourceView* const null_srv = nullptr;
      context->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
      context->CSSetShaderResources(0, 1, &null_srv);
      g_fill_dispatches_frame++;
      return true;
   }

   // Draws the scene draw "draw" (just recorded by ConstantCapture) with the motion vector shaders, its target at RT slot 4. Returns false if it isn't
   // a scene draw or is refused (the caller draws it normally, nothing has been changed then). The game's targets, shaders, input layout, VB 15 and
   // vertex constant buffers 9-13 are restored after the draw.
   template <typename SkinnedMap>
   bool TryDraw(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, DrawTargets& draw_targets, State& state,
      const SkinnedMap& skinned_previous, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, std::function<void()>* original_draw_dispatch_func)
   {
      if (!g_enable || !original_draw_dispatch_func || ConstantCapture::g_bloom_prefilter_seen || device_data.sr_type == SR::Type::None || device_data.sr_suppressed)
         return false;

      // Scene target: RT0 at output size, single sampled, no target at or above kLayout.target_slot, depth test on
      UINT width = 0, height = 0;
      const SceneTargetStatus target_status = CheckSceneTargets(native_device_context, draw_targets, device_data, width, height);
      if (target_status == SceneTargetStatus::NotScene)
         return false;
      if (target_status == SceneTargetStatus::NonSingleSampled)
      {
         g_refused_target_frame++;
         return false;
      }
      const NativeTargets& targets = draw_targets.Targets(native_device_context);

      // The target is cleared at the first scene draw of the frame (its creation holds no lock, the flag is read under the lock)
      if (!EnsureTarget(native_device, state, width, height))
         return false;
      bool clear_target = false;
      {
         const std::lock_guard lock(state.mutex);
         clear_target = !state.cleared;
         state.cleared = true;
      }
      if (clear_target)
      {
         const FLOAT sentinel[4] = {kSentinel, kSentinel, 0.f, 0.f};
         native_device_context->ClearRenderTargetView(state.rtv.get(), sentinel);
      }

      // Opaque scene draws only (refuse blended RT0 or color-write-disabled RT0); ensure RT4 writes RG without blending
      ComPtr<ID3D11BlendState> blend_state;
      FLOAT blend_factor[4] = {};
      UINT sample_mask = 0;
      native_device_context->OMGetBlendState(blend_state.put(), blend_factor, &sample_mask);
      ComPtr<ID3D11BlendState> mv_blend_state;
      if (blend_state.get())
      {
         D3D11_BLEND_DESC blend_desc = {};
         blend_state->GetDesc(&blend_desc);
         const UINT8 rt0_rgb = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
         if (blend_desc.RenderTarget[0].BlendEnable || (blend_desc.RenderTarget[0].RenderTargetWriteMask & rt0_rgb) == 0)
         {
            g_refused_blend_frame++;
            return false;
         }
         const D3D11_RENDER_TARGET_BLEND_DESC& mv_rt = blend_desc.IndependentBlendEnable ? blend_desc.RenderTarget[kLayout.target_slot] : blend_desc.RenderTarget[0];
         const UINT8 rg_mask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN;
         if (mv_rt.BlendEnable || (mv_rt.RenderTargetWriteMask & rg_mask) != rg_mask)
         {
            mv_blend_state = GetMVBlendState(native_device, state, blend_state, blend_desc);
            if (!mv_blend_state.get())
            {
               g_refused_blend_frame++;
               return false;
            }
         }
      }

      // Shaders
      const uint32_t vertex_hash = original_shader_hashes.vertex_shaders[0];
      const uint32_t pixel_hash = original_shader_hashes.pixel_shaders[0];
      // A draw without a (known) pixel shader or vertex shader, e.g. depth only: nothing to patch, drawn normally, no warning
      if (vertex_hash == 0xFFFFFFFF || pixel_hash == 0xFFFFFFFF || !cmd_list_data.pipeline_state_original_vertex_shader.handle || !cmd_list_data.pipeline_state_original_pixel_shader.handle)
      {
         g_refused_shader_frame++;
         return false;
      }
      const PatchedVertexShader vertex = GetVertexShader(native_device, device_data, state, cmd_list_data.pipeline_state_original_vertex_shader, vertex_hash);
      const PatchedPixelShader pixel = GetPixelShader(native_device, device_data, state, cmd_list_data.pipeline_state_original_pixel_shader, pixel_hash);
      if (!vertex.shader.get() || !pixel.shader.get())
      {
         g_refused_shader_frame++;
         return false;
      }
      ID3D11Buffer* const jitter = GetJitterBuffer(native_device, state);
      if (!jitter)
      {
         g_refused_shader_frame++;
         return false;
      }

      // Input layout: the game's, plus the previous position element when the vertex shader redirects one
      ComPtr<ID3D11InputLayout> input_layout;
      native_device_context->IAGetInputLayout(input_layout.put());
      ComPtr<ID3D11InputLayout> draw_layout = input_layout;
      const bool redirected = vertex.redirect.redirected;
      UINT source_slot = 0; // the redirected element's InputSlot
      if (redirected)
      {
         if (!input_layout.get())
         {
            g_refused_shader_frame++;
            return false;
         }
         // The augmented layout cache (by the game's layout and the vertex shader) is looked up first: a hit skips the element copy, the search and the creation
         bool cached = false;
         bool refused = false;
         {
            const std::lock_guard lock(state.mutex);
            if (const auto it = state.input_layouts.find(std::make_pair(input_layout.get(), vertex_hash)); it != state.input_layouts.end())
            {
               cached = true;
               refused = !it->second.augmented.get(); // also when the source element isn't in the layout
               draw_layout = it->second.augmented;
               source_slot = it->second.source_input_slot;
            }
         }
         if (cached)
         {
            if (refused)
            {
               g_refused_shader_frame++;
               return false;
            }
         }
         else
         {
            // The layout's elements (their semantic names owned by "elements", which outlives the descs built from them)
            std::vector<InputElement> elements;
            {
               const std::lock_guard lock(state.capture.mutex);
               const auto elements_it = state.capture.input_layout_elements.find(input_layout.get());
               if (elements_it == state.capture.input_layout_elements.end())
               {
                  g_refused_shader_frame++;
                  return false;
               }
               elements = elements_it->second;
            }
            std::vector<D3D11_INPUT_ELEMENT_DESC> descs;
            for (const InputElement& element : elements)
            {
               D3D11_INPUT_ELEMENT_DESC desc = element.desc;
               desc.SemanticName = element.semantic.c_str();
               descs.push_back(desc);
            }
            D3D11_INPUT_ELEMENT_DESC source_element = {};
            bool found = false;
            for (const D3D11_INPUT_ELEMENT_DESC& element : descs)
            {
               if (element.SemanticIndex == vertex.redirect.source_index && SemanticEquals(element.SemanticName, vertex.redirect.source_semantic))
               {
                  source_element = element;
                  found = true;
                  break;
               }
            }
            if (!found)
            {
               // Cached as refused: the next draws with this layout and vertex shader are refused without this search
               {
                  const std::lock_guard lock(state.mutex);
                  state.input_layouts.try_emplace(std::make_pair(input_layout.get(), vertex_hash), State::AugmentedLayout{input_layout, {}, 0});
               }
               g_refused_shader_frame++;
               return false;
            }
            source_slot = source_element.InputSlot;
            draw_layout = GetAugmentedInputLayout(native_device, state, input_layout, vertex_hash, descs, source_element, vertex);
            if (!draw_layout.get())
            {
               g_refused_shader_frame++;
               return false;
            }
         }
      }

      // The redirected element's vertex buffer: its previous copy if the buffer is skinned (and valid), else the same buffer
      ComPtr<ID3D11Buffer> source_vb;
      ComPtr<ID3D11Buffer> redirect_vb;
      UINT source_stride = 0;
      UINT source_offset = 0;
      if (redirected)
      {
         native_device_context->IAGetVertexBuffers(source_slot, 1, source_vb.put(), &source_stride, &source_offset);
         if (!source_vb.get())
         {
            g_refused_shader_frame++;
            return false;
         }
         redirect_vb = source_vb;
         const auto skinned_it = skinned_previous.find(source_vb.get());
         if (skinned_it != skinned_previous.end() && skinned_it->second.previous_valid && skinned_it->second.previous.get())
            redirect_vb = skinned_it->second.previous;
      }

      // The scene draw is recorded (its rows, and the previous frame's rows of the same draw): after the last refusal above
      ComPtr<ID3D11DeviceContext1> context_1;
      if (FAILED(native_device_context->QueryInterface(IID_PPV_ARGS(context_1.put()))))
         return false;
      thread_local ConstantCapture::PreviousConstants previous;
      {
         const BatmanPerf::Scope perf(BatmanPerf::Capture);
         ConstantCapture::RecordDraw(context_1.get(), vertex_hash, previous);
      }

      // Everything the draw changes is saved first: the output merger's targets (in "targets"), the shaders, the input layout, VB 15 and vertex constant buffers 9-13
      ComPtr<ID3D11VertexShader> saved_vertex_shader;
      ComPtr<ID3D11PixelShader> saved_pixel_shader;
      native_device_context->VSGetShader(saved_vertex_shader.put(), nullptr, nullptr);
      native_device_context->PSGetShader(saved_pixel_shader.put(), nullptr, nullptr);
      ComPtr<ID3D11Buffer> saved_vb;
      UINT saved_vb_stride = 0;
      UINT saved_vb_offset = 0;
      native_device_context->IAGetVertexBuffers(kPreviousPositionInputSlot, 1, saved_vb.put(), &saved_vb_stride, &saved_vb_offset);
      BoundConstantBuffers<5> saved_cbs; // slots 9-13
      context_1->VSGetConstantBuffers1(kLayout.jitter_slot, 5, saved_cbs.buffers, saved_cbs.first, saved_cbs.num);
      // The game's current vertex constant buffers 0-3: the fallback of the previous copies
      BoundConstantBuffers<kVertexSlots> current_cbs;
      context_1->VSGetConstantBuffers1(0, kVertexSlots, current_cbs.buffers, current_cbs.first, current_cbs.num);

      // b10-b13: the previous frame's constants of the same draw where they differ from the current ones, else the game's current buffers
      for (const auto& [current_slot, previous_slot] : kLayout.previous_slots)
      {
         const UINT slot = current_slot;
         const ConstantCapture::PreviousConstants::Slot& previous_constants = previous.slots[slot];
         ID3D11Buffer* buffer = nullptr;
         if (previous_constants.has_previous && !previous_constants.same_as_current)
         {
            buffer = GetPreviousBuffer(native_device, state, slot);
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            if (buffer && SUCCEEDED(native_device_context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            {
               const size_t bytes = (std::min)(size_t(previous_constants.size), size_t(kMaxConstantBytes));
               std::memcpy(mapped.pData, previous.bytes.data() + previous_constants.offset, bytes);
               native_device_context->Unmap(buffer, 0);
            }
            native_device_context->VSSetConstantBuffers(previous_slot, 1, &buffer);
         }
         else
         {
            buffer = current_cbs.buffers[slot];
            context_1->VSSetConstantBuffers1(previous_slot, 1, &buffer, &current_cbs.first[slot], &current_cbs.num[slot]);
         }
      }
      native_device_context->VSSetConstantBuffers(kLayout.jitter_slot, 1, &jitter);

      // The motion vector target at RT slot 4, the game's targets before it (its slots 2-3 may be null) and its depth view
      ID3D11RenderTargetView* draw_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      for (UINT slot = 0; slot < kLayout.target_slot; slot++)
         draw_rtvs[slot] = targets.rtvs[slot];
      draw_rtvs[kLayout.target_slot] = state.rtv.get();
      native_device_context->OMSetRenderTargets(kLayout.target_slot + 1, draw_rtvs, targets.dsv);

      native_device_context->VSSetShader(vertex.shader.get(), nullptr, 0);
      native_device_context->PSSetShader(pixel.shader.get(), nullptr, 0);
      native_device_context->IASetInputLayout(draw_layout.get());
      if (redirected)
      {
         ID3D11Buffer* const previous_vb = redirect_vb.get();
         native_device_context->IASetVertexBuffers(kPreviousPositionInputSlot, 1, &previous_vb, &source_stride, &source_offset);
         if (redirect_vb.get() != source_vb.get())
            g_skinned_prev_bound_frame++;
      }

      if (mv_blend_state.get())
         native_device_context->OMSetBlendState(mv_blend_state.get(), blend_factor, sample_mask);

      (*original_draw_dispatch_func)();
      g_drawn_frame++;

      // Restored: the targets, blend state, shaders, input layout, VB 15 and constant buffers 9-13
      if (mv_blend_state.get())
         native_device_context->OMSetBlendState(blend_state.get(), blend_factor, sample_mask);
      native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets.rtvs, targets.dsv);
      native_device_context->VSSetShader(saved_vertex_shader.get(), nullptr, 0);
      native_device_context->PSSetShader(saved_pixel_shader.get(), nullptr, 0);
      native_device_context->IASetInputLayout(input_layout.get());
      ID3D11Buffer* const restored_vb = saved_vb.get();
      native_device_context->IASetVertexBuffers(kPreviousPositionInputSlot, 1, &restored_vb, &saved_vb_stride, &saved_vb_offset);
      context_1->VSSetConstantBuffers1(kLayout.jitter_slot, 5, saved_cbs.buffers, saved_cbs.first, saved_cbs.num);
      return true;
   }
   // "init_pipeline" (all builds): copies the elements of the input layout subobject, keyed by the layout (the pipeline handle, as Core does in development builds)
   inline void OnInitPipelineInputLayout(State& state, uint32_t subobject_count, const reshade::api::pipeline_subobject* subobjects, reshade::api::pipeline pipeline)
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
               element.desc.SemanticIndex = input.location; // Unnamed elements are TEXCOORD by location (as Core does)
            elements.push_back(std::move(element));
         }
         const std::lock_guard lock(state.capture.mutex);
         state.capture.input_layout_elements[reinterpret_cast<ID3D11InputLayout*>(uintptr_t(pipeline.handle))] = std::move(elements);
         return;
      }
   }

   // Pixel shaders classified as the depth prepass family so far (exposed to the MCP as "rs.prepass_family_shaders")
   inline uint32_t g_prepass_family_shaders = 0;
   // Whether the pipeline (the game's original pixel shader's handle) is in the prepass family
   inline bool IsPrepassFamily(State& state, uint64_t pipeline_handle)
   {
      const std::lock_guard lock(state.capture.mutex);
      return state.capture.prepass_family.contains(pipeline_handle);
   }

   // "init_pipeline" (all builds): copies the bytecode of a VS or PS pipeline (once, at creation), keyed by the pipeline handle
   inline void OnInitPipelineShaderBytecode(State& state, uint32_t subobject_count, const reshade::api::pipeline_subobject* subobjects, reshade::api::pipeline pipeline)
   {
      if (g_creating_own_objects)
         return;
      for (uint32_t i = 0; i < subobject_count; i++)
      {
         const reshade::api::pipeline_subobject& subobject = subobjects[i];
         if ((subobject.type != reshade::api::pipeline_subobject_type::vertex_shader && subobject.type != reshade::api::pipeline_subobject_type::pixel_shader) || !subobject.data)
            continue;
         const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
         if (!desc->code || desc->code_size == 0)
            return;
         const auto* code = static_cast<const uint8_t*>(desc->code);
         std::vector<uint8_t> copy(code, code + desc->code_size);
         const bool prepass_family = subobject.type == reshade::api::pipeline_subobject_type::pixel_shader && BatmanPrepassFamily::Classify(code, desc->code_size);
         const std::lock_guard lock(state.capture.mutex);
         state.capture.pipeline_bytecode[pipeline.handle] = std::move(copy);
         if (prepass_family && state.capture.prepass_family.insert(pipeline.handle).second)
            g_prepass_family_shaders++;
         return;
      }
   }

   // "destroy_pipeline" (all builds): forgets the elements and the bytecode of a destroyed pipeline (its address can come back)
   inline void OnDestroyPipelineInputLayout(State& state, reshade::api::pipeline pipeline)
   {
      const std::lock_guard lock(state.capture.mutex);
      state.capture.input_layout_elements.erase(reinterpret_cast<ID3D11InputLayout*>(uintptr_t(pipeline.handle)));
      state.capture.pipeline_bytecode.erase(pipeline.handle);
      if (state.capture.prepass_family.erase(pipeline.handle) > 0 && g_prepass_family_shaders > 0)
         g_prepass_family_shaders--;
   }
} // namespace BatmanMotionVectors
