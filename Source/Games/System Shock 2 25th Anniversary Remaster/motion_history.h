#pragma once

// Motion vectors, step b: what the next frame needs to know about this one (read by "motion_vectors.h" and the fill, blur and upscaler steps).
// - The model renderers' GPU buffers (VS t1 draw commands, t2 node matrices, t3 normals/quats): the ones the frame's model draws bind are copied to
//   mod owned "previous" buffers at present, with a per renderer buffer (typed R32_SINT, "remap[command] = last frame's command") from "object_identity.h".
// - The camera: the game's "RenderView" constant buffer (VS cb0, 976 bytes) is rewritten many times per frame, so its writes are shadowed on the CPU
//   (the game's maps go to our staging copy, copied on to the real mapping at Unmap, as in Batman's "constant_capture.h"). Only that size of buffer.
// Renderer 0 = "darkMDRendererLocal" (objects), 1 = "darkMMRendererLocal" (world models, characters), as in "object_identity.h".
//
// Threading: everything here runs on the render thread (draws, present, the buffer events of the immediate context). "DeviceState::mutex" guards the
// per renderer state and the cameras, "g_shadows_mutex" the shadows, so readers on other threads (MCP, other mod steps) see consistent values; neither
// is ever held across a D3D call (ReShade raises events from inside them, which re-enter the mod). The "g_*_last_frame" counters are plain integers
// published at present for the MCP: a torn or one frame old read is harmless there.
// While the motion vectors aren't needed ("SS2MotionVectors::IsActive()") the model buffers aren't tracked or copied and the object history is dropped;
// the cameras (and the camera cut detection) always run.

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "jitter.h"

namespace SS2MotionHistory
{
   constexpr uint32_t kModelVertexShadersMD[] = {0x6FEB3DA7};             // Renderer 0
   constexpr uint32_t kModelVertexShadersMM[] = {0x7C33A70C, 0x7FCE6D95}; // Renderer 1 (the EMM shader's ownership is a guess, see "RendererState::draw_mismatch")
   constexpr uint32_t kWorldVertexShader = 0x7058B57C;                                           // The first scene pass of every frame
   constexpr UINT kFirstModelSlot = 1;                                                           // VS t1..t3
   constexpr UINT kModelSlots = 3;
   constexpr UINT kRenderViewByteWidth = 976;
   constexpr size_t kRenderViewMatrixBytes = 8 * 16;    // Rows 0-3 projection, 4-7 view
   constexpr size_t kRenderViewOriginOffset = 52 * 16;  // Rows 52-56: view origin, size, scale, bounds
   constexpr uint32_t kMinRemapElements = 256;
   constexpr int kMaxPasses = 4; // Model passes: 0 = with the world, then one more after each mid frame depth clear of the scene (the first person view model)

   // A camera cut (teleport, level load without a frame gap, first frame): the camera moved further than "kCutDistance" (world units) or any of its 3 view
   // axes turned more than "kCutAngleDegrees" between two frames at the reference frame rate. Both limits scale with the frame time (a limit per second,
   // not per frame: a fast flick at a low frame rate isn't a cut): by frame time / "kCutReferenceFrameTime", never below 1 (a high frame rate keeps the
   // reference limits, a cut is far beyond them) and at most "kCutMaxFrameScale" (a pause or a menu frame doesn't make everything a non cut). The angle
   // limit stays below "kCutMaxAngleDegrees".
   constexpr float kCutDistance = 4.f;
   constexpr float kCutAngleDegrees = 45.f;
   constexpr float kCutReferenceFrameTime = 1.f / 60.f;
   constexpr float kCutMaxFrameScale = 4.f;
   constexpr float kCutMaxAngleDegrees = 135.f;

   // Set by "SS2MotionVectors::RegisterEvents()": whether the motion vectors are needed (null = always). The model buffer tracking follows it.
   inline bool (*g_is_active)() = nullptr;
   inline bool IsTrackingActive() { return !g_is_active || g_is_active(); }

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
      // Per buffer: is it a constant buffer of the camera's size (a buffer's description never changes). Dropped in "OnDestroyResource()". Under "g_shadows_mutex".
      inline std::unordered_map<uint64_t, bool> g_buffer_is_render_view;

