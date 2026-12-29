#pragma once
// Camera jitter, constant-buffer discovery, and shared TAA/sticky reference state.
// Included by main.cpp after render_scale_hook.h in the single-TU hook build.

struct FrameJitterEntry { volatile LONG frame = -1; float jx = 0.0f, jy = 0.0f; };
static FrameJitterEntry g_frame_jitter[16];
static float g_matjit_px[2] = {};

static inline bool GetFrameJitterPx(uint32_t frame, float& out_jx, float& out_jy) {
   FrameJitterEntry& e = g_frame_jitter[frame & 15u];
   if (InterlockedCompareExchange(&e.frame, 0, 0) == (LONG)frame) {
      MemoryBarrier(); out_jx = e.jx; out_jy = e.jy; return true;
   }
   out_jx = g_matjit_px[0]; out_jy = g_matjit_px[1]; return false;
}

static inline bool ComputeFrameMatJitDelta(LONG frame, float* dx, float* dy) {
   const unsigned int w = (g_graph_width > 0) ? (unsigned int)g_graph_width : 0;
   const unsigned int h = (g_graph_height > 0) ? (unsigned int)g_graph_height : 0;
   if (w == 0 || h == 0) return false;
   float jx = 0.0f, jy = 0.0f; GetFrameJitterPx((uint32_t)frame, jx, jy);
   *dx = 2.0f * jx / (float)w; *dy = 2.0f * jy / (float)h; return true;
}

// Base switches. Signs are runtime-controlled; defaults are unit gain.
static bool g_inject_jitter = true, g_cam_readback = false, g_taa_dump = false, g_enable_sr = true;
static volatile LONG g_no_swapchain_upgrade = 0;
static volatile LONG g_up_calls = 0, g_up_drawn = 0, g_up_no_capture = 0, g_up_cooldown = 0;
static volatile LONG g_up_no_rtv = 0, g_up_size = 0, g_up_size_tol = 0, g_up_settings = 0, g_up_draw_fail = 0;
static bool g_jitter_force_zero = false, g_jitter_via_matrix = true;
static float g_jitter_scale = 1.0f, g_dlss_jitter_factor = 1.0f, g_dlss_jitter_factor_y = -1.0f;
static int g_jitter_hold = 0; static float g_mv_jitter_factor = 0.0f;
static float g_jitter_sign_x = 1.0f, g_jitter_sign_y = 1.0f, g_mv_jitter_sign_x = 1.0f, g_mv_jitter_sign_y = 1.0f;

constexpr float HaltonSeq(uint32_t index, uint32_t base) {
   float result = 0.0f, fraction = 1.0f / (float)base;
   while (index > 0) {
      result += (float)(index % base) * fraction;
      index /= base; fraction /= (float)base;
   }
   return result;
}

// --- Mapped constant-buffer pools -------------------------------------------------
static volatile LONG g_cb_map_calls = 0, g_cb_map_hits = 0;
static volatile LONG64 g_cam_cb_native = 0;
struct BigBufferMap { uint64_t handle = 0; void* data = nullptr; uint64_t offset = 0, size = 0; int maps = 0; };
static BigBufferMap g_big_maps[8]; static int g_big_map_events = 0;

// Replace the pointer on every DISCARD map; the previous address may be freed.
static void TrackBigBufferMap(uint64_t handle, void* data, uint64_t offset, uint64_t size) {
   if (size < (256u << 10) || data == nullptr) return;
   for (int i = 0; i < 8; ++i) {
      if (g_big_maps[i].handle == handle) {
         g_big_maps[i].data = data; g_big_maps[i].offset = offset; g_big_maps[i].size = size;
         ++g_big_maps[i].maps; return;
      }
      if (g_big_maps[i].handle == 0) {
         g_big_maps[i].handle = handle; g_big_maps[i].data = data;
         g_big_maps[i].offset = offset; g_big_maps[i].size = size; g_big_maps[i].maps = 1;
         ++g_big_map_events; return;
      }
   }
}

