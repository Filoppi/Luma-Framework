#pragma once

// Motion vectors, step b: what the next frame needs to know about this one. Nothing reads it yet, nothing rendered changes.
// - The model renderers' GPU buffers (VS t1 draw commands, t2 node matrices, t3 normals/quats): the ones the frame's model draws bind are copied to
//   mod owned "previous" buffers at present, with a per renderer buffer (typed R32_SINT, "remap[command] = last frame's command") from "object_identity.h".
// - The camera: the game's "RenderView" constant buffer (VS cb0, 976 bytes) is rewritten many times per frame, so its writes are shadowed on the CPU
//   (the game's maps go to our staging copy, copied on to the real mapping at Unmap, as in Batman's "constant_capture.h"). Only that size of buffer.
// Renderer 0 = "darkMDRendererLocal" (objects), 1 = "darkMMRendererLocal" (world models, characters), as in "object_identity.h".
//
// Threading: the per renderer state and the cameras are guarded by "DeviceState::mutex", the shadows by "g_shadows_mutex". Neither is ever held across a
// D3D call (ReShade raises events from inside them, which re-enter the mod).

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

#include "jitter.h"

namespace SS2MotionHistory
{
   constexpr uint32_t kModelVertexShaders[2][2] = {{0x6FEB3DA7, 0}, {0x7C33A70C, 0x7FCE6D95}}; // MD, MM (0 = unused)
   constexpr uint32_t kWorldVertexShader = 0x7058B57C;                                           // The first scene pass of every frame
   constexpr UINT kFirstModelSlot = 1;                                                           // VS t1..t3
   constexpr UINT kModelSlots = 3;
   constexpr UINT kRenderViewByteWidth = 976;
   constexpr size_t kRenderViewMatrixBytes = 8 * 16;    // Rows 0-3 projection, 4-7 view
   constexpr size_t kRenderViewOriginOffset = 52 * 16;  // Rows 52-56: view origin, size, scale, bounds
   constexpr uint32_t kMinRemapElements = 256;
   constexpr int kMaxPasses = 4; // Model passes: 0 = with the world, then one more after each mid frame depth clear of the scene (the first person view model)

   // The camera of a frame as the vertex shaders read it (row-major float4 rows of "RenderView")
   struct Camera
   {
      float rows[8][4] = {};
      float origin_etc[5][4] = {};
      bool valid = false;
   };

   // The "mv.*" counters (MCP): the last finished frame's values
   inline uint32_t g_prev_valid_last_frame[2] = {};
   inline uint32_t g_remap_valid_last_frame[2] = {};
   inline uint32_t g_resized_last_frame = 0;
   inline uint32_t g_buffer_mismatch_last_frame = 0;
   inline uint32_t g_camera_valid_last_frame = 0;
   inline uint32_t g_camera_moved_last_frame = 0;
   inline uint32_t g_cb_shadows_last_frame = 0;

   namespace Detail
   {
      // A "RenderView" constant buffer's CPU copy. "bytes" is its last known contents; "staging" is the memory the game writes while it is mapped
      // (the real mapped pointer is only written at Unmap, never read).
      struct Shadow
      {
         std::vector<uint8_t> bytes;
         std::vector<uint8_t> staging;
         void* mapped = nullptr;
         uint64_t mapped_offset = 0;
         size_t mapped_length = 0;
         bool valid = false; // "bytes" hold a complete rewrite
      };
      inline std::mutex g_shadows_mutex;
      inline std::unordered_map<uint64_t, Shadow> g_shadows; // By raw ID3D11Buffer*

      // The buffer behind a resource handle if it is a constant buffer of the camera's size (false otherwise)
      inline bool IsRenderViewBuffer(uint64_t handle)
      {
         if (handle == 0)
            return false;
         ID3D11Resource* const resource = reinterpret_cast<ID3D11Resource*>(uintptr_t(handle));
         D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
         resource->GetType(&dimension);
         if (dimension != D3D11_RESOURCE_DIMENSION_BUFFER)
            return false;
         D3D11_BUFFER_DESC desc = {};
         static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
         return (desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) != 0 && desc.ByteWidth == kRenderViewByteWidth;
      }

      constexpr size_t kProjectionBytes = 4 * 16; // Rows 0-3

