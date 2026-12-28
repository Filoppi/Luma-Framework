#pragma once

// RenderView (VS cb0, 976 B) CPU shadow, dual-projection jitter, camera history, and reprojection.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

#include "jitter.h"

namespace Q2CameraHistory
{
   constexpr UINT kRenderViewByteWidth = 976;
   constexpr size_t kProjectionBytes = 4 * 16;          // Rows 0-3
   constexpr size_t kPrevProjectionOffset = 12 * 16;    // Rows 12-15 (offset 192)
   constexpr size_t kOriginOffset = 52 * 16;            // Rows 52-55 (offset 832)

   // Quake units (player speed ~300 u/s, rocket jump ~20 u/frame; teleports/respawns far exceed 128 u)
   constexpr float kCutDistance = 128.f;
   constexpr float kCutAngleDegrees = 45.f;
   constexpr float kCutReferenceFrameTime = 1.f / 60.f;
   constexpr float kCutMaxFrameScale = 4.f;
   constexpr float kCutMaxAngleDegrees = 135.f;

   struct Camera
   {
      float rows[8][4] = {};       // Rows 0-3 projection, 4-7 modelview (unjittered)
      float origin_etc[4][4] = {}; // Rows 52-55
      bool valid = false;
   };

   // Shared head of MVPrep and MotionBlur constant buffers (256 bytes, row-major)
   struct Reprojection
   {
      float reprojection[4][4];
      float inv_cur_view_proj_no_translation[4][4];
      float cur_view_proj_no_translation[4][4];
      float prev_view_proj_no_translation[4][4];
   };
   static_assert(sizeof(Reprojection) == 256, "Reprojection layout is fixed by the shaders");

   // MCP counters (last finished frame)
   inline uint32_t g_camera_valid_last_frame = 0;
   inline uint32_t g_camera_moved_last_frame = 0;
   inline uint32_t g_cb_shadows_last_frame = 0;
   inline uint32_t g_camera_cut_last_frame = 0;

   struct DeviceState
   {
      mutable std::mutex mutex;
      Camera current_camera;
      Camera previous_camera;
      std::atomic<bool> camera_read = false;
      bool cut_known = false;
      bool cut_frame = true;
      bool cut_last = true;
      float render_scale_x = 1.f;
      float render_scale_y = 1.f;
      std::atomic<float> render_scale_x_atomic = 1.f;
      std::atomic<float> render_scale_y_atomic = 1.f;
      float vert_fov = 1.0f;
      float near_plane = 0.5f;
      float far_plane = 8192.f;
      std::chrono::steady_clock::time_point last_camera_time = {};
   };

   namespace Detail
   {
      struct Shadow
      {
         std::vector<uint8_t> bytes;
         std::vector<uint8_t> staging;
         void* mapped = nullptr;
         uint64_t mapped_offset = 0;
         size_t mapped_length = 0;
         bool valid = false;
      };
      inline std::mutex g_shadows_mutex;
      inline std::unordered_map<uint64_t, Shadow> g_shadows;
      inline std::unordered_map<uint64_t, bool> g_buffer_is_render_view;
      inline std::atomic<uint32_t> g_mapped_shadow_count = 0;

      // Lock-free fast table of known 976-byte RenderView constant buffer handles (KEX creates only 1-4).
      // Keeps OnMapBufferRegion / OnUpdateBufferRegion / OnCopy* mutex-free for all other dynamic buffers.
      static constexpr size_t kMaxFastRVHandles = 16;
      inline std::atomic<uint64_t> g_fast_rv_handles[kMaxFastRVHandles] = {};
      inline std::atomic<uint32_t> g_fast_rv_count = 0;
      inline std::atomic<bool> g_fast_rv_overflow = false;
      inline std::atomic<bool> g_rv_init_tracking_active = false;

      inline void RegisterFastRenderViewHandle(uint64_t handle)
      {
         if (handle == 0)
            return;
         for (size_t i = 0; i < kMaxFastRVHandles; ++i)
         {
            if (g_fast_rv_handles[i].load(std::memory_order_relaxed) == handle)
               return;
         }
         for (size_t i = 0; i < kMaxFastRVHandles; ++i)
         {
            uint64_t expected = 0;
            if (g_fast_rv_handles[i].compare_exchange_strong(expected, handle, std::memory_order_release, std::memory_order_relaxed))
            {
               g_fast_rv_count.fetch_add(1, std::memory_order_release);
               return;
            }
         }
         g_fast_rv_overflow.store(true, std::memory_order_release);
      }