// Per-draw VS b0 can be a transient buffer outside the big pools.
struct MappedBuf { uint64_t handle = 0; void* data = nullptr; uint64_t offset = 0, size = 0; bool write_discard = false; };
static constexpr int kTlMappedMax = 32;
static thread_local MappedBuf tl_mapped[kTlMappedMax] = {};
static LONG g_bind_unmap_events = 0, g_bind_patch_count = 0;

static void TrackMappedBuffer(uint64_t handle, void* data, uint64_t offset, uint64_t size, bool write_discard) {
   if (handle == 0 || size == 0) return;
   int free_slot = -1;
   for (int i = 0; i < kTlMappedMax; ++i) {
      if (tl_mapped[i].handle == handle) {
         tl_mapped[i].data = data; tl_mapped[i].offset = offset; tl_mapped[i].size = size;
         tl_mapped[i].write_discard = write_discard; return;
      }
      if ((tl_mapped[i].data == nullptr || tl_mapped[i].handle == 0) && free_slot < 0) free_slot = i;
   }
   int slot = free_slot;
   if (slot < 0) {
      slot = 0;
      for (int i = 1; i < kTlMappedMax; ++i)
         if (tl_mapped[i].size < tl_mapped[slot].size) slot = i;
   }
   tl_mapped[slot].handle = handle; tl_mapped[slot].data = data; tl_mapped[slot].offset = offset;
   tl_mapped[slot].size = size; tl_mapped[slot].write_discard = write_discard;
}

static void ProbeMapBufferRegion(reshade::api::device*, reshade::api::resource resource,
   uint64_t offset, uint64_t size, reshade::api::map_access access, void** data) {
   InterlockedIncrement(&g_cb_map_calls);
   const LONG64 target = g_cam_cb_native;
   if (target != 0 && (LONG64)resource.handle == target) InterlockedIncrement(&g_cb_map_hits);
   // ReShade reports UINT64_MAX for whole-buffer maps; the description bounds the scan.
   UINT64 buffer_size = 0;
   if (resource.handle != 0) {
      D3D11_BUFFER_DESC desc = {};
      reinterpret_cast<ID3D11Buffer*>(resource.handle)->GetDesc(&desc);
      buffer_size = desc.ByteWidth;
   }
   TrackBigBufferMap(resource.handle, (data != nullptr) ? *data : nullptr, offset, buffer_size);
   uint64_t mapped_size = size;
   if (mapped_size == UINT64_MAX || mapped_size > buffer_size - offset) mapped_size = buffer_size - offset;
   const bool write_discard = (access == reshade::api::map_access::write_discard);
   TrackMappedBuffer(resource.handle, (data != nullptr) ? *data : nullptr, offset, mapped_size, write_discard);
}

static void OnDigimonMapBufferRegion(reshade::api::device* device, reshade::api::resource resource,
   uint64_t offset, uint64_t size, reshade::api::map_access access, void** data) {
   ProbeMapBufferRegion(device, resource, offset, size, access, data);
}

static bool IsPooledHandle(uint64_t handle) {
   for (int i = 0; i < 8; ++i) if (g_big_maps[i].handle == handle) return true;
   return false;
}

// --- Scene constant-buffer bindings and draw plan ---------------------------------
struct SceneCbBinding {
   uint64_t handle = 0; uint32_t first = 0, num = 0;
   int state = 0; bool mapseen = false; LONG patched_frame = -1;
   uint8_t block[256] = {}; bool captured = false;
   int main_pass = 0, slot = 0; uint64_t rt0 = 0;
   uint32_t cam_off = 0; int cam_found = 0;
   void* rebind_cb = nullptr; uint32_t rebind_num = 0;
   bool block_dirty = false; float value[16] = {};
   uint8_t p40_view = 0, p40_vp = 0; LONG p40_frame = -1;
   uint8_t has_dsv = 0;        // Build 110: draw binds a depth-stencil view (depth-tested scene pass)
};
constexpr int kSceneBindMax = 2048;
static SceneCbBinding g_scene_binds[kSceneBindMax];
static int g_scene_bind_count = 0; static LONG g_bind_dropped = 0;