      // Writes the jittered rows 0-3 of the camera in "bytes" (the whole 976 bytes, unjittered) to "destination" (the first 64 bytes of the GPU copy)
      inline bool JitterProjection(uint8_t* destination, const std::vector<uint8_t>& bytes)
      {
         if (!SS2Jitter::IsActive() || bytes.size() != kRenderViewByteWidth)
            return false;
         float rows[16];
         std::memcpy(rows, bytes.data(), sizeof(rows));
         float width, height;
         std::memcpy(&width, bytes.data() + 52 * 16 + 12, sizeof(float)); // Row 52.w
         std::memcpy(&height, bytes.data() + 53 * 16, sizeof(float));      // Row 53.x
         if (!SS2Jitter::PatchProjectionRows(rows, width, height))
            return false;
         std::memcpy(destination, rows, sizeof(rows));
         return true;
      }

      inline bool SrvDescEqual(const D3D11_SHADER_RESOURCE_VIEW_DESC& a, const D3D11_SHADER_RESOURCE_VIEW_DESC& b)
      {
         if (a.Format != b.Format || a.ViewDimension != b.ViewDimension)
            return false;
         if (a.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX)
            return a.BufferEx.FirstElement == b.BufferEx.FirstElement && a.BufferEx.NumElements == b.BufferEx.NumElements && a.BufferEx.Flags == b.BufferEx.Flags;
         return a.Buffer.FirstElement == b.Buffer.FirstElement && a.Buffer.NumElements == b.Buffer.NumElements;
      }

      inline bool BufferDescMatches(const D3D11_BUFFER_DESC& a, const D3D11_BUFFER_DESC& b)
      {
         return a.ByteWidth == b.ByteWidth && a.StructureByteStride == b.StructureByteStride && a.MiscFlags == b.MiscFlags;
      }

      inline void ResolveBuffer(ID3D11ShaderResourceView* srv, ComPtr<ID3D11Buffer>& buffer)
      {
         buffer.reset();
         ComPtr<ID3D11Resource> resource;
         srv->GetResource(resource.put());
         if (resource)
            resource->QueryInterface(buffer.put());
      }

      // The model renderer a draw's vertex shader belongs to (-1 if none)
      inline int RendererOfVertexShader(const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes)
      {
         for (int r = 0; r < 2; r++)
         {
            for (const uint32_t hash : kModelVertexShaders[r])
            {
               if (hash != 0 && original_shader_hashes.Contains(hash, reshade::api::shader_stage::vertex))
                  return r;
            }
         }
         return -1;
      }
   } // namespace Detail

   // The "map_buffer_region" event, before the game's Map returns: a write_discard or write_only map of the camera's buffer is redirected to a staging
   // copy of the mapped range, seeded from the shadow (the bytes the game leaves alone keep their value). Copied to the real mapping at Unmap.
   inline void OnMapBufferRegion(reshade::api::device* /*device*/, reshade::api::resource resource, uint64_t offset, uint64_t size, reshade::api::map_access access, void** data)
   {
      if (!data || !*data)
         return;
      const bool discard = access == reshade::api::map_access::write_discard;
      if (!discard && access != reshade::api::map_access::write_only)
         return;
      if (discard && offset != 0)
         return;
      if (offset >= kRenderViewByteWidth || !Detail::IsRenderViewBuffer(resource.handle))
         return;
      const std::lock_guard lock(Detail::g_shadows_mutex);
      Detail::Shadow& shadow = Detail::g_shadows[resource.handle];
      if (shadow.bytes.size() != kRenderViewByteWidth)
      {
         // A destroyed buffer's address can come back: start over
         shadow.bytes.assign(kRenderViewByteWidth, 0);
         shadow.valid = false;
      }
      if (shadow.mapped)
         return; // Not expected (a buffer can't be mapped twice): leave the game's pointer alone
      const uint64_t remaining = uint64_t(kRenderViewByteWidth) - offset;
      const uint64_t length = discard ? kRenderViewByteWidth : (size == 0 ? remaining : (std::min)(size, remaining));
      shadow.mapped_offset = offset;
      shadow.mapped_length = size_t(length);
      shadow.staging.assign(shadow.bytes.begin() + size_t(offset), shadow.bytes.begin() + size_t(offset + length));
      shadow.mapped = *data;
      *data = shadow.staging.data();
   }

