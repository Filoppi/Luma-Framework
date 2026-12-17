#pragma once

// Motion vectors, step d: the fill. Every pixel no model wrote its motion to (still the sentinel) gets the camera's motion, reprojected from the scene
// depth (see "Luma_SS2_MVFill.hlsl"): world geometry from its depth, the sky (depth 1) by its direction only.
// - Runs once per frame, right before the mid frame depth clear that starts pass 1 (the clear destroys the world depth); if that clear never comes,
//   right before the bloom prefilter (the world depth is then still intact, so this is as exact; only when the clear did come and the fill was skipped at
//   it (its conditions weren't met there) does the depth hold just what was drawn after the clear, and the result is a fallback, not exact).
// - Pass 0's cameras (the world draw's, "SS2MotionHistory::Detail::ReadCamera()") against the same pass of last frame; the inverses are built in double from the
//   rows composed as the models' b10 does ("SS2MotionVectors::ComposeViewProjection()", VP = P * V, the rows being matrix columns); the shader gets one
//   matrix, previous VP * inverse of this frame's VP, for the world, and the three no translation matrices of the sky.
// - The depth is unprojected at its own jittered sample position (pixel centre minus the jitter, in NDC), the jitter offset being passed in the constants.
// - Runs only while something consumes the motion vectors ("SS2MotionVectors::IsActive()").
// - The OM is unbound for the dispatch (the depth buffer can't be a shader resource while it's a DSV); every binding touched is restored.
//
// Threading: everything here runs on the thread of the events that call it; no mutex is held across a D3D call (the history and target are copied out first).

#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

namespace SS2MotionFill
{
   inline bool g_enable = true; // "MV Fill"
   // DEVELOPMENT only: also write the per pixel motion beyond the camera's own to a texture ("MV Warp Test" toggles it, see "mv_warp_test.h")
   inline bool g_object_motion_enable = false;
   // The "mv.*" counters (MCP): the last finished frame's values
   inline uint32_t g_runs_frame = 0, g_runs_last_frame = 0;
   inline uint32_t g_at_clear_frame = 0, g_at_clear_last_frame = 0;
   inline uint32_t g_at_prefilter_frame = 0, g_at_prefilter_last_frame = 0;

   // Set by a run (any thread), reset at present
   inline std::atomic<bool> g_ran_this_frame = false;

   // The camera matrices of the fill and the blur (shared head of their b0), all row major and composed in double on the CPU: clip = M * (x, y, z, w)
   struct Reprojection
   {
      float reprojection[4][4];                     // Previous view projection * inverse of this frame's: (NDC xy, depth, 1) of this frame to last frame's clip
      float inv_cur_view_proj_no_translation[4][4]; // This frame's clip to the sky's direction (the view's translation zeroed, as the game draws the sky)
      float cur_view_proj_no_translation[4][4];     // The sky's direction (x, y, z, 1) to this frame's clip
      float prev_view_proj_no_translation[4][4];    // Same with last frame's camera
   };
   static_assert(sizeof(Reprojection) == 256, "the matrices head both b0 layouts, fixed by the shaders");

   // b0 as the shader reads it
   struct Constants
   {
      Reprojection reprojection;
      uint32_t size[2];
      float jitter_ndc[2];       // The NDC offset the depth was rasterised with (y up): the depth sample of a pixel sits at its centre + this
      uint32_t object_motion;    // 1: also write the object motion texture (DEVELOPMENT "MV Warp Test"), 0: model pixels are skipped
      uint32_t pad[3];
   };
   static_assert(sizeof(Constants) == 288, "b0 layout is fixed by the shader");

   struct State
   {
      ComPtr<ID3D11Resource> depth_resource; // The depth buffer the SRV views (kept alive, so its address can't come back for another resource)
      ComPtr<ID3D11ShaderResourceView> depth_srv;
      ComPtr<ID3D11Buffer> constants;
      bool logged_no_srv = false;
      bool logged_no_uav = false;
      bool checked_inverse = false; // The inverse's accuracy was logged
      bool logged_singular = false;
#if DEVELOPMENT
      ComPtr<ID3D11Texture2D> object_motion; // R16_FLOAT, scene size: pixels a model moved beyond the camera's own motion
      ComPtr<ID3D11UnorderedAccessView> object_motion_uav;
      ComPtr<ID3D11ShaderResourceView> object_motion_srv;
      UINT object_motion_width = 0, object_motion_height = 0;
#endif