// The draw hook runs on multiple threads; a shared context cache would be UAF.
struct SceneBindContext { ID3D11DeviceContext* ctx = nullptr; com_ptr<ID3D11DeviceContext1> ctx1; };
static thread_local SceneBindContext g_scene_bind_ctx;
struct BindHandleProgress { uint64_t handle = 0; LONG frame = -1, gen = -1; int total = 0, written = 0; };
static thread_local BindHandleProgress g_bind_progress[8];
static volatile LONG g_bind_progress_gen = 0;

struct SceneDrawPlan { uint64_t handle = 0, rt0 = 0; uint32_t first = 0, num = 0; uint8_t valid = 0, scene = 0, has_dsv = 0, with_b0 = 0; };
constexpr int kScenePlanMax = 16384, kScenePlanSlices = 32;
constexpr int kScenePlanRefreshPeriod = 128, kScenePlanSliceWidth = kScenePlanMax / kScenePlanSlices;
static SceneDrawPlan g_scene_plan[kScenePlanMax];
static volatile LONG g_scene_plan_invalid = 1, g_scene_plan_sweep = 0;
static LONG g_scene_plan_draws = 0;
static bool P42Selected(uint64_t rt); static bool P42HasSelection(void);

// Merge repeated draws of one block; non-zero has_dsv is sticky for the frame.
static void AddSceneCbBinding(uint64_t handle, uint32_t first, uint32_t num,
   float /*vp_w*/, float /*vp_h*/, int slot = 0, uint64_t rt0 = 0, uint8_t has_dsv = 0) {
   const int count = g_scene_bind_count;
   if (count >= kSceneBindMax) { ++g_bind_dropped; return; }
   for (int i = 0; i < count; ++i)
      if (g_scene_binds[i].handle == handle && g_scene_binds[i].first == first &&
         g_scene_binds[i].slot == slot) {
         if (rt0 != 0 && g_scene_binds[i].rt0 == 0) g_scene_binds[i].rt0 = rt0;
         else if (rt0 != 0 && P42HasSelection() && !P42Selected(g_scene_binds[i].rt0) && P42Selected(rt0))
            g_scene_binds[i].rt0 = rt0;
         if (has_dsv != 0) g_scene_binds[i].has_dsv = 1;
         return;
      }
   SceneCbBinding& bind = g_scene_binds[count];
   bind.handle = handle; bind.first = first; bind.num = num;
   bind.slot = slot; bind.rt0 = rt0; bind.has_dsv = has_dsv;
   bind.state = 0; bind.patched_frame = -1; bind.p40_frame = -1;
   bind.main_pass = 0; bind.captured = false; bind.block_dirty = false;
   bind.cam_found = 0; bind.cam_off = 0; memset(bind.value, 0, sizeof(bind.value));
   g_scene_bind_count = count + 1;  // publish after the slot is complete
}

static void ResetScenePlan() {
   g_scene_bind_count = 0; g_bind_patch_count = 0;
   InterlockedIncrement(&g_bind_progress_gen);
   for (int i = 0; i < kScenePlanMax; ++i) g_scene_plan[i].valid = 0;
}