   // The "unmap_buffer_region" event, before the game's Unmap: the staging copy goes to the real mapping and to the shadow.
   inline void OnUnmapBufferRegion(reshade::api::device* /*device*/, reshade::api::resource resource)
   {
      const std::lock_guard lock(Detail::g_shadows_mutex);
      const auto it = Detail::g_shadows.find(resource.handle);
      if (it == Detail::g_shadows.end() || !it->second.mapped)
         return;
      Detail::Shadow& shadow = it->second;
      uint8_t* const mapped = static_cast<uint8_t*>(std::exchange(shadow.mapped, nullptr));
      std::memcpy(mapped, shadow.staging.data(), shadow.mapped_length);
      std::memcpy(shadow.bytes.data() + shadow.mapped_offset, shadow.staging.data(), shadow.mapped_length);
      // The GPU copy of the projection rows gets the jitter (when the write covers them), the shadow keeps the game's values
      if (shadow.mapped_offset == 0 && shadow.mapped_length >= Detail::kProjectionBytes)
         Detail::JitterProjection(mapped, shadow.bytes);
      if (shadow.mapped_offset == 0 && shadow.mapped_length == shadow.bytes.size())
         shadow.valid = true; // A whole rewrite: the shadow is the game's view of the buffer
   }

   inline thread_local bool t_reissuing_update = false; // The reissued update raises the event again

   // The "update_buffer_region" event (before an UpdateSubresource runs): the shadow takes the written range. Never cancels the update.
   inline bool OnUpdateBufferRegion(reshade::api::device* /*device*/, const void* data, reshade::api::resource resource, uint64_t offset, uint64_t size)
   {
      if (t_reissuing_update || !data || offset >= kRenderViewByteWidth || !Detail::IsRenderViewBuffer(resource.handle))
         return false;
      std::unique_lock lock(Detail::g_shadows_mutex);
      Detail::Shadow& shadow = Detail::g_shadows[resource.handle];
      if (shadow.bytes.size() != kRenderViewByteWidth)
      {
         shadow.bytes.assign(kRenderViewByteWidth, 0);
         shadow.valid = false;
      }
      if (shadow.mapped)
         return false;
      const uint64_t copy_size = (std::min)(size, uint64_t(kRenderViewByteWidth) - offset);
      std::memcpy(shadow.bytes.data() + offset, data, size_t(copy_size));
      shadow.valid = shadow.valid || (offset == 0 && copy_size == kRenderViewByteWidth);
      if (offset != 0 || copy_size != kRenderViewByteWidth || !SS2Jitter::IsActive())
         return false;
      // A whole buffer update: cancel it and issue the same one with the jittered projection rows (the shadow keeps the unjittered ones)
      uint8_t patched[kRenderViewByteWidth];
      std::memcpy(patched, shadow.bytes.data(), kRenderViewByteWidth);
      if (!Detail::JitterProjection(patched, shadow.bytes))
         return false;
      ID3D11Resource* const buffer = reinterpret_cast<ID3D11Resource*>(uintptr_t(resource.handle));
      ID3D11Device* native_device = nullptr;
      buffer->GetDevice(&native_device);
      if (!native_device)
         return false;
      ComPtr<ID3D11DeviceContext> context;
      native_device->GetImmediateContext(context.put());
      native_device->Release();
      if (!context)
         return false;
      lock.unlock(); // Never held across a D3D call
      t_reissuing_update = true;
      context->UpdateSubresource(buffer, 0, nullptr, patched, 0, 0);
      t_reissuing_update = false;
      return true;
   }

   // The "destroy_resource" event: a destroyed buffer's address can come back for another buffer, so its shadow goes (a mapped one is kept: the game
   // still writes into its staging memory). No D3D call is made under the lock, so this is safe on any thread.
   inline void OnDestroyResource(reshade::api::device* /*device*/, reshade::api::resource resource)
   {
      if (resource.handle == 0)
         return;
      const std::lock_guard lock(Detail::g_shadows_mutex);
      const auto it = Detail::g_shadows.find(resource.handle);
      if (it != Detail::g_shadows.end() && !it->second.mapped)
         Detail::g_shadows.erase(it);
   }

   // Once, from "OnInit()" (all builds). ReShade can init the addon more than once.
   inline void RegisterEvents()
   {
      static bool registered = false;
      if (std::exchange(registered, true))
         return;
      reshade::register_event<reshade::addon_event::map_buffer_region>(OnMapBufferRegion);
      reshade::register_event<reshade::addon_event::unmap_buffer_region>(OnUnmapBufferRegion);
      reshade::register_event<reshade::addon_event::update_buffer_region>(OnUpdateBufferRegion);
      reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
   }

