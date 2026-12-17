#pragma once

// Motion vectors, step c (C++ half): the motion vector target, and the opaque model draws that write it.
// - The target (R16G16_FLOAT, UV space, previous minus current) is the size of the scene render target; the frame's first world draw clears it to a
//   sentinel meaning "no motion written" (the later fill step replaces it with the camera reprojection).
// - An eligible model draw (see "TryDraw()") is drawn with the target at RT1, the previous frame's model buffers at VS t8-t11 and a per renderer
//   constant buffer at b10 (VS and PS), then everything is put back. The shaders expect exactly this layout ("Constants", "kFirstPreviousSlot").
// - All of it (the draws, the sentinel clear, the model history copies and remap uploads) only runs while "IsActive()": a consumer (upscaler, motion
//   blur) asked for motion vectors in the last frame ("g_requested"), or in DEVELOPMENT "g_dev_force".
// Passes: the first person view model is drawn after a mid frame depth clear of the scene's depth buffer with its own camera, so the model draws are
// counted in passes (0 = with the world, +1 per clear after the first world draw) and every (renderer, pass) has its own b10 with the cameras the draws bound.
// Renderer 0 = MD (objects), 1 = MM (characters), as in "object_identity.h" and "motion_history.h".
//
// Threading: "State::mutex" guards the flags and the target handles, never held across a D3D call (ReShade raises events from inside them). The draws and
// the present run on the render thread; the "g_*_frame" counters are plain integers for the MCP (see "motion_history.h").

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
   constexpr float kSentinel = 32768.f; // Exactly representable in float16
   constexpr UINT kConstantsSlot = 10;  // b10, VS and PS
   constexpr UINT kFirstPreviousSlot = 8; // VS t8 previous draw commands, t9 previous nodes, t10 previous t3 buffer, t11 remap
   constexpr UINT kPreviousSlots = 4;
   constexpr uint32_t kObjectPixelShaders[] = {0xF9570072, 0xB93962EF};

   // The "mv.*" counters (MCP): the last finished frame's values
   inline bool g_enable = true; // "MV Draws": off, nothing here happens
   // Set every frame by the consumers of the motion vectors (upscaler, motion blur): true while they want them, false otherwise. The work starts the
   // frame after the first request (the first active frame has no object history: its objects get no motion of their own).
   inline std::atomic<bool> g_requested{false};
#if DEVELOPMENT
   // "MV Force" (dev): keep everything on without a consumer, for the MCP and the warp test. Off by default so the consumer gate (activation, deactivation,
   // history drop, release of the target) runs in development builds too; the toggle stays registered to raise it for an inspection.
   inline bool g_dev_force = false;