// Only full-frame-graph viewports feed the scene binding table.
static void RecordSceneCbBinding(ID3D11DeviceContext* ctx, LONG frame_draw_index) {
   if (frame_draw_index == 0) g_scene_bind_count = 0;
   if (g_scene_bind_count >= kSceneBindMax || g_graph_width <= 0 || g_graph_height <= 0) return;
   UINT vp_count = 1; D3D11_VIEWPORT vp = {};
   ctx->RSGetViewports(&vp_count, &vp);
   if (vp_count != 1 || (unsigned int)vp.Width != (unsigned int)g_graph_width ||
      (unsigned int)vp.Height != (unsigned int)g_graph_height) return;
   if (g_scene_bind_ctx.ctx != ctx) {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() == nullptr) return;
   ID3D11Buffer* cb = nullptr; UINT first = 0, num = 0;
   g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, 1, &cb, &first, &num);
   if (cb == nullptr) return;
   const uint64_t handle = (uint64_t)(uintptr_t)cb;
   cb->Release();
   if (num == 0) return;
   for (int i = 0; i < g_scene_bind_count; ++i)
      if (g_scene_binds[i].handle == handle && g_scene_binds[i].first == first) return;
   SceneCbBinding& bind = g_scene_binds[g_scene_bind_count++];
   bind.handle = handle; bind.first = first; bind.num = num;
   bind.state = 0; bind.patched_frame = -1; memset(bind.value, 0, sizeof(bind.value));
}

static bool IsCameraMatrix(const float* m)
{
   // Zeros of the measured matrix: indices 1, 4, 6, 9, 13 (not 8 -- that is the x of the
   // forward vector, see the value dump in the trace).
   if (m[1] != 0.0f || m[4] != 0.0f || m[6] != 0.0f || m[9] != 0.0f || m[13] != 0.0f)
      return false;
   const float sx = fabsf(m[0]);
   const float sy = fabsf(m[5]);
   if (sx < 0.2f || sx > 8.0f || sy < 0.2f || sy > 8.0f)
      return false;
   const float len = sqrtf(m[8] * m[8] + m[9] * m[9] + m[10] * m[10]);
   return len > 0.9f && len < 1.1f;
}

static bool NormaliseCameraMatrix(const float* m, float* out, bool* was_transposed)
{
   if (IsCameraMatrix(m))
   {
      memcpy(out, m, 64);
      *was_transposed = false;
      return true;
   }

   float t[16];
   for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c)
         t[r * 4 + c] = m[c * 4 + r];
   if (IsCameraMatrix(t))
   {
      memcpy(out, t, 64);
      *was_transposed = true;
      return true;
   }
   return false;
}

// Shift the projection by dx/dy in clip space; restore the pool's orientation.
static bool PatchCameraMatrixBlock(float* m, float dx, float dy, bool* was_transposed) {
   float norm[16]; bool transposed = false;
   if (!NormaliseCameraMatrix(m, norm, &transposed)) return false;
   float out[16]; memcpy(out, norm, 64);
   out[0] += dx * norm[12]; out[1] += dx * norm[13]; out[2] += dx * norm[14]; out[3] += dx * norm[15];
   out[4] += dy * norm[12]; out[5] += dy * norm[13]; out[6] += dy * norm[14]; out[7] += dy * norm[15];
   if (transposed) {
      float back[16];
      for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) back[r * 4 + c] = out[c * 4 + r];
      memcpy(out, back, 64);
   }
   memcpy(m, out, 64);
   if (was_transposed != nullptr) *was_transposed = transposed;
   return true;
}

// --- JIT reference matrix: seqlock publication, validation, history ---------------
static float g_jit_ref[16] = {};
static volatile LONG g_jit_ref_seq = 0, g_jit_ref_lock = 0, g_jit_ref_tears = 0, g_jit_ref_spins = 0;

static void PublishJitRef(const float* m) {
   while (InterlockedCompareExchange(&g_jit_ref_lock, 1, 0) != 0) YieldProcessor();
   InterlockedIncrement(&g_jit_ref_seq);   // odd: writer active
   MemoryBarrier(); memcpy(g_jit_ref, m, 64); MemoryBarrier();
   InterlockedIncrement(&g_jit_ref_seq);   // even: complete
   MemoryBarrier(); InterlockedExchange(&g_jit_ref_lock, 0);
}