   struct RendererState
   {
      bool seen = false; // A model draw of the renderer happened this frame
      // This frame's buffers, as the first draw bound them (released at present)
      ComPtr<ID3D11ShaderResourceView> current_srv[kModelSlots];
      ComPtr<ID3D11Buffer> current_buffer[kModelSlots];
      D3D11_SHADER_RESOURCE_VIEW_DESC current_srv_desc[kModelSlots] = {};
      // Last frame's copies, with the views the shaders will read them through
      ComPtr<ID3D11Buffer> previous_buffer[kModelSlots];
      ComPtr<ID3D11ShaderResourceView> previous_srv[kModelSlots];
      D3D11_BUFFER_DESC previous_buffer_desc[kModelSlots] = {};
      D3D11_SHADER_RESOURCE_VIEW_DESC previous_srv_desc[kModelSlots] = {};
      bool prev_valid = false; // All 3 previous buffers hold last frame's contents
      // remap[command index of this frame] = command index of last frame (-1 = none), typed R32_SINT
      ComPtr<ID3D11Buffer> remap_buffer;
      ComPtr<ID3D11ShaderResourceView> remap_srv;
      uint32_t remap_capacity = 0;
      bool remap_valid = false; // Uploaded this frame
   };

   struct DeviceState
   {
      std::mutex mutex;
      RendererState renderers[2];
      Camera current_camera;
      Camera previous_camera;
      // The cameras the model draws of each pass bound (cb0 at the draw), this frame's and last frame's
      Camera pass_current[kMaxPasses];
      Camera pass_previous[kMaxPasses];
      bool camera_read = false; // The first world draw of the frame already read the camera
      uint32_t resized = 0, buffer_mismatch = 0; // This frame's accumulators

      // The device data is going away
      void Release()
      {
         const std::lock_guard lock(mutex);
         for (RendererState& renderer : renderers)
            renderer = RendererState{};
         current_camera = previous_camera = Camera{};
         for (int p = 0; p < kMaxPasses; p++)
            pass_current[p] = pass_previous[p] = Camera{};
      }
   };

   inline Camera GetCurrentCamera(DeviceState& state)
   {
      const std::lock_guard lock(state.mutex);
      return state.current_camera;
   }

   inline Camera GetPreviousCamera(DeviceState& state)
   {
      const std::lock_guard lock(state.mutex);
      return state.previous_camera;
   }

   namespace Detail
   {
      // The remap of the renderer's first upload of the frame, onto the GPU (grown to the next power of two, entries beyond the remap are -1)
      inline void UploadRemap(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceState& state, int r)
      {
         RendererState& renderer = state.renderers[r];
         std::vector<int32_t> remap;
         bool valid = SS2ObjectIdentity::GetRemap(r, 0, remap);
         if (valid)
         {
            const uint32_t capacity = (std::max)(kMinRemapElements, std::bit_ceil(uint32_t(remap.size())));
            if (!renderer.remap_buffer || capacity > renderer.remap_capacity)
            {
               ComPtr<ID3D11Buffer> buffer;
               ComPtr<ID3D11ShaderResourceView> srv;
               D3D11_BUFFER_DESC desc = {};
               desc.ByteWidth = capacity * sizeof(int32_t);
               desc.Usage = D3D11_USAGE_DEFAULT;
               desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
               D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
               srv_desc.Format = DXGI_FORMAT_R32_SINT;
               srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
               srv_desc.Buffer.FirstElement = 0;
               srv_desc.Buffer.NumElements = capacity;
               if (SUCCEEDED(native_device->CreateBuffer(&desc, nullptr, buffer.put())) && SUCCEEDED(native_device->CreateShaderResourceView(buffer.get(), &srv_desc, srv.put())))
               {
                  renderer.remap_buffer = std::move(buffer);
                  renderer.remap_srv = std::move(srv);
                  renderer.remap_capacity = capacity;
               }
               else
               {
                  valid = false;
               }
            }
            if (valid)
            {
               remap.resize(renderer.remap_capacity, -1);
               native_device_context->UpdateSubresource(renderer.remap_buffer.get(), 0, nullptr, remap.data(), renderer.remap_capacity * sizeof(int32_t), 0);
            }
         }
         const std::lock_guard lock(state.mutex);
         renderer.remap_valid = valid;
      }