      ~State();

      // The device data is going away, or the consumers turned off (see "OnPresent()"): nothing of the fill is kept
      void Release()
      {
         depth_srv.reset();
         depth_resource.reset();
         constants.reset();
#if DEVELOPMENT
         object_motion_srv.reset();
         object_motion_uav.reset();
         object_motion.reset();
#endif
      }
   };

   // The state the fill last ran with, released when the motion vectors stop being needed (see "OnPresent()"). Render thread only.
   inline State* g_last_state = nullptr;
   inline bool g_was_active = false;
   inline State::~State()
   {
      if (g_last_state == this)
         g_last_state = nullptr;
   }

   namespace Detail
   {
      using Mat4 = std::array<std::array<double, 4>, 4>; // [row][column]

      // Clip = M * (world, 1), the same composition as the models' b10 (see "SS2MotionVectors::ComposeViewProjection()")
      inline Mat4 ViewProjection(const float rows[8][4], bool zero_translation)
      {
         double m[4][4];
         SS2MotionVectors::ComposeViewProjection(rows, zero_translation, m);
         Mat4 result = {};
         for (int i = 0; i < 4; i++)
         {
            for (int j = 0; j < 4; j++)
               result[i][j] = m[i][j];
         }
         return result;
      }

      inline Mat4 Multiply(const Mat4& a, const Mat4& b)
      {
         Mat4 result = {};
         for (int i = 0; i < 4; i++)
         {
            for (int j = 0; j < 4; j++)
            {
               double sum = 0.0;
               for (int k = 0; k < 4; k++)
                  sum += a[i][k] * b[k][j];
               result[i][j] = sum;
            }
         }
         return result;
      }

      // Gauss-Jordan with partial pivoting. False if singular.
      inline bool Invert(const Mat4& m, Mat4& inverse)
      {
         double a[4][8];
         for (int i = 0; i < 4; i++)
         {
            for (int j = 0; j < 4; j++)
            {
               a[i][j] = m[i][j];
               a[i][4 + j] = i == j ? 1.0 : 0.0;
            }
         }
         for (int c = 0; c < 4; c++)
         {
            int pivot = c;
            for (int r = c + 1; r < 4; r++)
            {
               if (std::abs(a[r][c]) > std::abs(a[pivot][c]))
                  pivot = r;
            }
            if (std::abs(a[pivot][c]) < 1e-300)
               return false;
            if (pivot != c)
            {
               for (int j = 0; j < 8; j++)
                  std::swap(a[c][j], a[pivot][j]);
            }
            const double scale = 1.0 / a[c][c];
            for (int j = 0; j < 8; j++)
               a[c][j] *= scale;
            for (int r = 0; r < 4; r++)
            {
               if (r == c)
                  continue;
               const double factor = a[r][c];
               for (int j = 0; j < 8; j++)
                  a[r][j] -= factor * a[c][j];
            }
         }
         for (int i = 0; i < 4; i++)
         {
            for (int j = 0; j < 4; j++)
               inverse[i][j] = a[i][4 + j];
         }
         return true;
      }

      // Largest |M * inverse - identity|
      inline double InverseError(const Mat4& m, const Mat4& inverse)
      {
         double error = 0.0;
         for (int i = 0; i < 4; i++)
         {
            for (int j = 0; j < 4; j++)
            {
               double sum = 0.0;
               for (int k = 0; k < 4; k++)
                  sum += m[i][k] * inverse[k][j];
               error = (std::max)(error, std::abs(sum - (i == j ? 1.0 : 0.0)));
            }
         }
         return error;
      }

      inline void Log(reshade::log::level level, const std::string& text)
      {
         reshade::log::message(level, ("[SS2 MV Fill] " + text).c_str());
      }

      // The cameras of pass 0 (the model draws of the pass bound them), else the world's. Shared with the motion blur. False if there is none.
      inline bool SelectCameras(SS2MotionHistory::DeviceState& history, SS2MotionHistory::Camera& current, SS2MotionHistory::Camera& previous)
      {
         const std::lock_guard lock(history.mutex);
         if (history.pass_current[0].valid)
         {
            current = history.pass_current[0];
            previous = history.pass_previous[0].valid ? history.pass_previous[0] : current;
         }
         else
         {
            current = history.current_camera;
            previous = history.previous_camera.valid ? history.previous_camera : current;
         }
         return current.valid;
      }