// Bounded wait: a stale frame is preferable to stalling the render thread forever.
static bool SnapshotJitRef(float* out) {
   for (int spin = 0; spin < 1000; ++spin) {
      const LONG s1 = g_jit_ref_seq;
      if ((s1 & 1) != 0) { YieldProcessor(); continue; }
      MemoryBarrier(); memcpy(out, g_jit_ref, 64); MemoryBarrier();
      if (g_jit_ref_seq == s1) return true;
      InterlockedIncrement(&g_jit_ref_tears);
   }
   memcpy(out, g_jit_ref, 64); InterlockedIncrement(&g_jit_ref_spins); return false;
}

constexpr float kRefJumpPct = 0.02f;
static volatile LONG g_jit_ref_jump_x1e4 = 200, g_jit_ref_pending_valid = 0, g_jit_ref_pending_frame = -1;
static volatile LONG g_jit_ref_refused = 0, g_jit_ref_jumps = 0, g_shit_ad_f = 0, g_shit_rj_f = 0, g_shit_jp_f = 0;
static volatile LONG g_jit_ref_dhist[6] = {};
static float g_jit_ref_pending[16] = {};

static float RefMaxDelta(const float* a, const float* b) {
   float worst = 0.0f;
   for (int i = 0; i < 16; ++i) {
      const float scale = (fabsf(b[i]) > 1.0f) ? fabsf(b[i]) : 1.0f;
      const float d = fabsf(a[i] - b[i]) / scale;
      if (d > worst) worst = d;
   }
   return worst;
}

static bool IsValidViewProj(const float* m) {
   for (int i = 0; i < 16; ++i)
      if (!std::isfinite(m[i]) || fabsf(m[i]) >= 1e6f) return false;
   const float c0x = m[0], c0y = m[4], c0z = m[8], c1x = m[1], c1y = m[5], c1z = m[9];
   const float c2x = m[2], c2y = m[6], c2z = m[10], c3x = m[3], c3y = m[7], c3z = m[11];
   const float l0 = sqrtf(c0x * c0x + c0y * c0y + c0z * c0z);
   const float l1 = sqrtf(c1x * c1x + c1y * c1y + c1z * c1z);
   const float l3 = sqrtf(c3x * c3x + c3y * c3y + c3z * c3z);
   if (l3 < 0.95f || l3 > 1.05f) return false;
   if (l0 < 0.2f || l0 > 25.0f || l1 < 0.2f || l1 > 25.0f) return false;
   const float d01 = fabsf(c0x * c1x + c0y * c1y + c0z * c1z) / (l0 * l1);
   const float d03 = fabsf(c0x * c3x + c0y * c3y + c0z * c3z) / (l0 * l3);
   const float d13 = fabsf(c1x * c3x + c1y * c3y + c1z * c3z) / (l1 * l3);
   if (d01 >= 0.03f || d03 >= 0.03f || d13 >= 0.03f) return false;
   const float proj23 = (c2x * c3x + c2y * c3y + c2z * c3z) / (l3 * l3);
   if (fabsf(proj23) < 0.90f || fabsf(proj23) > 1.10f) return false;
   const float rx = c2x - proj23 * c3x, ry = c2y - proj23 * c3y, rz = c2z - proj23 * c3z;
   if (rx * rx + ry * ry + rz * rz >= 0.04f * 0.04f) return false;
   const float near_d = fabsf(m[14] - m[15]);
   if (near_d < 0.002f || near_d > 20.0f) return false;
   return true;
}

static void UnjitterViewProj(float m[16], float* out_dx = nullptr, float* out_dy = nullptr) {
   const float l3sq = m[3] * m[3] + m[7] * m[7] + m[11] * m[11];
   if (l3sq < 0.5f) {
      if (out_dx) *out_dx = 0.0f; if (out_dy) *out_dy = 0.0f; return;
   }
   const float dx_in = (m[0] * m[3] + m[4] * m[7] + m[8] * m[11]) / l3sq;
   const float dy_in = (m[1] * m[3] + m[5] * m[7] + m[9] * m[11]) / l3sq;
   if (out_dx) *out_dx = dx_in; if (out_dy) *out_dy = dy_in;
   if (fabsf(dx_in) > 1e-7f || fabsf(dy_in) > 1e-7f) {
      for (int r = 0; r < 4; ++r) {
         m[r * 4 + 0] -= dx_in * m[r * 4 + 3];
         m[r * 4 + 1] -= dy_in * m[r * 4 + 3];
      }
   }
}