      // The camera from the shadow of the constant buffer bound at the draw's VS cb0 (not valid if there is no complete shadow)
      inline Camera ReadBoundCamera(ID3D11DeviceContext* native_device_context)
      {
         ComPtr<ID3D11Buffer> buffer;
         native_device_context->VSGetConstantBuffers(0, 1, buffer.put());
         Camera camera;
         if (buffer)
         {
            const std::lock_guard lock(g_shadows_mutex);
            const auto it = g_shadows.find(uint64_t(uintptr_t(buffer.get())));
            if (it != g_shadows.end() && it->second.valid && it->second.bytes.size() == kRenderViewByteWidth)
            {
               std::memcpy(camera.rows, it->second.bytes.data(), kRenderViewMatrixBytes);
               std::memcpy(camera.origin_etc, it->second.bytes.data() + kRenderViewOriginOffset, sizeof(camera.origin_etc));
               camera.valid = true;
            }
         }
         return camera;
      }

      inline void ReadCamera(ID3D11DeviceContext* native_device_context, DeviceState& state)
      {
         const Camera camera = ReadBoundCamera(native_device_context);
         const std::lock_guard lock(state.mutex);
         state.current_camera = camera;
      }
   } // namespace Detail

   // Every graphics draw ("OnDrawOrDispatch()", at its very start): the first model draw of a renderer per frame remembers the buffers it binds and
   // uploads the remap, the first world draw reads the camera.
   inline void OnDraw(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceState& state, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes)
   {
      if (original_shader_hashes.Contains(kWorldVertexShader, reshade::api::shader_stage::vertex))
      {
         bool first;
         {
            const std::lock_guard lock(state.mutex);
            first = !std::exchange(state.camera_read, true);
         }
         if (first)
            Detail::ReadCamera(native_device_context, state);
         return;
      }
      const int r = Detail::RendererOfVertexShader(original_shader_hashes);
      if (r < 0)
         return;
      RendererState& renderer = state.renderers[r];

      ID3D11ShaderResourceView* raw_srvs[kModelSlots] = {};
      native_device_context->VSGetShaderResources(kFirstModelSlot, kModelSlots, raw_srvs);
      ComPtr<ID3D11ShaderResourceView> srvs[kModelSlots];
      for (UINT i = 0; i < kModelSlots; i++)
         srvs[i].attach(raw_srvs[i]);

      bool first;
      ID3D11ShaderResourceView* known_srvs[kModelSlots] = {};
      ComPtr<ID3D11Buffer> known_buffers[kModelSlots];
      {
         const std::lock_guard lock(state.mutex);
         first = !std::exchange(renderer.seen, true);
         for (UINT i = 0; i < kModelSlots && !first; i++)
         {
            known_srvs[i] = renderer.current_srv[i].get();
            known_buffers[i] = renderer.current_buffer[i];
         }
      }

      if (!first)
      {
         // The same buffers all frame long are expected (the arrays are uploaded once before the first draw)
         bool mismatch = false;
         for (UINT i = 0; i < kModelSlots && !mismatch; i++)
         {
            if (srvs[i].get() == known_srvs[i])
               continue;
            ComPtr<ID3D11Buffer> buffer;
            if (srvs[i])
               Detail::ResolveBuffer(srvs[i].get(), buffer);
            mismatch = buffer.get() != known_buffers[i].get();
         }
         if (mismatch)
         {
            const std::lock_guard lock(state.mutex);
            state.buffer_mismatch++;
         }
         return;
      }

      ComPtr<ID3D11Buffer> buffers[kModelSlots];
      D3D11_SHADER_RESOURCE_VIEW_DESC descs[kModelSlots] = {};
      for (UINT i = 0; i < kModelSlots; i++)
      {
         if (!srvs[i])
            continue;
         srvs[i]->GetDesc(&descs[i]);
         Detail::ResolveBuffer(srvs[i].get(), buffers[i]);
      }
      {
         const std::lock_guard lock(state.mutex);
         for (UINT i = 0; i < kModelSlots; i++)
         {
            renderer.current_srv[i] = std::move(srvs[i]);
            renderer.current_buffer[i] = std::move(buffers[i]);
            renderer.current_srv_desc[i] = descs[i];
         }
      }
      Detail::UploadRemap(native_device, native_device_context, state, r);
   }