      // The matrices of the reprojection from this frame's camera to last frame's (see "Reprojection"). False if this frame's view projection is singular.
      // "checked": the accuracy of the inverses is logged once through "Log" (null: not logged).
      inline bool ComputeReprojection(const SS2MotionHistory::Camera& current, const SS2MotionHistory::Camera& previous, Reprojection& out, bool* checked, const char* log_tag)
      {
         const Mat4 cur_view_proj = ViewProjection(current.rows, false);
         const Mat4 prev_view_proj = ViewProjection(previous.rows, false);
         const Mat4 cur_view_proj_no_translation = ViewProjection(current.rows, true);
         const Mat4 prev_view_proj_no_translation = ViewProjection(previous.rows, true);
         Mat4 inverse, inverse_no_translation;
         if (!Invert(cur_view_proj, inverse) || !Invert(cur_view_proj_no_translation, inverse_no_translation))
            return false;
         if (checked && !std::exchange(*checked, true))
         {
            const double error = InverseError(cur_view_proj, inverse);
            const double error_no_translation = InverseError(cur_view_proj_no_translation, inverse_no_translation);
            Log(error <= 1e-9 && error_no_translation <= 1e-9 ? reshade::log::level::info : reshade::log::level::warning, std::string(log_tag ? log_tag : "") + "VP * InvVP - I: max " + std::to_string(error) + ", without translation " + std::to_string(error_no_translation));
         }
         const Mat4 reprojection = Multiply(prev_view_proj, inverse);
         for (int i = 0; i < 4; i++)
         {
            for (int j = 0; j < 4; j++)
            {
               out.reprojection[i][j] = float(reprojection[i][j]);
               out.inv_cur_view_proj_no_translation[i][j] = float(inverse_no_translation[i][j]);
               out.cur_view_proj_no_translation[i][j] = float(cur_view_proj_no_translation[i][j]);
               out.prev_view_proj_no_translation[i][j] = float(prev_view_proj_no_translation[i][j]);
            }
         }
         return true;
      }

      // The compositions and inversions are a pure function of the two cameras' rows and the fill and the blur ask for the same pair each frame: the last
      // result is kept and reused (the same rows give the same matrices), so the four compositions and two inversions run once per frame.
      struct ReprojectionCache
      {
         float current[8][4] = {};
         float previous[8][4] = {};
         Reprojection result = {};
         bool ok = false;
         bool valid = false;
      };
      inline std::mutex g_reprojection_mutex; // Never held across a D3D call (there is none here)
      inline ReprojectionCache g_reprojection_cache;

      inline bool BuildReprojection(const SS2MotionHistory::Camera& current, const SS2MotionHistory::Camera& previous, Reprojection& out, bool* checked = nullptr, const char* log_tag = nullptr)
      {
         const bool want_log = checked && !*checked; // The accuracy log needs the computation
         if (!want_log)
         {
            const std::lock_guard lock(g_reprojection_mutex);
            const ReprojectionCache& cache = g_reprojection_cache;
            if (cache.valid && std::memcmp(cache.current, current.rows, sizeof(cache.current)) == 0 && std::memcmp(cache.previous, previous.rows, sizeof(cache.previous)) == 0)
            {
               if (cache.ok)
                  out = cache.result;
               return cache.ok;
            }
         }
         Reprojection result = {};
         const bool ok = ComputeReprojection(current, previous, result, checked, log_tag);
         {
            const std::lock_guard lock(g_reprojection_mutex);
            ReprojectionCache& cache = g_reprojection_cache;
            std::memcpy(cache.current, current.rows, sizeof(cache.current));
            std::memcpy(cache.previous, previous.rows, sizeof(cache.previous));
            cache.result = result;
            cache.ok = ok;
            cache.valid = true;
         }
         if (ok)
            out = result;
         return ok;
      }