static bool ViewProjContinuous(const float* a, const float* b) {
   const float c0ax = a[0], c0ay = a[4], c0az = a[8], c1ax = a[1], c1ay = a[5], c1az = a[9];
   const float c3ax = a[3], c3ay = a[7], c3az = a[11], c0bx = b[0], c0by = b[4], c0bz = b[8];
   const float c1bx = b[1], c1by = b[5], c1bz = b[9], c3bx = b[3], c3by = b[7], c3bz = b[11];
   const float l0a = sqrtf(c0ax * c0ax + c0ay * c0ay + c0az * c0az);
   const float l1a = sqrtf(c1ax * c1ax + c1ay * c1ay + c1az * c1az);
   const float l3a = sqrtf(c3ax * c3ax + c3ay * c3ay + c3az * c3az);
   const float l0b = sqrtf(c0bx * c0bx + c0by * c0by + c0bz * c0bz);
   const float l1b = sqrtf(c1bx * c1bx + c1by * c1by + c1bz * c1bz);
   const float l3b = sqrtf(c3bx * c3bx + c3by * c3by + c3bz * c3bz);
   const float near_a = fabsf(a[14] - a[15]), near_b = fabsf(b[14] - b[15]);
   if (fabsf(l0a - l0b) / l0b > 0.02f || fabsf(l1a - l1b) / l1b > 0.02f ||
       fabsf(near_a - near_b) / near_b > 0.05f) return false;
   const float d0 = (c0ax * c0bx + c0ay * c0by + c0az * c0bz) / (l0a * l0b);
   const float d1 = (c1ax * c1bx + c1ay * c1by + c1az * c1bz) / (l1a * l1b);
   const float d3 = (c3ax * c3bx + c3ay * c3by + c3az * c3bz) / (l3a * l3b);
   const float dmin = (d0 < d1) ? ((d0 < d3) ? d0 : d3) : ((d1 < d3) ? d1 : d3);
   return dmin >= 0.50f;
}

static bool SameCameraIntrinsics(const float a[16], const float b[16]) {
   const float c0ax = a[0], c0ay = a[4], c0az = a[8], c1ax = a[1], c1ay = a[5], c1az = a[9];
   const float c0bx = b[0], c0by = b[4], c0bz = b[8], c1bx = b[1], c1by = b[5], c1bz = b[9];
   const float l0a = sqrtf(c0ax * c0ax + c0ay * c0ay + c0az * c0az);
   const float l1a = sqrtf(c1ax * c1ax + c1ay * c1ay + c1az * c1az);
   const float l0b = sqrtf(c0bx * c0bx + c0by * c0by + c0bz * c0bz);
   const float l1b = sqrtf(c1bx * c1bx + c1by * c1by + c1bz * c1bz);
   const float near_a = fabsf(a[14] - a[15]), near_b = fabsf(b[14] - b[15]);
   return fabsf(l0a - l0b) <= 0.015f * l0b &&
          fabsf(l1a - l1b) <= 0.015f * l1b &&
          fabsf(near_a - near_b) <= 0.03f * near_b;
}

static void RecordJitHist(const float m[16]);
static volatile LONG g_jit_ref_adopt_lock = 0;