      inline void UnregisterFastRenderViewHandle(uint64_t handle)
      {
         if (handle == 0)
            return;
         for (size_t i = 0; i < kMaxFastRVHandles; ++i)
         {
            if (g_fast_rv_handles[i].load(std::memory_order_relaxed) == handle)
            {
               uint64_t expected = handle;
               if (g_fast_rv_handles[i].compare_exchange_strong(expected, 0, std::memory_order_release, std::memory_order_relaxed))
                  g_fast_rv_count.fetch_sub(1, std::memory_order_release);
               return;
            }
         }
      }

      inline bool IsFastRenderViewHandle(uint64_t handle)
      {
         if (handle == 0)
            return false;
         if (g_fast_rv_count.load(std::memory_order_acquire) == 0)
            return false;
         for (size_t i = 0; i < kMaxFastRVHandles; ++i)
         {
            if (g_fast_rv_handles[i].load(std::memory_order_relaxed) == handle)
               return true;
         }
         return false;
      }

      // Never call under g_shadows_mutex (D3D GetDesc inside)
      inline bool IsRenderViewBuffer(uint64_t handle)
      {
         if (handle == 0)
            return false;
         if (IsFastRenderViewHandle(handle))
            return true;
         // When init_resource tracking is active and hasn't overflowed, any RenderView CB was registered at creation.
         if (g_rv_init_tracking_active.load(std::memory_order_acquire) && !g_fast_rv_overflow.load(std::memory_order_acquire))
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
         if (result)
            RegisterFastRenderViewHandle(handle);
         const std::lock_guard lock(g_shadows_mutex);
         g_buffer_is_render_view[handle] = result;
         return result;
      }

      inline void InvalidateShadow(uint64_t handle)
      {
         const std::lock_guard lock(g_shadows_mutex);
         const auto it = g_shadows.find(handle);
         if (it != g_shadows.end())
            it->second.valid = false;
      }

      inline bool JitterProjections(uint8_t* destination, const std::vector<uint8_t>& bytes, size_t mapped_length)
      {
         if (!Q2Jitter::IsActive() || bytes.size() != kRenderViewByteWidth || mapped_length < kProjectionBytes)
            return false;
         float cur_rows[16];
         float prev_rows[16];
         std::memcpy(cur_rows, bytes.data(), sizeof(cur_rows));
         const bool has_prev = mapped_length >= (kPrevProjectionOffset + kProjectionBytes);
         if (has_prev)
            std::memcpy(prev_rows, bytes.data() + kPrevProjectionOffset, sizeof(prev_rows));
         float width = 0.f, height = 0.f, scale_x = 1.f, scale_y = 1.f;
         std::memcpy(&width, bytes.data() + 52 * 16 + 12, sizeof(float));
         std::memcpy(&height, bytes.data() + 53 * 16, sizeof(float));
         std::memcpy(&scale_x, bytes.data() + 55 * 16, sizeof(float));
         std::memcpy(&scale_y, bytes.data() + 55 * 16 + 4, sizeof(float));
         if (!Q2Jitter::PatchProjectionRows(cur_rows, has_prev ? prev_rows : nullptr, width, height, scale_x, scale_y))
            return false;
         std::memcpy(destination, cur_rows, sizeof(cur_rows));
         if (has_prev)
            std::memcpy(destination + kPrevProjectionOffset, prev_rows, sizeof(prev_rows));
         return true;
      }