      // Whether a resource handle is a constant buffer of the camera's size. The buffer events only name buffers (no type query needed).
      // Call without "g_shadows_mutex" (a D3D call inside).
      inline bool IsRenderViewBuffer(uint64_t handle)
      {
         if (handle == 0)
            return false;
         {
            const std::lock_guard lock(g_shadows_mutex);
            const auto it = g_buffer_is_render_view.find(handle);
            if (it != g_buffer_is_render_view.end())
               return it->second;
         }
         D3D11_BUFFER_DESC desc = {};
         reinterpret_cast<ID3D11Buffer*>(uintptr_t(handle))->GetDesc(&desc);
         const bool result = (desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) != 0 && desc.ByteWidth == kRenderViewByteWidth;
         const std::lock_guard lock(g_shadows_mutex);
         g_buffer_is_render_view[handle] = result;
         return result;
      }

      // A write to the buffer that the shadow doesn't see: what it holds can't be trusted until the next complete rewrite
      inline void InvalidateShadow(uint64_t handle)
      {
         const std::lock_guard lock(g_shadows_mutex);
         const auto it = g_shadows.find(handle);
         if (it != g_shadows.end())
            it->second.valid = false;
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
            for (const uint32_t hash : (r == 0 ? std::span<const uint32_t>(kModelVertexShadersMD) : std::span<const uint32_t>(kModelVertexShadersMM)))
            {
               if (original_shader_hashes.Contains(hash, reshade::api::shader_stage::vertex))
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
      {
         // Any other way to write the camera's buffer (read_write, write_no_overwrite) isn't shadowed
         if (access != reshade::api::map_access::read_only)
            Detail::InvalidateShadow(resource.handle);
         return;
      }
      if (discard && offset != 0)
         return;
      if (offset >= kRenderViewByteWidth || !Detail::IsRenderViewBuffer(resource.handle))
         return;
      const std::lock_guard lock(Detail::g_shadows_mutex);
      Detail::Shadow& shadow = Detail::g_shadows[resource.handle];
      if (shadow.bytes.size() != kRenderViewByteWidth)
      {
         // First use of this buffer (or its address came back after a destroy that left the entry mapped)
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

   // The "update_buffer_region" event (before an UpdateSubresource of the immediate context runs): the shadow takes the written range. A whole buffer
   // update is cancelled and reissued with the jittered rows (on the immediate context). An update recorded on a deferred context isn't seen here (the
   // game doesn't do it); the shadow is only trusted until a write it didn't see: copies and unshadowed maps invalidate it.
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

   // The "copy_buffer_region" and "copy_resource" events: a copy into the camera's buffer isn't shadowed. Never cancels the copy.
   inline bool OnCopyBufferRegion(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/, uint64_t /*source_offset*/, reshade::api::resource dest, uint64_t /*dest_offset*/, uint64_t /*size*/)
   {
      Detail::InvalidateShadow(dest.handle);
      return false;
   }

   inline bool OnCopyResource(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/, reshade::api::resource dest)
   {
      Detail::InvalidateShadow(dest.handle);
      return false;
   }

   // The "destroy_resource" event: a destroyed buffer's address can come back for another buffer, so its shadow goes. A mapped one only loses its real
   // mapping and contents (the game's pointer into the staging copy stays valid, but nothing is copied on at Unmap). No D3D call is made under the
   // lock, so this is safe on any thread.
   inline void OnDestroyResource(reshade::api::device* /*device*/, reshade::api::resource resource)
   {
      if (resource.handle == 0)
         return;
      const std::lock_guard lock(Detail::g_shadows_mutex);
      Detail::g_buffer_is_render_view.erase(resource.handle);
      const auto it = Detail::g_shadows.find(resource.handle);
      if (it == Detail::g_shadows.end())
         return;
      if (it->second.mapped)
      {
         it->second.mapped = nullptr;
         it->second.valid = false;
         it->second.bytes.clear(); // The next map of this address starts over
      }
      else
      {
         Detail::g_shadows.erase(it);
      }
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
      reshade::register_event<reshade::addon_event::copy_buffer_region>(OnCopyBufferRegion);
      reshade::register_event<reshade::addon_event::copy_resource>(OnCopyResource);
      reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
   }

   struct RendererState
   {
      bool seen = false; // A model draw of the renderer happened this frame
      // The last model draw of the renderer bound other t1-t3 buffers than the first one (its previous buffers and remap don't belong to it). Written by
      // "OnDraw()", read by the same draw's "SS2MotionVectors::TryDraw()". The EMM shader (0x7FCE6D95) is filed under renderer MM by a guess: this is
      // what would show it being wrong.
      bool draw_mismatch = false;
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
      std::vector<int32_t> remap_scratch; // The upload's source (kept to reuse its memory)
   };

   struct DeviceState
   {
      mutable std::mutex mutex;
      RendererState renderers[2];
      Camera current_camera;
      Camera previous_camera;
      // The cameras the model draws of each pass bound (cb0 at the draw), this frame's and last frame's
      Camera pass_current[kMaxPasses];
      Camera pass_previous[kMaxPasses]; // Last frame's camera of each pass (invalid if the pass had no camera then, or after a camera cut)
      std::atomic<bool> camera_read = false; // The first world draw of the frame already read the camera
      uint32_t resized = 0, buffer_mismatch = 0; // This frame's accumulators
      // Camera cut of this frame ("IsCameraCut()"): known once the first world draw read the camera, "cut_last" holds the finished frame's after present
      bool cut_known = false, cut_frame = true, cut_last = true;
      uint32_t camera_attempts = 0; // World draws that tried to read the camera this frame (valid or not)
      bool was_tracking = false; // The model buffers were tracked at the last present
      std::chrono::steady_clock::time_point last_camera_time = {}; // The previous frame's first world draw (for the cut thresholds' frame time), default = none

      // The device data is going away
      void Release()
      {
         const std::lock_guard lock(mutex);
         for (RendererState& renderer : renderers)
            renderer = RendererState{};
         current_camera = previous_camera = Camera{};
         for (int p = 0; p < kMaxPasses; p++)
            pass_current[p] = pass_previous[p] = Camera{};
         camera_read = false;
         cut_known = false;
         cut_frame = cut_last = true;
         was_tracking = false;
         last_camera_time = {};
      }
   };

   namespace Detail
   {
      // The camera's world position from its view matrix (rows 4-7 are the columns of the view matrix: 3 axes, then the translation). False if it isn't one.
      inline bool CameraPosition(const Camera& camera, float (&position)[3])
      {
         const float* const translation = camera.rows[7];
         for (int i = 0; i < 3; i++)
         {
            const float* const axis = camera.rows[4 + i];
            const float length2 = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
            if (!(length2 > 1e-12f))
               return false;
            position[i] = -(axis[0] * translation[0] + axis[1] * translation[1] + axis[2] * translation[2]) / length2;
         }
         return true;
      }

      // A camera cut between two frames' cameras (also: no valid previous camera, a camera that isn't finite). "distance" and "cosine" are for the log.
      // "frame_scale": the frame time over "kCutReferenceFrameTime" (1 = the reference frame rate), scales the limits.
      inline bool IsCut(const Camera& current, const Camera& previous, float& distance, float& cosine, float frame_scale = 1.f)
      {
         distance = 0.f;
         cosine = 1.f;
         if (!current.valid || !previous.valid)
            return true;
         float a[3], b[3];
         if (!CameraPosition(current, a) || !CameraPosition(previous, b))
            return true;
         distance = std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
         for (int i = 0; i < 3; i++)
         {
            const float* const x = current.rows[4 + i];
            const float* const y = previous.rows[4 + i];
            const float lengths = std::sqrt((x[0] * x[0] + x[1] * x[1] + x[2] * x[2]) * (y[0] * y[0] + y[1] * y[1] + y[2] * y[2]));
            cosine = (std::min)(cosine, lengths > 1e-12f ? (x[0] * y[0] + x[1] * y[1] + x[2] * y[2]) / lengths : -1.f);
         }
         frame_scale = std::clamp(frame_scale, 1.f, kCutMaxFrameScale);
         const float max_angle = (std::min)(kCutAngleDegrees * frame_scale, kCutMaxAngleDegrees) * (3.14159265358979f / 180.f);
         return !(distance <= kCutDistance * frame_scale) || !(cosine >= std::cos(max_angle)); // Written so that NaNs are cuts
      }
   } // namespace Detail

   // Whether this frame's camera cut from last frame's (teleport, level load, the first frame, no valid camera): true when there is no valid previous
   // camera or it jumped more than "kCutDistance" or turned more than 45 degrees. Known from the frame's first world draw on, and still the finished
   // frame's answer after "OnPresent()" until the next frame's first world draw. A frame without a world draw is a cut. On a cut the camera history of
   // the frame is flattened (previous = current: no camera motion) and the object history isn't used for the frame's draws. Callable from any thread.
   inline bool IsCameraCut(const DeviceState& history)
   {
      const std::lock_guard lock(history.mutex);
      return history.cut_known ? history.cut_frame : history.cut_last;
   }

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
      // "suppress": no object history this frame (a camera cut)
      inline void UploadRemap(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceState& state, int r, bool suppress)
      {
         RendererState& renderer = state.renderers[r];
         std::vector<int32_t>& remap = renderer.remap_scratch; // Render thread only
         bool valid = !suppress && SS2ObjectIdentity::GetRemap(r, 0, remap);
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
                  const std::lock_guard lock(state.mutex);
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

      // False if the bound camera isn't valid (nothing is changed then: an invalid read is "unknown", not a cut, the caller retries at the next world draw)
      inline bool ReadCamera(ID3D11DeviceContext* native_device_context, DeviceState& state)
      {
         const Camera camera = ReadBoundCamera(native_device_context);
         if (!camera.valid)
         {
            const std::lock_guard lock(state.mutex);
            state.camera_attempts++;
            return false;
         }
         bool cut;
         float distance, cosine, frame_scale = 1.f;
         {
            const std::lock_guard lock(state.mutex);
            state.camera_attempts++;
            const auto now = std::chrono::steady_clock::now();
            if (state.last_camera_time != std::chrono::steady_clock::time_point{})
               frame_scale = std::chrono::duration<float>(now - state.last_camera_time).count() / kCutReferenceFrameTime;
            state.last_camera_time = now;
            state.current_camera = camera;
            cut = IsCut(camera, state.previous_camera, distance, cosine, frame_scale);
            state.cut_known = true;
            state.cut_frame = cut;
            if (camera.valid)
            {
               state.pass_current[0] = camera; // The world's camera, whether or not a model is drawn with it
               if (cut)
               {
                  // No camera motion across a cut (every user of the previous cameras falls back to the current one when it is invalid)
                  state.previous_camera = camera;
                  for (int p = 0; p < kMaxPasses; p++)
                     state.pass_previous[p] = Camera{};
               }
            }
         }
         static std::atomic<int> logged = 0;
         if (cut && logged.load(std::memory_order_relaxed) < 8 && logged.fetch_add(1) < 8)
            reshade::log::message(reshade::log::level::info, std::format("[SS2 Motion History] camera cut: moved {:.2f} units, axes cosine {:.3f} (limits scaled by {:.2f}, frame time over 1/60 s)", distance, cosine, std::clamp(frame_scale, 1.f, kCutMaxFrameScale)).c_str());
         return true;
      }
   } // namespace Detail

   // Every graphics draw ("OnDrawOrDispatch()", at its very start): the first model draw of a renderer per frame remembers the buffers it binds and
   // uploads the remap (only while the motion vectors are needed), the first world draw reads the camera.
   inline void OnDraw(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DeviceState& state, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes)
   {
      if (original_shader_hashes.Contains(kWorldVertexShader, reshade::api::shader_stage::vertex))
      {
         // Retried at the next world draw until a valid camera is read (the first world draw can bind an unshadowed cb0, e.g. on a light switch frame)
         if (!state.camera_read.load(std::memory_order_relaxed) && !state.camera_read.exchange(true))
         {
            if (!Detail::ReadCamera(native_device_context, state))
               state.camera_read = false;
         }
         return;
      }
      if (!IsTrackingActive())
         return;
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
      bool differs[kModelSlots] = {};
      {
         const std::lock_guard lock(state.mutex);
         first = !std::exchange(renderer.seen, true);
         for (UINT i = 0; i < kModelSlots && !first; i++)
            differs[i] = srvs[i].get() != renderer.current_srv[i].get();
      }

      if (!first)
      {
         // The same buffers all frame long are expected (the arrays are uploaded once before the first draw). Another view of the same buffer is fine.
         bool mismatch = false;
         for (UINT i = 0; i < kModelSlots; i++)
         {
            if (!differs[i])
               continue;
            ComPtr<ID3D11Buffer> buffer;
            if (srvs[i])
               Detail::ResolveBuffer(srvs[i].get(), buffer);
            const std::lock_guard lock(state.mutex);
            mismatch |= buffer.get() != renderer.current_buffer[i].get(); // The first draw's buffers live until present
         }
         const std::lock_guard lock(state.mutex);
         renderer.draw_mismatch = mismatch;
         if (mismatch)
            state.buffer_mismatch++;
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
      bool cut;
      {
         const std::lock_guard lock(state.mutex);
         for (UINT i = 0; i < kModelSlots; i++)
         {
            renderer.current_srv[i] = std::move(srvs[i]);
            renderer.current_buffer[i] = std::move(buffers[i]);
            renderer.current_srv_desc[i] = descs[i];
         }
         renderer.draw_mismatch = false;
         cut = state.cut_known && state.cut_frame;
      }
      Detail::UploadRemap(native_device, native_device_context, state, r, cut);
   }

   // At present: the buffers the frame's draws used are copied into the previous ones (while the motion vectors are needed), the camera moves to
   // previous, the counters are published.
   inline void OnPresent(ID3D11Device* native_device, DeviceState& state)
   {
      ComPtr<ID3D11DeviceContext> native_device_context;
      native_device->GetImmediateContext(native_device_context.put());
      const bool tracking = IsTrackingActive();
      if (!tracking && state.was_tracking)
         reshade::log::message(reshade::log::level::info, "[SS2 Motion History] motion vectors not needed: model history dropped");
      state.was_tracking = tracking;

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

         if (!tracking)
         {
            // Nothing is copied: the previous buffers no longer hold last frame's contents, so the first frame after this one has no object history
            const std::lock_guard lock(state.mutex);
            renderer.prev_valid = false;
            renderer.remap_valid = false;
            g_prev_valid_last_frame[r] = 0;
            g_remap_valid_last_frame[r] = 0;
            continue;
         }

         bool all_copied = seen; // A renderer not seen this frame has no history
         // The remap and the previous buffers are those of the first upload / the first draw's buffers: a second upload makes them wrong for the draws after it
         if (seen && SS2ObjectIdentity::g_uploads_last_frame[r] > 1)
         {
            all_copied = false;
            static std::atomic<bool> logged_uploads = false;
            if (!logged_uploads.exchange(true))
               reshade::log::message(reshade::log::level::warning, std::format("[SS2 Motion History] renderer {} uploaded its draw commands {} times in a frame: no object history for such frames (logged once)", r, SS2ObjectIdentity::g_uploads_last_frame[r]).c_str());
         }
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
               // (Re)created: filled right away with this frame's contents (copied below), so it is history from the next frame on
               const bool was_all_copied = all_copied; // A slot that was created and filled doesn't spoil the renderer's history, any other failure does
               bool created = false;
               all_copied = false;
               {
                  const std::lock_guard lock(state.mutex);
                  renderer.previous_buffer[i].reset();
                  renderer.previous_srv[i].reset();
               }
               D3D11_BUFFER_DESC previous_desc = {};
               previous_desc.ByteWidth = desc.ByteWidth;
               previous_desc.Usage = D3D11_USAGE_DEFAULT;
               previous_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
               previous_desc.MiscFlags = desc.MiscFlags;
               previous_desc.StructureByteStride = desc.StructureByteStride;
               ComPtr<ID3D11Buffer> previous_buffer;
               ComPtr<ID3D11ShaderResourceView> previous_srv;
               if (SUCCEEDED(native_device->CreateBuffer(&previous_desc, nullptr, previous_buffer.put())) && SUCCEEDED(native_device->CreateShaderResourceView(previous_buffer.get(), &descs[i], previous_srv.put())))
               {
                  const std::lock_guard lock(state.mutex);
                  renderer.previous_buffer[i] = std::move(previous_buffer);
                  renderer.previous_srv[i] = std::move(previous_srv);
                  renderer.previous_buffer_desc[i] = desc;
                  renderer.previous_srv_desc[i] = descs[i];
                  resized++;
                  created = true;
               }
               if (created)
               {
                  native_device_context->CopyResource(renderer.previous_buffer[i].get(), buffers[i].get()); // Only this thread replaces the previous buffers
                  all_copied = was_all_copied;
               }
               continue;
            }
            native_device_context->CopyResource(renderer.previous_buffer[i].get(), buffers[i].get()); // Only this thread replaces the previous buffers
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
      if (state.buffer_mismatch > 0)
      {
         static std::atomic<bool> logged_mismatch = false;
         if (!logged_mismatch.exchange(true))
            reshade::log::message(reshade::log::level::warning, std::format("[SS2 Motion History] {} model draws in a frame bound other t1-t3 buffers than their renderer's first draw: they get no motion vectors (logged once)", state.buffer_mismatch).c_str());
      }
      state.resized = state.buffer_mismatch = 0;
      // World draws happened but none gave a valid camera: hold last frame's camera (unknown, not a cut)
      if (!state.cut_known && state.camera_attempts > 0 && !state.current_camera.valid && state.previous_camera.valid)
      {
         state.current_camera = state.previous_camera;
         for (int p = 0; p < kMaxPasses; p++)
            if (!state.pass_current[p].valid)
               state.pass_current[p] = state.pass_previous[p];
         state.cut_known = true;
         state.cut_frame = false;
         static std::atomic<int> logged_hold = 0;
         if (logged_hold.load(std::memory_order_relaxed) < 8 && logged_hold.fetch_add(1) < 8)
            reshade::log::message(reshade::log::level::info, std::format("[SS2 Motion History] no valid camera read in a frame ({} world draws tried): holding the previous camera, no cut", state.camera_attempts).c_str());
      }
      else if (state.camera_attempts > 1 && state.cut_known)
      {
         static std::atomic<int> logged_retry = 0;
         if (logged_retry.load(std::memory_order_relaxed) < 8 && logged_retry.fetch_add(1) < 8)
            reshade::log::message(reshade::log::level::info, std::format("[SS2 Motion History] the camera read needed {} world draws to get a valid camera (retried)", state.camera_attempts).c_str());
      }
      state.camera_attempts = 0;
      const bool camera_valid = state.current_camera.valid && state.previous_camera.valid;
      g_camera_valid_last_frame = camera_valid ? 1 : 0;
      g_camera_moved_last_frame = camera_valid && std::memcmp(state.current_camera.rows, state.previous_camera.rows, sizeof(state.current_camera.rows)) != 0 ? 1 : 0;
      state.previous_camera = state.current_camera;
      state.current_camera = Camera{};
      for (int p = 0; p < kMaxPasses; p++)
      {
         state.pass_previous[p] = state.pass_current[p]; // Invalid if the pass had no camera this frame: no stale camera is carried over
         state.pass_current[p] = Camera{};
      }
      state.cut_last = state.cut_known ? state.cut_frame : true; // A frame without a world draw is a cut
      state.cut_known = false;
      state.camera_read = false;
   }
} // namespace SS2MotionHistory