#endif

   // Whether the motion vectors are produced: draws, sentinel clear, model history copies, remap and b10 uploads. The mod's fill follows it too.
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
   inline uint32_t g_refused_mismatch_frame = 0, g_refused_mismatch_last_frame = 0; // Draws whose t1-t3 aren't their renderer's first draw's
   // Constant uploads (all builds) whose bound camera differs from the pass's camera record (pass 0's is the world draw's, see "GetPassConstants()")
   inline uint32_t g_camera_differs_frame = 0, g_camera_differs_last_frame = 0;

   constexpr int kMaxPasses = SS2MotionHistory::kMaxPasses;
   constexpr int kConstantsSets = 3; // b10 sets: renderer 0 (MD), 1 (MM), 2 (sprites)

   // The current pass (events can come from any thread)
   inline std::atomic<uintptr_t> g_scene_dsv = 0; // The depth view bound at the frame's first world draw
   inline std::atomic<bool> g_world_seen = false;
   inline std::atomic<uint32_t> g_pass = 0;

   // Set by the game mod: called right before the clear that starts pass 1 (the world depth still intact), for the motion vector fill (see "motion_fill.h").
   // Only while "IsActive()".
   inline void (*g_before_pass_one_clear)(reshade::api::command_list* cmd_list, reshade::api::resource_view dsv) = nullptr;

   // The "clear_depth_stencil_view" event: a depth clear of the scene's depth buffer after the frame's first world draw starts the next pass
   inline bool OnClearDepthStencilView(reshade::api::command_list* cmd_list, reshade::api::resource_view dsv, const float* depth, const uint8_t* /*stencil*/, uint32_t /*rect_count*/, const reshade::api::rect* /*rects*/)
   {
      if (depth && dsv.handle != 0 && g_world_seen.load() && dsv.handle == g_scene_dsv.load())
      {
         uint32_t pass = g_pass.load();
         if (pass == 0 && g_before_pass_one_clear && IsActive())
            g_before_pass_one_clear(cmd_list, dsv);
         while (pass < uint32_t(kMaxPasses - 1) && !g_pass.compare_exchange_weak(pass, pass + 1)) {}
      }
      return false; // Never cancels the clear
   }

   // Once, from "OnInit()" (all builds). ReShade can init the addon more than once.
   inline void RegisterEvents()
   {
      static bool registered = false;
      if (std::exchange(registered, true))
         return;
      SS2MotionHistory::g_is_active = &IsActive;
      SS2ObjectIdentity::g_is_active = &IsActive;
      reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(OnClearDepthStencilView);
   }

   // The game's view projection of a camera, composed in double: clip = M * (world, 1), M[row][column]. "rows" are the RenderView rows (0-3 projection, 4-7 view),
   // the matrices being stored as the game's VS reads them (the rows are matrix columns): column j of M = sum over k of (projection column k = rows[k]) *
   // (view column j)[k]. "zero_translation": the view's translation is dropped (the game draws the sky like that). Used for b10 and by "motion_fill.h".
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

   // b10 as the shaders read it ("cbuffer SS2MotionVectors" in "Includes/SS2MotionVectors.hlsl"): the cameras' view projections, row major, composed in double
   // MV layout switch: "ENABLE_SS2_MOTION_VECTORS" in the shaders is always 1 in a build (the header errors otherwise): this file's RT1, UAV and t8-t11 bindings are its layout.
   struct Constants
   {
      float cur_view_proj[4][4];  // This frame's, clip = M * (world, 1)
      float prev_view_proj[4][4]; // Last frame's (= current without camera history)
      uint32_t object_history_valid;
      uint32_t enabled; // 1: the draw writes the motion vector target (the shaders skip the math when the buffer isn't bound or this is 0)
      uint32_t character; // 1: the pixel shader writes 1 to the character mask (RT2), else 0 (creatures: renderer MM in pass 0)
      uint32_t pad;
   };
   static_assert(sizeof(Constants) == 144, "b10 layout is fixed by the shaders");
   static_assert(offsetof(Constants, prev_view_proj) == 64 && offsetof(Constants, object_history_valid) == 128 && offsetof(Constants, enabled) == 132, "b10 layout is fixed by the shaders");

   namespace Detail
   {
      // The blend state clones the model draws use: the game's state with RT1 (the motion vectors) written without blending (by the original state's
      // pointer; the clone holds a reference to the original so its address can't come back for another state while it is cached).
      struct BlendClone
      {
         ComPtr<ID3D11BlendState> original;
         ComPtr<ID3D11BlendState> clone;
      };
      inline std::mutex g_blend_clones_mutex;
      inline std::unordered_map<ID3D11BlendState*, BlendClone> g_blend_clones;
      constexpr size_t kMaxBlendClones = 512;

      // The device is going away: the clones (and the game's blend states they keep alive) go with it, not at process exit
      inline void ReleaseBlendClones()
      {
         std::unordered_map<ID3D11BlendState*, BlendClone> dropped; // Released after the lock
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
      ComPtr<ID3D11UnorderedAccessView> uav; // Null without typed load support (the fill needs it)
      // Creature pixels (1 where a skinned character was drawn, last), R8, the vector target's size and lifetime; read by the blur for its own strength
      ComPtr<ID3D11Texture2D> character_mask;
      ComPtr<ID3D11RenderTargetView> character_mask_rtv;
      ComPtr<ID3D11ShaderResourceView> character_mask_srv;
      UINT width = 0, height = 0;
      std::atomic<bool> cleared = false; // The first world draw of this frame was seen (the sentinel clear happened if it was active)
      std::atomic<bool> sentinel_cleared = false; // The target holds this frame's sentinel (drawn on and filled only then)
      ComPtr<ID3D11DepthStencilView> scene_dsv; // The depth view bound at the frame's first world draw, only while the vectors are active (the shared state cache reads it)
      ComPtr<ID3D11Resource> scene_resource;    // The render target of the frame's first world draw, the one the vector target was sized for (published for the users of the scene target)
      bool was_active = false;                  // "IsActive()" at the last present (render thread only)
      ComPtr<ID3D11Buffer> constants_buffer[kConstantsSets][kMaxPasses]; // Per renderer, plus the sprites' (see "sprite_motion_vectors.h")
      bool constants_updated[kConstantsSets][kMaxPasses] = {}; // Uploaded this frame

      // The device data is going away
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
      // What the last draws' render target was (pointer, low bit: it is the scene target), to skip the resource queries of the next draws with the same
      // one. Dropped when the target changes and at present.
      inline std::atomic<uintptr_t> g_target_cache = 0;
      inline std::atomic<uintptr_t> g_depth_cache = 0;     // The same for the depth state: low bit = depth written
      inline std::atomic<uintptr_t> g_nonscene_target = 0; // A render target the world draw probe found not to be the scene
      // The objects the three cache keys above point to, held until present so an address can't come back for another object within the frame (render thread only)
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
         ComPtr<ID3D11Texture2D> mask_texture;
         ComPtr<ID3D11RenderTargetView> mask_rtv;
         ComPtr<ID3D11ShaderResourceView> mask_srv;
         const bool created = SUCCEEDED(native_device->CreateTexture2D(&desc, nullptr, texture.put())) && SUCCEEDED(native_device->CreateRenderTargetView(texture.get(), nullptr, rtv.put())) && SUCCEEDED(native_device->CreateShaderResourceView(texture.get(), nullptr, srv.put()));
         const CD3D11_TEXTURE2D_DESC mask_desc(DXGI_FORMAT_R8_UNORM, width, height, 1, 1, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
         const bool mask_created = created && SUCCEEDED(native_device->CreateTexture2D(&mask_desc, nullptr, mask_texture.put())) && SUCCEEDED(native_device->CreateRenderTargetView(mask_texture.get(), nullptr, mask_rtv.put())) && SUCCEEDED(native_device->CreateShaderResourceView(mask_texture.get(), nullptr, mask_srv.put()));
         if (created && typed_uav_load)
            native_device->CreateUnorderedAccessView(texture.get(), nullptr, uav.put()); // Null on failure: only the fill is refused
         const std::lock_guard lock(state.mutex);
         state.texture = created ? std::move(texture) : nullptr;
         state.rtv = created ? std::move(rtv) : nullptr;
         state.srv = created ? std::move(srv) : nullptr;
         state.uav = created ? std::move(uav) : nullptr;
         // Without the mask the draws keep RT2 unbound and the blur no creature strength: the vectors still work
         state.character_mask = mask_created ? std::move(mask_texture) : nullptr;
         state.character_mask_rtv = mask_created ? std::move(mask_rtv) : nullptr;
         state.character_mask_srv = mask_created ? std::move(mask_srv) : nullptr;
         state.width = created ? width : 0;
         state.height = created ? height : 0;
         state.cleared = false; // A new target holds nothing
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

      // Null if the clone can't be made (the draw is then left alone). Call without the lock.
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
         // RT2 (the character mask): written (red) without blending, so the flag lands as is
         D3D11_RENDER_TARGET_BLEND_DESC& character = desc.RenderTarget[2];
         character = mv;
         character.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED;
         ComPtr<ID3D11BlendState> clone;
         if (FAILED(native_device->CreateBlendState(&desc, clone.put())))
            return nullptr;
         std::unordered_map<ID3D11BlendState*, BlendClone> dropped; // Released after the lock
         {
            const std::lock_guard lock(g_blend_clones_mutex);
            if (g_blend_clones.size() >= kMaxBlendClones)
               dropped.insert(g_blend_clones.extract(g_blend_clones.begin())); // One entry out (an arbitrary one), not the whole cache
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

   // Every graphics draw ("OnDrawOrDispatch()", after "SS2MotionHistory::OnDraw()"): the frame's first world draw (the scene is the render target
   // it draws to) starts the frame's passes and, while the motion vectors are needed, sizes the target and clears it to the sentinel.
   inline void OnDraw(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, State& state, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes)
   {
      if (!g_enable || state.cleared.load(std::memory_order_relaxed) || !original_shader_hashes.Contains(SS2MotionHistory::kWorldVertexShader, reshade::api::shader_stage::vertex))
         return;
      ComPtr<ID3D11RenderTargetView> scene_rtv;
      ComPtr<ID3D11DepthStencilView> scene_dsv;
      native_device_context->OMGetRenderTargets(1, scene_rtv.put(), scene_dsv.put());
      if (!scene_rtv)
         return;
      if (uintptr_t(scene_rtv.get()) == Detail::g_nonscene_target.load(std::memory_order_relaxed)) // Probed already this frame
         return;
      ComPtr<ID3D11Resource> scene_resource;
      scene_rtv->GetResource(scene_resource.put());
      ComPtr<ID3D11Texture2D> scene_texture;
      if (!scene_resource || FAILED(scene_resource->QueryInterface(scene_texture.put())))
         return;
      D3D11_TEXTURE2D_DESC scene_desc;
      scene_texture->GetDesc(&scene_desc);
      if (scene_desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || scene_desc.SampleDesc.Count != 1) // Not the scene: try the next world draw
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
         state.scene_dsv = active ? scene_dsv : nullptr; // Not kept while nothing consumes the vectors (the cache of the trigger draws tests it)
         state.scene_resource = scene_resource;
         state.cleared = true;
      }
      // The passes are followed even when the motion vectors aren't needed (the model draws of the passes' cameras are used by other steps)
      g_pass = 0;
      g_scene_dsv = uintptr_t(scene_dsv.get());
      g_world_seen = true;
      if (!active)
         return; // The target (if any) holds an older frame: nothing may read it
      const float sentinel[4] = {kSentinel, kSentinel, 0.f, 0.f};
      native_device_context->ClearRenderTargetView(mv_rtv.get(), sentinel);
      if (mask_rtv)
      {
         const float no_character[4] = {};
         native_device_context->ClearRenderTargetView(mask_rtv.get(), no_character);
      }
      state.sentinel_cleared = true;
   }

   // The b10 of a (constants set, pass): uploaded once per frame at its first draw (with the camera that draw is drawn with, against the same pass of last
   // frame: the current one when that pass had no camera last frame or the frame is a camera cut, so no camera motion).
   // Pass 0's camera record belongs to the world draw ("SS2MotionHistory::Detail::ReadCamera()", the authoritative source, also used by the fill, the blur, the
   // depth conversion and the upscaler): an upload never overwrites it. Passes 1 and up have no world draw: the first upload that finds the record empty sets it.
   // An upload whose bound camera differs from the pass's record is counted ("g_camera_differs_frame").
   // Null if the buffer can't be created. Call without the locks.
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
         // The camera this draw is drawn with (cb0 as bound; the world camera if that has no complete shadow), against the same pass of last frame
         SS2MotionHistory::Camera current = SS2MotionHistory::Detail::ReadBoundCamera(native_device_context);
         Constants constants = {};
         {
            const std::lock_guard lock(history.mutex);
            if (!current.valid)
               current = history.current_camera;
            SS2MotionHistory::Camera& record = history.pass_current[pass];
            if (!record.valid)
               record = current; // Passes 1 and up (pass 0's world draw had no complete camera shadow: nothing better to record)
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
         constants.character = (r == 1 && pass == 0) ? 1 : 0; // Creatures (renderer MM) of the world pass only: rigid objects and the view model (pass 1+) reset the mask
         native_device_context->UpdateSubresource(constants_buffer, 0, nullptr, &constants, 0, 0);
      }
      return constants_buffer;
   }

   // A model draw (the caller has not drawn it yet): if it is eligible it is drawn here with the motion vector outputs and this returns "Replaced",
   // else it returns "None" and the caller draws it normally. "before_draw" runs right before the draw (the core's per draw setup of a replaced draw).
   inline DrawOrDispatchOverrideType TryDraw(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, SS2MotionHistory::DeviceState& history, State& state, CommandListData& cmd_list_data, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, const std::function<void()>& original_draw_dispatch_func, const std::function<void()>& before_draw)
   {
      if (!original_draw_dispatch_func || !IsActive())
         return DrawOrDispatchOverrideType::None;
      const int r = SS2MotionHistory::Detail::RendererOfVertexShader(original_shader_hashes);
      if (r < 0)
         return DrawOrDispatchOverrideType::None;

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

      ComPtr<ID3D11RenderTargetView> mv_rtv, mask_rtv;
      UINT mv_width, mv_height;
      {
         const std::lock_guard lock(state.mutex);
         mv_rtv = state.rtv;
         mask_rtv = state.character_mask_rtv;
         mv_width = state.width;
         mv_height = state.height;
      }
      bool scene_target = original_rtv && mv_rtv && !other_targets && state.sentinel_cleared.load(std::memory_order_relaxed); // Not cleared: it turned on mid frame
      if (scene_target)
      {
         // The resource queries are cached per render target (dropped when the motion vector target is recreated and at present)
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
            depth_written = (cached & 1) != 0; // The same state as the last draw's (cached per state, dropped at present)
         }
         else
         {
            D3D11_DEPTH_STENCIL_DESC depth_desc = {};
            if (depth_state)
               depth_state->GetDesc(&depth_desc);
            else
               depth_desc = CD3D11_DEPTH_STENCIL_DESC(D3D11_DEFAULT); // The default state: depth on, written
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

      // Blending doesn't matter: motion follows depth writes, so blended draws that write depth get motion too (counted in "g_drawn_blended_frame").
      // The draw gets a clone of the blend state that writes RT1 without blending.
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

      // The renderer's b10 of the pass: uploaded once per frame, at its first eligible draw (the history flags were set by "SS2MotionHistory::OnDraw()" just before)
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
         // This draw's t1-t3 aren't the buffers the renderer's previous buffers and remap were made from (the guess that the EMM shader belongs to renderer
         // MM, or a double buffered renderer): drawn as usual, the fill gives it the camera motion
         g_refused_mismatch_frame++;
         return DrawOrDispatchOverrideType::None;
      }
      ID3D11Buffer* const constants_buffer = GetPassConstants(native_device, native_device_context, history, state, r, pass, object_history_valid);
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

      // RT0 unchanged, RT1 the motion vectors, RT2 the character mask (if it exists). The UAVs stay (the boost mask lives at u3/u4, after the targets).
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

      // Put everything back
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

   // At present: the frame's counters are published, the per frame flags reset.
   inline void OnPresent(State& state)
   {
      // The consumers turned off: the target, the constants and the blend clones go (the next activation recreates them; a reference on the game's textures
      // isn't kept for a feature that is off). Nothing else holds them: the fill, blur and upscaler only use them while "IsActive()".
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