// Hold an abrupt reference jump for one frame so a mis-adopted block cannot
// immediately become the live reference.
static bool AdoptJitRef(const float* cand, LONG frame) {
   float ucand[16]; memcpy(ucand, cand, sizeof(ucand));
   if (!IsValidViewProj(ucand)) return false;
   float dx_in = 0.0f, dy_in = 0.0f; UnjitterViewProj(ucand, &dx_in, &dy_in);
   if (fabsf(dx_in) > 0.01f || fabsf(dy_in) > 0.01f) return false;
   if (g_taa_cb_len >= kRefWindow + 16) {
      float prev[16]; SnapshotJitRef(prev);
      if (IsValidViewProj(prev)) {
         const float d = RefMaxDelta(ucand, prev);
         const int b = (d <= 0.005f) ? 0 : (d <= 0.02f) ? 1 : (d <= 0.05f) ? 2
                     : (d <= 0.20f) ? 3 : (d <= 0.50f) ? 4 : 5;
         InterlockedIncrement(&g_jit_ref_dhist[b]);
         const float jump_pct = (float)g_jit_ref_jump_x1e4 * 1e-4f;
         if (d > jump_pct && !ViewProjContinuous(ucand, prev)) {
            while (InterlockedCompareExchange(&g_jit_ref_adopt_lock, 1, 0) != 0) YieldProcessor();
            const bool have_pending = (g_jit_ref_pending_valid != 0);
            // A confirmation must arrive on a later frame, not another map of this frame.
            const bool later_frame = (frame != (LONG)g_jit_ref_pending_frame);
            const bool confirmed = have_pending && later_frame &&
               (RefMaxDelta(ucand, g_jit_ref_pending) <= jump_pct || ViewProjContinuous(ucand, g_jit_ref_pending));
            if (!confirmed) {
               if (have_pending && !later_frame && RefMaxDelta(ucand, g_jit_ref_pending) <= 0.005f) {
                  InterlockedExchange(&g_jit_ref_adopt_lock, 0); return false;
               }
               memcpy(g_jit_ref_pending, ucand, 64);
               InterlockedExchange(&g_jit_ref_pending_frame, frame);
               InterlockedExchange(&g_jit_ref_pending_valid, 1);
               MemoryBarrier(); InterlockedExchange(&g_jit_ref_adopt_lock, 0);
               InterlockedIncrement(&g_jit_ref_refused); InterlockedIncrement(&g_shit_rj_f);
               return false;
            }
            InterlockedExchange(&g_jit_ref_pending_valid, 0);
            MemoryBarrier(); InterlockedExchange(&g_jit_ref_adopt_lock, 0);
            InterlockedIncrement(&g_jit_ref_jumps); InterlockedIncrement(&g_shit_jp_f);
         } else if (g_jit_ref_pending_valid != 0) {
            while (InterlockedCompareExchange(&g_jit_ref_adopt_lock, 1, 0) != 0) YieldProcessor();
            InterlockedExchange(&g_jit_ref_pending_valid, 0);
            MemoryBarrier(); InterlockedExchange(&g_jit_ref_adopt_lock, 0);
         }
         if (d > 1e-4f) RecordJitHist(prev);
      }
   }
   InterlockedIncrement(&g_shit_ad_f);
   memcpy(&g_taa_cb[kRefWindow], ucand, 64);
   PublishJitRef(ucand);
   if (g_taa_cb_len < kRefWindow + 16) InterlockedExchange(&g_taa_cb_len, kTaaCbMax);
   return true;
}

// --- Sticky camera delivery state shared with sticky_cb_delivery.h -----------------
// state: 0 = empty slot, 1 = identified and live (g_sticky_n == 0 while staging).
struct StickyCam {
   volatile LONG64 handle; volatile LONG64 offset;
   volatile LONG state, last_frame; LONG transposed;
   float last_ref[16], last_written[16], prev_ref[16]; LONG written_valid;
};
static StickyCam g_sticky[4];
static volatile LONG g_sticky_n = 0, g_sticky_staged = 0, g_sticky_ident_frames = 0;
static volatile LONG g_sticky_identify = 0, g_sticky_deadline = 0, g_deadline_extended = 0;
static volatile LONG g_sticky_attempt_frame = -100000, g_cam_moved_frame = -1000;
static volatile LONG g_cam_readback_forced = 0, g_sticky_motion_mode = 1;
static volatile LONG g_sticky_ref_frame = -1, g_sticky_enable = 2, g_patch_off = 0, g_sticky_samples = 0;
static float g_jit_prev_ref[16] = {}; static volatile LONG g_jit_prev_valid = 0;