      inline bool CameraPosition(const Camera& camera, float (&position)[3])
      {
         const float* const t = camera.rows[7];
         for (int i = 0; i < 3; i++)
         {
            const float* const axis = camera.rows[4 + i];
            const float len2 = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
            if (!(len2 > 1e-6f) || !std::isfinite(len2))
               return false;
            position[i] = -(axis[0] * t[0] + axis[1] * t[1] + axis[2] * t[2]) / len2;
         }
         return std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2]);
      }

      inline bool IsCut(const Camera& current, const Camera& previous, float frame_scale)
      {
         if (!current.valid || !previous.valid)
            return true;
         float cur_pos[3], prev_pos[3];
         if (!CameraPosition(current, cur_pos) || !CameraPosition(previous, prev_pos))
            return true;
         const float scale = std::isfinite(frame_scale) ? (std::clamp)(frame_scale, 1.f, kCutMaxFrameScale) : 1.f;
         const float dx = cur_pos[0] - prev_pos[0];
         const float dy = cur_pos[1] - prev_pos[1];
         const float dz = cur_pos[2] - prev_pos[2];
         const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
         if (dist > kCutDistance * scale)
            return true;
         const float max_angle = (std::min)(kCutAngleDegrees * scale, kCutMaxAngleDegrees);
         const float min_cos = std::cos(max_angle * 3.14159265358979323846f / 180.f);
         for (int i = 0; i < 3; i++)
         {
            const float* const a = current.rows[4 + i];
            const float* const b = previous.rows[4 + i];
            const float la = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
            const float lb = std::sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
            if (!(la > 1e-6f) || !(lb > 1e-6f))
               return true;
            const float cos_a = (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb);
            if (cos_a < min_cos)
               return true;
         }
         return false;
      }

      inline Camera ReadBoundCamera(ID3D11DeviceContext* ctx)
      {
         Camera cam;
         ComPtr<ID3D11Buffer> cb0;
         ctx->VSGetConstantBuffers(0, 1, cb0.put());
         if (!cb0)
            return cam;
         const uint64_t handle = uint64_t(uintptr_t(cb0.get()));
         const std::lock_guard lock(g_shadows_mutex);
         const auto it = g_shadows.find(handle);
         if (it == g_shadows.end() || !it->second.valid || it->second.bytes.size() != kRenderViewByteWidth)
            return cam;
         std::memcpy(cam.rows, it->second.bytes.data(), sizeof(cam.rows));
         std::memcpy(cam.origin_etc, it->second.bytes.data() + kOriginOffset, sizeof(cam.origin_etc));
         // Must be a perspective projection
         if (cam.rows[2][3] != -1.f || cam.rows[3][3] != 0.f)
            return Camera{};
         cam.valid = true;
         return cam;
      }

      using Mat4 = std::array<std::array<double, 4>, 4>;

      // Exact composition verified against 0x35071F54.vs_5_0.cso: rows[0..3] are projection columns, rows[4..7] are view columns.
      inline Mat4 ComposeViewProjection(const float rows[8][4], bool zero_translation)
      {
         Mat4 out = {};
         for (int j = 0; j < 4; j++)
         {
            double view_col[4];
            for (int k = 0; k < 4; k++)
               view_col[k] = rows[4 + j][k];
            if (zero_translation && j == 3)
               view_col[0] = view_col[1] = view_col[2] = 0.0;
            for (int i = 0; i < 4; i++)
            {
               double sum = 0.0;
               for (int k = 0; k < 4; k++)
                  sum += double(rows[k][i]) * view_col[k];
               out[i][j] = sum;
            }
         }
         return out;
      }

      inline Mat4 Multiply(const Mat4& a, const Mat4& b)
      {
         Mat4 r = {};
         for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
            {
               double s = 0.0;
               for (int k = 0; k < 4; k++)
                  s += a[i][k] * b[k][j];
               r[i][j] = s;
            }
         return r;
      }

      inline bool Invert(const Mat4& m, Mat4& inverse)
      {
         double a[4][8];
         for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
            {
               a[i][j] = m[i][j];
               a[i][4 + j] = (i == j) ? 1.0 : 0.0;
            }
         for (int c = 0; c < 4; c++)
         {
            int pivot = c;
            for (int r = c + 1; r < 4; r++)
               if (std::abs(a[r][c]) > std::abs(a[pivot][c]))
                  pivot = r;
            if (std::abs(a[pivot][c]) < 1e-300)
               return false;
            if (pivot != c)
               for (int j = 0; j < 8; j++)
                  std::swap(a[c][j], a[pivot][j]);
            const double scale = 1.0 / a[c][c];
            for (int j = 0; j < 8; j++)
               a[c][j] *= scale;
            for (int r = 0; r < 4; r++)
            {
               if (r == c)
                  continue;
               const double f = a[r][c];
               for (int j = 0; j < 8; j++)
                  a[r][j] -= f * a[c][j];
            }
         }
         for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
               inverse[i][j] = a[i][4 + j];
         return true;
      }

      struct ReprojectionCache
      {
         float current[8][4] = {};
         float previous[8][4] = {};
         Reprojection result = {};
         bool ok = false;
         bool valid = false;
      };
      inline std::mutex g_reprojection_mutex;
      inline ReprojectionCache g_reprojection_cache;
   } // namespace Detail

   inline bool BuildReprojection(const Camera& current, const Camera& previous, Reprojection& out)
   {
      {
         const std::lock_guard lock(Detail::g_reprojection_mutex);
         const auto& c = Detail::g_reprojection_cache;
         if (c.valid && std::memcmp(c.current, current.rows, sizeof(c.current)) == 0 && std::memcmp(c.previous, previous.rows, sizeof(c.previous)) == 0)
         {
            if (c.ok)
               out = c.result;
            return c.ok;
         }
      }
      const Detail::Mat4 cur_vp = Detail::ComposeViewProjection(current.rows, false);
      const Detail::Mat4 prev_vp = Detail::ComposeViewProjection(previous.rows, false);
      const Detail::Mat4 cur_vp_nt = Detail::ComposeViewProjection(current.rows, true);
      const Detail::Mat4 prev_vp_nt = Detail::ComposeViewProjection(previous.rows, true);
      Detail::Mat4 inv, inv_nt;
      const bool ok = Detail::Invert(cur_vp, inv) && Detail::Invert(cur_vp_nt, inv_nt);
      Reprojection result = {};
      if (ok)
      {
         const Detail::Mat4 reproj = Detail::Multiply(prev_vp, inv);
         for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
            {
               result.reprojection[i][j] = float(reproj[i][j]);
               result.inv_cur_view_proj_no_translation[i][j] = float(inv_nt[i][j]);
               result.cur_view_proj_no_translation[i][j] = float(cur_vp_nt[i][j]);
               result.prev_view_proj_no_translation[i][j] = float(prev_vp_nt[i][j]);
            }
      }
      {
         const std::lock_guard lock(Detail::g_reprojection_mutex);
         auto& c = Detail::g_reprojection_cache;
         std::memcpy(c.current, current.rows, sizeof(c.current));
         std::memcpy(c.previous, previous.rows, sizeof(c.previous));
         c.result = result;
         c.ok = ok;
         c.valid = true;
      }
      if (ok)
         out = result;
      return ok;
   }

   inline bool IsCameraCut(const DeviceState& state)
   {
      const std::lock_guard lock(state.mutex);
      return state.cut_known ? state.cut_frame : state.cut_last;
   }

   inline bool SelectCameras(const DeviceState& state, Camera& current, Camera& previous)
   {
      const std::lock_guard lock(state.mutex);
      current = state.current_camera;
      previous = state.previous_camera.valid ? state.previous_camera : current;
      return current.valid;
   }

   inline void OnGeometryDraw(ID3D11DeviceContext* ctx, DeviceState& state)
   {
      if (state.camera_read.load(std::memory_order_relaxed))
         return;
      const Camera cam = Detail::ReadBoundCamera(ctx);
      if (!cam.valid)
         return;
      if (state.camera_read.exchange(true))
         return;

      const std::lock_guard lock(state.mutex);
      const auto now = std::chrono::steady_clock::now();
      float frame_scale = 1.f;
      if (state.last_camera_time != std::chrono::steady_clock::time_point{})
         frame_scale = std::chrono::duration<float>(now - state.last_camera_time).count() / kCutReferenceFrameTime;
      state.last_camera_time = now;

      state.current_camera = cam;
      const bool cut = Detail::IsCut(cam, state.previous_camera, frame_scale);
      state.cut_known = true;
      state.cut_frame = cut;
      if (cut)
         state.previous_camera = cam;

      const float sx = cam.origin_etc[3][0];
      const float sy = cam.origin_etc[3][1];
      state.render_scale_x = (sx > 0.05f && sx <= 1.f) ? sx : 1.f;
      state.render_scale_y = (sy > 0.05f && sy <= 1.f) ? sy : 1.f;
      state.render_scale_x_atomic.store(state.render_scale_x, std::memory_order_relaxed);
      state.render_scale_y_atomic.store(state.render_scale_y, std::memory_order_relaxed);

      const float m11 = std::abs(cam.rows[1][1]);
      if (m11 > 1e-4f && std::isfinite(m11))
         state.vert_fov = 2.f * std::atan(1.f / m11);
      const float z_near = cam.origin_etc[1][1];
      const float z_far = cam.origin_etc[1][2];
      if (z_near > 0.f && std::isfinite(z_near))
         state.near_plane = z_near;
      if (z_far > state.near_plane && std::isfinite(z_far))
         state.far_plane = z_far;
   }

   inline void OnPresent(DeviceState& state)
   {
#if DEVELOPMENT
      uint32_t shadows = 0;
      {
         const std::lock_guard lock(Detail::g_shadows_mutex);
         for (const auto& item : Detail::g_shadows)
            shadows += item.second.valid ? 1 : 0;
      }
      g_cb_shadows_last_frame = shadows;
#endif

      const std::lock_guard lock(state.mutex);
#if DEVELOPMENT
      const bool cam_valid = state.current_camera.valid && state.previous_camera.valid;
      g_camera_valid_last_frame = cam_valid ? 1 : 0;
      g_camera_moved_last_frame = cam_valid && std::memcmp(state.current_camera.rows, state.previous_camera.rows, sizeof(state.current_camera.rows)) != 0 ? 1 : 0;
      g_camera_cut_last_frame = (state.cut_known ? state.cut_frame : true) ? 1 : 0;
#endif
      state.previous_camera = state.current_camera;
      state.current_camera = Camera{};
      state.cut_last = state.cut_known ? state.cut_frame : true;
      state.cut_known = false;
      state.camera_read = false;
   }

   inline void OnInitResource(reshade::api::device* device, const reshade::api::resource_desc& desc, const reshade::api::subresource_data* /*initial_data*/, reshade::api::resource_usage /*initial_state*/, reshade::api::resource resource)
   {
      if (!device || device->get_api() != reshade::api::device_api::d3d11 || resource.handle == 0)
         return;
      if (desc.type == reshade::api::resource_type::buffer &&
          desc.buffer.size == kRenderViewByteWidth &&
          (desc.usage & reshade::api::resource_usage::constant_buffer) != 0)
      {
         Detail::RegisterFastRenderViewHandle(resource.handle);
      }
   }

   inline void OnMapBufferRegion(reshade::api::device* device, reshade::api::resource resource, uint64_t offset, uint64_t size, reshade::api::map_access access, void** data)
   {
      if (!device || device->get_api() != reshade::api::device_api::d3d11 || !data || !*data)
         return;
      const bool discard = access == reshade::api::map_access::write_discard;
      if (!discard && access != reshade::api::map_access::write_only)
      {
         if (access != reshade::api::map_access::read_only && Detail::IsRenderViewBuffer(resource.handle))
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
         shadow.bytes.assign(kRenderViewByteWidth, 0);
         shadow.valid = false;
      }
      if (shadow.mapped)
         return;
      if (!discard && !shadow.valid)
      {
         shadow.valid = false;
         return;
      }
      const uint64_t remaining = uint64_t(kRenderViewByteWidth) - offset;
      const uint64_t length = discard ? kRenderViewByteWidth : (size == 0 ? remaining : (std::min)(size, remaining));
      shadow.mapped_offset = offset;
      shadow.mapped_length = size_t(length);
      if (discard)
      {
         if (shadow.staging.size() != size_t(length))
            shadow.staging.resize(size_t(length));
      }
      else
      {
         shadow.staging.assign(shadow.bytes.begin() + size_t(offset), shadow.bytes.begin() + size_t(offset + length));
      }
      shadow.mapped = *data;
      *data = shadow.staging.data();
      Detail::g_mapped_shadow_count.fetch_add(1, std::memory_order_relaxed);
   }

   inline void OnUnmapBufferRegion(reshade::api::device* device, reshade::api::resource resource)
   {
      if (!device || device->get_api() != reshade::api::device_api::d3d11 || Detail::g_mapped_shadow_count.load(std::memory_order_relaxed) == 0)
         return;
      const std::lock_guard lock(Detail::g_shadows_mutex);
      const auto it = Detail::g_shadows.find(resource.handle);
      if (it == Detail::g_shadows.end() || !it->second.mapped)
         return;
      Detail::g_mapped_shadow_count.fetch_sub(1, std::memory_order_relaxed);
      Detail::Shadow& shadow = it->second;
      uint8_t* const mapped = static_cast<uint8_t*>(std::exchange(shadow.mapped, nullptr));
      std::memcpy(mapped, shadow.staging.data(), shadow.mapped_length);
      std::memcpy(shadow.bytes.data() + shadow.mapped_offset, shadow.staging.data(), shadow.mapped_length);
      if (shadow.mapped_offset == 0 && shadow.mapped_length >= kProjectionBytes)
         Detail::JitterProjections(mapped, shadow.bytes, shadow.mapped_length);
      if (shadow.mapped_offset == 0 && shadow.mapped_length == shadow.bytes.size())
         shadow.valid = true;
   }

   inline thread_local bool t_reissuing_update = false;

   inline bool OnUpdateBufferRegion(reshade::api::device* device, const void* data, reshade::api::resource resource, uint64_t offset, uint64_t size)
   {
      if (!device || device->get_api() != reshade::api::device_api::d3d11 || t_reissuing_update || !data || offset >= kRenderViewByteWidth || !Detail::IsRenderViewBuffer(resource.handle))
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
      if (offset != 0 || copy_size != kRenderViewByteWidth || !Q2Jitter::IsActive())
         return false;
      uint8_t patched[kRenderViewByteWidth];
      std::memcpy(patched, shadow.bytes.data(), kRenderViewByteWidth);
      if (!Detail::JitterProjections(patched, shadow.bytes, kRenderViewByteWidth))
         return false;
      lock.unlock();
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
      t_reissuing_update = true;
      context->UpdateSubresource(buffer, 0, nullptr, patched, 0, 0);
      t_reissuing_update = false;
      return true;
   }

   inline bool OnCopyBufferRegion(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/, uint64_t /*source_offset*/, reshade::api::resource dest, uint64_t /*dest_offset*/, uint64_t /*size*/)
   {
      if (Detail::IsFastRenderViewHandle(dest.handle) || Detail::g_fast_rv_overflow.load(std::memory_order_relaxed))
         Detail::InvalidateShadow(dest.handle);
      return false;
   }

   inline bool OnCopyResource(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/, reshade::api::resource dest)
   {
      if (Detail::IsFastRenderViewHandle(dest.handle) || Detail::g_fast_rv_overflow.load(std::memory_order_relaxed))
         Detail::InvalidateShadow(dest.handle);
      return false;
   }

   inline void OnDestroyResource(reshade::api::device* device, reshade::api::resource resource)
   {
      if (!device || device->get_api() != reshade::api::device_api::d3d11 || resource.handle == 0)
         return;
      const bool was_fast = Detail::IsFastRenderViewHandle(resource.handle);
      if (was_fast)
         Detail::UnregisterFastRenderViewHandle(resource.handle);
      if (!was_fast && !Detail::g_fast_rv_overflow.load(std::memory_order_relaxed))
         return;
      const std::lock_guard lock(Detail::g_shadows_mutex);
      Detail::g_buffer_is_render_view.erase(resource.handle);
      const auto it = Detail::g_shadows.find(resource.handle);
      if (it == Detail::g_shadows.end())
         return;
      if (it->second.mapped)
         Detail::g_mapped_shadow_count.fetch_sub(1, std::memory_order_relaxed);
      Detail::g_shadows.erase(it);
   }

   inline void RegisterEvents()
   {
      Detail::g_rv_init_tracking_active.store(true, std::memory_order_release);
      reshade::register_event<reshade::addon_event::init_resource>(OnInitResource);
      reshade::register_event<reshade::addon_event::map_buffer_region>(OnMapBufferRegion);
      reshade::register_event<reshade::addon_event::unmap_buffer_region>(OnUnmapBufferRegion);
      reshade::register_event<reshade::addon_event::update_buffer_region>(OnUpdateBufferRegion);
      reshade::register_event<reshade::addon_event::copy_buffer_region>(OnCopyBufferRegion);
      reshade::register_event<reshade::addon_event::copy_resource>(OnCopyResource);
      reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
   }

   inline void UnregisterEvents()
   {
      Detail::g_rv_init_tracking_active.store(false, std::memory_order_release);
      reshade::unregister_event<reshade::addon_event::init_resource>(OnInitResource);
      reshade::unregister_event<reshade::addon_event::map_buffer_region>(OnMapBufferRegion);
      reshade::unregister_event<reshade::addon_event::unmap_buffer_region>(OnUnmapBufferRegion);
      reshade::unregister_event<reshade::addon_event::update_buffer_region>(OnUpdateBufferRegion);
      reshade::unregister_event<reshade::addon_event::copy_buffer_region>(OnCopyBufferRegion);
      reshade::unregister_event<reshade::addon_event::copy_resource>(OnCopyResource);
      reshade::unregister_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
   }
} // namespace Q2CameraHistory