      // The depth SRV (R32_FLOAT view of the R32_TYPELESS depth buffer), created once per depth resource. Null (and logged once) if it can't be.
      inline ID3D11ShaderResourceView* EnsureDepthSRV(ID3D11Device* native_device, State& state, ID3D11DepthStencilView* dsv, UINT width, UINT height)
      {
         ComPtr<ID3D11Resource> resource;
         dsv->GetResource(resource.put());
         if (!resource)
            return nullptr;
         if (resource.get() == state.depth_resource.get() && state.depth_srv)
            return state.depth_srv.get();
         state.depth_srv.reset();
         state.depth_resource.reset();

         ComPtr<ID3D11Texture2D> texture;
         if (FAILED(resource->QueryInterface(texture.put())))
            return nullptr;
         D3D11_TEXTURE2D_DESC desc;
         texture->GetDesc(&desc);
         const bool usable = (desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0 && desc.SampleDesc.Count == 1 && desc.ArraySize == 1 && desc.Width == width && desc.Height == height && (desc.Format == DXGI_FORMAT_R32_TYPELESS || desc.Format == DXGI_FORMAT_R32_FLOAT);
         if (!usable)
         {
            if (!std::exchange(state.logged_no_srv, true))
               Log(reshade::log::level::warning, "the scene depth buffer can't be read as a shader resource (bind flags " + std::to_string(desc.BindFlags) + ", format " + std::to_string(desc.Format) + ", " + std::to_string(desc.Width) + "x" + std::to_string(desc.Height) + "), fill off");
            return nullptr;
         }
         D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
         srv_desc.Format = DXGI_FORMAT_R32_FLOAT;
         srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
         srv_desc.Texture2D.MipLevels = 1;
         ComPtr<ID3D11ShaderResourceView> srv;
         if (FAILED(native_device->CreateShaderResourceView(resource.get(), &srv_desc, srv.put())))
         {
            if (!std::exchange(state.logged_no_srv, true))
               Log(reshade::log::level::warning, "creating the depth shader resource view failed, fill off");
            return nullptr;
         }
         state.depth_resource = std::move(resource);
         state.depth_srv = std::move(srv);
         return state.depth_srv.get();
      }
   } // namespace Detail