static constexpr int kJitHistMax = 512, kBadJitHistMax = 128;
static float g_jit_hist[kJitHistMax][16] = {}, g_bad_vp_hist[kBadJitHistMax][16] = {};
static LONG g_jit_hist_count = 0, g_jit_hist_head = 0, g_bad_vp_hist_count = 0, g_bad_vp_hist_head = 0;
static volatile LONG g_jit_hist_lock = 0;

static void PushJitHist(const float m[16]) {
   while (InterlockedCompareExchange(&g_jit_hist_lock, 1, 0) != 0) YieldProcessor();
   bool dup = false;
   if (g_jit_hist_count > 0) {
      const LONG last = (g_jit_hist_head + kJitHistMax - 1) % kJitHistMax;
      if (RefMaxDelta(m, g_jit_hist[last]) <= 1e-4f) dup = true;
   }
   if (!dup) {
      memcpy(g_jit_hist[g_jit_hist_head], m, 64);
      g_jit_hist_head = (g_jit_hist_head + 1) % kJitHistMax;
      if (g_jit_hist_count < kJitHistMax) ++g_jit_hist_count;
   }
   MemoryBarrier(); InterlockedExchange(&g_jit_hist_lock, 0);
}

static void PushBadVpHist(const float m[16]) {
   while (InterlockedCompareExchange(&g_jit_hist_lock, 1, 0) != 0) YieldProcessor();
   bool dup = false;
   if (g_bad_vp_hist_count > 0) {
      const LONG last = (g_bad_vp_hist_head + kBadJitHistMax - 1) % kBadJitHistMax;
      if (RefMaxDelta(m, g_bad_vp_hist[last]) <= 1e-4f) dup = true;
   }
   if (!dup) {
      memcpy(g_bad_vp_hist[g_bad_vp_hist_head], m, 64);
      g_bad_vp_hist_head = (g_bad_vp_hist_head + 1) % kBadJitHistMax;
      if (g_bad_vp_hist_count < kBadJitHistMax) ++g_bad_vp_hist_count;
   }
   MemoryBarrier(); InterlockedExchange(&g_jit_hist_lock, 0);
}

static void RecordJitHist(const float m[16]) { PushJitHist(m); }

static bool MatchesJitHist(const float can[16], float eps) {
   static thread_local float snap[kJitHistMax][16], bad_snap[kBadJitHistMax][16];
   LONG count = 0, bad_count = 0;
   while (InterlockedCompareExchange(&g_jit_hist_lock, 1, 0) != 0) YieldProcessor();
   count = (g_jit_hist_count <= kJitHistMax) ? g_jit_hist_count : kJitHistMax;
   if (count > 0) memcpy(snap, g_jit_hist, (size_t)count * 64u);
   bad_count = (g_bad_vp_hist_count <= kBadJitHistMax) ? g_bad_vp_hist_count : kBadJitHistMax;
   if (bad_count > 0) memcpy(bad_snap, g_bad_vp_hist, (size_t)bad_count * 64u);
   InterlockedExchange(&g_jit_hist_lock, 0);
   for (LONG k = 0; k < count; ++k) if (RefMaxDelta(can, snap[k]) <= eps) return true;
   for (LONG k = 0; k < bad_count; ++k) if (RefMaxDelta(can, bad_snap[k]) <= eps) return true;
   if (g_jit_prev_valid != 0 && RefMaxDelta(can, g_jit_prev_ref) <= eps) return true;
   return false;
}

static volatile LONG g_sticky_moved_events = 0, g_sticky_writes = 0, g_sticky_regions = 0;
static volatile LONG g_sticky_miss_handle = 0, g_sticky_miss_region = 0, g_sticky_miss_content = 0;