   // At present: the buffers the frame's draws used are copied into the previous ones, the camera moves to previous, the counters are published.
   inline void OnPresent(ID3D11Device* native_device, DeviceState& state)
   {
      ComPtr<ID3D11DeviceContext> native_device_context;
      native_device->GetImmediateContext(native_device_context.put());

      for (int r = 0; r < 2; r++)
      {
         RendererState& renderer = state.renderers[r];
         bool seen;
         ComPtr<ID3D11Buffer> buffers[kModelSlots];
         D3D11_SHADER_RESOURCE_VIEW_DESC descs[kModelSlots] = {};
         {
            const std::lock_guard lock(state.mutex);
            seen = renderer.seen;
            for (UINT i = 0; i < kModelSlots; i++)
            {
               buffers[i] = std::move(renderer.current_buffer[i]);
               descs[i] = renderer.current_srv_desc[i];
               renderer.current_srv[i].reset();
            }
            renderer.seen = false;
         }

         bool all_copied = seen; // A renderer not seen this frame has no history
         uint32_t resized = 0;
         for (UINT i = 0; i < kModelSlots; i++)
         {
            if (!buffers[i])
            {
               all_copied = false;
               continue;
            }
            D3D11_BUFFER_DESC desc = {};
            buffers[i]->GetDesc(&desc);
            if (!renderer.previous_buffer[i] || !Detail::BufferDescMatches(desc, renderer.previous_buffer_desc[i]) || !Detail::SrvDescEqual(descs[i], renderer.previous_srv_desc[i]))
            {
               // (Re)created: it holds nothing yet, so it is not history until the next copy
               all_copied = false;
               renderer.previous_buffer[i].reset();
               renderer.previous_srv[i].reset();
               D3D11_BUFFER_DESC previous_desc = {};
               previous_desc.ByteWidth = desc.ByteWidth;
               previous_desc.Usage = D3D11_USAGE_DEFAULT;
               previous_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
               previous_desc.MiscFlags = desc.MiscFlags;
               previous_desc.StructureByteStride = desc.StructureByteStride;
               if (SUCCEEDED(native_device->CreateBuffer(&previous_desc, nullptr, renderer.previous_buffer[i].put())) && SUCCEEDED(native_device->CreateShaderResourceView(renderer.previous_buffer[i].get(), &descs[i], renderer.previous_srv[i].put())))
               {
                  renderer.previous_buffer_desc[i] = desc;
                  renderer.previous_srv_desc[i] = descs[i];
                  resized++;
               }
               else
               {
                  renderer.previous_buffer[i].reset();
                  renderer.previous_srv[i].reset();
               }
               continue;
            }
            native_device_context->CopyResource(renderer.previous_buffer[i].get(), buffers[i].get());
         }

         const std::lock_guard lock(state.mutex);
         renderer.prev_valid = all_copied;
         state.resized += resized;
         g_prev_valid_last_frame[r] = all_copied ? 1 : 0;
         g_remap_valid_last_frame[r] = renderer.remap_valid ? 1 : 0;
         renderer.remap_valid = false;
      }

      uint32_t shadows = 0;
      {
         const std::lock_guard lock(Detail::g_shadows_mutex);
         for (const auto& item : Detail::g_shadows)
            shadows += item.second.valid ? 1 : 0;
      }
      g_cb_shadows_last_frame = shadows;

      const std::lock_guard lock(state.mutex);
      g_resized_last_frame = state.resized;
      g_buffer_mismatch_last_frame = state.buffer_mismatch;
      state.resized = state.buffer_mismatch = 0;
      const bool camera_valid = state.current_camera.valid && state.previous_camera.valid;
      g_camera_valid_last_frame = camera_valid ? 1 : 0;
      g_camera_moved_last_frame = camera_valid && std::memcmp(state.current_camera.rows, state.previous_camera.rows, sizeof(state.current_camera.rows)) != 0 ? 1 : 0;
      state.previous_camera = state.current_camera;
      state.current_camera = Camera{};
      for (int p = 0; p < kMaxPasses; p++)
      {
         if (state.pass_current[p].valid) // A pass without model draws this frame keeps its last camera
            state.pass_previous[p] = state.pass_current[p];
         state.pass_current[p] = Camera{};
      }
      state.camera_read = false;
   }
} // namespace SS2MotionHistory