   // Runs the fill once per frame. "dsv": the scene's depth view (intact depth). "at_clear": which hook calls it (counters only).
   // "uav_max_count": the device's UAV slot count (for the state stacks). Returns whether the dispatch ran.
   inline bool Run(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, SS2MotionHistory::DeviceState& history, SS2MotionVectors::State& mv_state, State& state, ID3D11ComputeShader* cs, ID3D11DepthStencilView* dsv, UINT uav_max_count, bool at_clear, bool caller_saves_state = false)
   {
      if (!g_enable || !SS2MotionVectors::IsActive() || !mv_state.sentinel_cleared.load(std::memory_order_relaxed) || !cs || !dsv || g_ran_this_frame.load()) // Not cleared: the target holds an old frame
         return false;

      g_last_state = &state;
      ComPtr<ID3D11UnorderedAccessView> mv_uav;
      UINT width, height;
      {
         const std::lock_guard lock(mv_state.mutex);
         mv_uav = mv_state.uav;
         width = mv_state.width;
         height = mv_state.height;
      }
      if (!mv_uav)
      {
         if (width != 0 && !std::exchange(state.logged_no_uav, true))
            Detail::Log(reshade::log::level::warning, "no typed UAV on the motion vector target, fill off");
         return false;
      }

      // The cameras of pass 0 (the model draws of the pass bound them), else the world's
      SS2MotionHistory::Camera current, previous;
      if (!Detail::SelectCameras(history, current, previous))
         return false;

      ID3D11ShaderResourceView* const depth_srv = Detail::EnsureDepthSRV(native_device, state, dsv, width, height);
      if (!depth_srv)
         return false;
      if (!state.constants)
      {
         const CD3D11_BUFFER_DESC constants_desc(sizeof(Constants), D3D11_BIND_CONSTANT_BUFFER);
         if (FAILED(native_device->CreateBuffer(&constants_desc, nullptr, state.constants.put())))
            return false;
      }

      Constants constants = {};
      if (!Detail::BuildReprojection(current, previous, constants.reprojection, &state.checked_inverse))
      {
         if (!std::exchange(state.logged_singular, true))
            Detail::Log(reshade::log::level::warning, "the view projection can't be inverted");
         return false;
      }
      constants.size[0] = width;
      constants.size[1] = height;
      {
         // The depth was rasterised shifted by the jitter (NDC y up): pixel offset 2 * x / width, -2 * y / height
         float jitter_x, jitter_y;
         SS2Jitter::GetJitterPixels(jitter_x, jitter_y);
         constants.jitter_ndc[0] = 2.f * jitter_x / float(width);
         constants.jitter_ndc[1] = -2.f * jitter_y / float(height);
      }
#if DEVELOPMENT
      constants.object_motion = g_object_motion_enable ? 1 : 0;
#endif
      native_device_context->UpdateSubresource(state.constants.get(), 0, nullptr, &constants, 0, 0);

      g_ran_this_frame = true;
      {
         // The depth (a DSV) and the motion vector target (an RTV) can't be bound for the dispatch: the output merger is emptied and put back after
         DrawStateStack<DrawStateStackType::FullGraphics> graphics_state;
         DrawStateStack<DrawStateStackType::Compute> compute_state;
         if (!caller_saves_state) // Else the caller cached the state once for all its passes (it restores it after the last)
         {
            graphics_state.Cache(native_device_context, uav_max_count);
            compute_state.Cache(native_device_context, 2); // Only u0 and u1 are touched
         }

#if DEVELOPMENT
         // The object motion texture (recreated on a size change), bound at u1 only while the test wants it
         ID3D11UnorderedAccessView* object_motion_uav = nullptr;
         if (g_object_motion_enable)
         {
            if (!state.object_motion || state.object_motion_width != width || state.object_motion_height != height)
            {
               state.object_motion_srv.reset();
               state.object_motion_uav.reset();
               state.object_motion.reset();
               const CD3D11_TEXTURE2D_DESC object_motion_desc(DXGI_FORMAT_R16_FLOAT, width, height, 1, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
               if (SUCCEEDED(native_device->CreateTexture2D(&object_motion_desc, nullptr, state.object_motion.put())) && SUCCEEDED(native_device->CreateUnorderedAccessView(state.object_motion.get(), nullptr, state.object_motion_uav.put())) && SUCCEEDED(native_device->CreateShaderResourceView(state.object_motion.get(), nullptr, state.object_motion_srv.put())))
               {
                  state.object_motion_width = width;
                  state.object_motion_height = height;
               }
               else
               {
                  state.object_motion_srv.reset();
                  state.object_motion_uav.reset();
                  state.object_motion.reset();
               }
            }
            object_motion_uav = state.object_motion_uav.get();
         }
#endif
         native_device_context->OMSetRenderTargets(0, nullptr, nullptr);
         ID3D11ShaderResourceView* const srv = depth_srv;
         ID3D11UnorderedAccessView* const uav = mv_uav.get();
         ID3D11Buffer* const constants_buffer = state.constants.get();
         native_device_context->CSSetShader(cs, nullptr, 0);
         native_device_context->CSSetShaderResources(0, 1, &srv);
         native_device_context->CSSetConstantBuffers(0, 1, &constants_buffer);
         native_device_context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
#if DEVELOPMENT
         if (object_motion_uav)
            native_device_context->CSSetUnorderedAccessViews(1, 1, &object_motion_uav, nullptr);
#endif
         const UINT groups_x = (width + 8 - 1) / 8;
         const UINT groups_y = (height + 8 - 1) / 8;
         native_device_context->Dispatch(groups_x, groups_y, 1);
#if DEVELOPMENT
         Trace::CustomDispatch(native_device_context, "SS2 MV Fill", groups_x, groups_y, 1);
#endif
         ID3D11UnorderedAccessView* const null_uav = nullptr;
         native_device_context->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
         native_device_context->CSSetUnorderedAccessViews(1, 1, &null_uav, nullptr);
         ID3D11ShaderResourceView* const null_srv = nullptr;
         native_device_context->CSSetShaderResources(0, 1, &null_srv);

         if (!caller_saves_state)
         {
            compute_state.Restore(native_device_context);
            graphics_state.Restore(native_device_context);
         }
      }
      g_runs_frame++;
      (at_clear ? g_at_clear_frame : g_at_prefilter_frame)++;
      return true;
   }

   // At present: the frame's counters are published, the per frame flag reset. When the motion vectors stopped being needed, the depth view (a reference on
   // the game's depth buffer), the constants and the object motion texture are released (the next run recreates them).
   inline void OnPresent()
   {
      const bool active = SS2MotionVectors::IsActive();
      if (g_was_active && !active && g_last_state)
         g_last_state->Release();
      g_was_active = active;
      g_runs_last_frame = std::exchange(g_runs_frame, 0);
      g_at_clear_last_frame = std::exchange(g_at_clear_frame, 0);
      g_at_prefilter_last_frame = std::exchange(g_at_prefilter_frame, 0);
      g_ran_this_frame = false;
   }
} // namespace SS2MotionFill
