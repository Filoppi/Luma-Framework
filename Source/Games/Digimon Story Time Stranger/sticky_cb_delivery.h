#pragma once
// Sticky camera delivery: hit-table format (jitsticky=2), ref38 sweep, mode 40/42 RT selection
// and reference-matrix helpers. Included by main.cpp after camera_jitter.h.
// --- Sticky logging helper ---------------------------------------------------------
// Only key state transitions (table commit/rebuild, P42 recovery) reach ReShade.log.
static void StickyLog(const char* fmt, ...) {
   char buffer[256]; va_list args; va_start(args, fmt);
   vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, fmt, args);
   va_end(args);
   reshade::log::message(reshade::log::level::info, buffer);
}
// --- Sticky table format -----------------------------------------------------------
// The scan writes g_shit_scan, the frame boundary sorts it into one of three round-robin
// buffers and swaps g_shit_pub; a reader takes the pointer once per map.
constexpr int   kStickyTableMax = 4096, kStickyTableBuffers = 3, kStickyScanFrames = 4, kStickyHandlesMax = 64;
constexpr LONG  kStickyDeadFrames = 120, kStickyRescanFrames = 3600, kStickyMissPct = 20;
struct StickyHandleInfo { uint64_t handle; uint64_t rt0; uint8_t transposed; uint8_t rt_slot; uint32_t max_off; };
struct StickyHit { uint64_t handle; uint64_t offset; uint64_t rt0; LONG transposed; LONG frame; };
struct StickyTable { volatile LONG n; LONG handle_count; StickyHandleInfo handles[kStickyHandlesMax]; StickyHit e[kStickyTableMax]; };
static volatile LONG g_sticky_ref_lock = 0;           // serializes ref adoption across workers
static volatile LONG g_shit_hdl_rt_wr[4] = {};        // per-frame handle writes by rt_slot
static volatile LONG64 g_shit_hdl_seen = 0;           // per-frame handle liveness bitmask
static volatile LONG64 g_shit_hdl_seen_prev = 0;      // previous frame's liveness bitmask
static volatile LONG g_hdl_max_off[kStickyHandlesMax] = {};
static volatile LONG g_hdl_logged_commit[kStickyHandlesMax] = {};
static volatile LONG g_ref_hdl_frame[kStickyHandlesMax] = {};
static volatile LONG g_ref_hdl_tries[kStickyHandlesMax] = {};
// Dynamic overflow constant-buffer pool handle discovery.
struct OverflowHandleCand { uint64_t handle; uint64_t rt0; uint8_t rt_slot; uint8_t pad[7]; };
static constexpr int kOverflowCandMax = 64;
static OverflowHandleCand g_ovf_cands[kOverflowCandMax] = {};
static volatile LONG g_ovf_cand_count = 0, g_ovf_cand_lock = 0, g_ovf_append_lock = 0;
static volatile LONG g_ovf_watch_until = 0, g_ovf_last_trigger = -1000, g_ovf_base_handle_count = 0;
static volatile LONG64 g_ovf_probed_mask = 0;
static StickyTable g_shit_scan;                       // scan window only
static volatile LONG g_shit_scan_lock = 0;
static StickyTable g_shit_buf[kStickyTableBuffers];   // published tables
static int g_shit_buf_next = 0;                       // frame boundary only
static PVOID volatile g_shit_pub = nullptr;           // published table, null while scanning
static volatile LONG g_shit_pub_frame = 0, g_shit_scanning = 0, g_shit_scan_fail = 0;
static volatile LONG g_shit_scan_cooldown = 0, g_shit_last_cov_frame = 0, g_shit_sweep_wr = 0;
static volatile LONG64 g_shit_covered = 0, g_shit_miss = 0, g_shit_already = 0, g_shit_writes = 0;
static volatile LONG g_frame_geom_jit_writes[16] = {};
static LONG g_shit_win_cov = 0, g_shit_win_miss = 0;
static volatile LONG g_shit_stale = 0, g_shit_handle_gone = 0, g_shit_ref_unconfirmed = 0, g_shit_miss_tick = 0;
#define kShitSeenWords ((kStickyTableMax + 31) / 32)
static volatile LONG g_shit_seen[kShitSeenWords], g_shit_seen_prev[kShitSeenWords];
static uint64_t g_shit_rt[3] = {};
static LONG     g_shit_rt_cnt[3] = {};
static volatile LONG g_group_all = 1;                 // all-or-nothing per handle
static volatile LONG g_shit_group_drop_handles = 0, g_ident_probe_n = 0, g_ident_probe_blocks = 0;
static volatile LONG g_ident_probe_p42drop = 0, g_ident_peak_binds = 0;
static volatile LONG64 g_shit_group_drop_entries = 0, g_ident_probe_p42drop_rt = 0;
static volatile LONG g_ref_match_x1e6 = 1000;
static volatile LONG g_shit_frame_cov = 0, g_shit_frame_miss = 0, g_shit_frame_wr = 0;
static volatile LONG g_shit_wrote[kShitSeenWords];
static volatile LONG g_shit_wd[4] = {}, g_shit_band = 0, g_shit_dw[2] = {}, g_shit_dref[6] = {};
static volatile LONG g_shit_ref_from_shift = 0, g_shit_miss_near_f = 0, g_shit_latch_cov = -1;
static volatile LONG g_rt_mask = 0;
// --- Identification probe ----------------------------------------------------------
static float g_ident_best[5] = {1e9f, 1e9f, 1e9f, 1e9f, 1e9f};
static void IdentProbeReset(void) {
   for (int i = 0; i < 5; ++i) g_ident_best[i] = 1e9f;
   InterlockedExchange(&g_ident_probe_n, 0); InterlockedExchange(&g_ident_probe_blocks, 0);
   InterlockedExchange(&g_ident_probe_p42drop, 0); InterlockedExchange64(&g_ident_probe_p42drop_rt, 0);
   InterlockedExchange(&g_ident_peak_binds, 0);
}
static void IdentProbeScore(float good) {
   if (good >= g_ident_best[4]) return;
   const LONG n = g_ident_probe_n;
   LONG pos = (n < 5) ? n : 4;
   while (pos > 0 && g_ident_best[pos - 1] > good) { g_ident_best[pos] = g_ident_best[pos - 1]; --pos; }
   g_ident_best[pos] = good;
   if (n < 5) InterlockedIncrement(&g_ident_probe_n);
}
static float ScoreAgainstRefWindow(const float* block, const float* ref, bool transposed) {
   float worst = 0.0f;
   for (int i = 0; i < 16; ++i) {
      const float r = transposed ? ref[(i % 4) * 4 + (i / 4)] : ref[i];
      const float scale = (fabsf(r) > 1.0f) ? fabsf(r) : 1.0f;
      const float d = fabsf(block[i] - r) / scale;
      if (d > worst) worst = d;
   }
   return worst;
}
// --- Mode 42 pass selection and signed shift helpers -------------------------------
static bool g_ref_swap_axes = false, g_ref_column_shift = true, g_ref_only_rt = true;
static int g_p42_idx = -1, g_p42_want_idx = -1, g_p42_sel_n = 0, g_p42_big_n = 0;
static bool g_p42_pair_big = true, g_p42_all = false;
static bool g_patch_every_map = true;
static uint64_t g_p42_rt = 0, g_p42_sel[8] = {}, g_p42_big[8] = {}; // big = "heavy" passes
static volatile LONG g_p42_rescan_reset = 0;
static bool P42Selected(uint64_t rt) {
   if (g_p42_pair_big) {
      for (int i = 0; i < g_p42_big_n; ++i) if (g_p42_big[i] == rt) return true;
      return false;
   }
   for (int i = 0; i < g_p42_sel_n; ++i) if (g_p42_sel[i] == rt) return true;
   return false;
}
static bool P42HasSelection(void) {
   return g_p42_pair_big ? (g_p42_big_n > 0) : (g_p42_sel_n > 0);
}
static float g_ref_sign[2] = { 1.0f, 1.0f };
static void ApplyRefSign(float* dx, float* dy) {
   *dx *= g_ref_sign[0]; *dy *= g_ref_sign[1];
}
// Writes the shifted copy of canonical ref (v*M: col 0 = X, col 1 = Y, col 2 = Z, col 3 = W)
// into out, in the orientation the pool stores it.
static void BuildShiftedRef(const float* ref, float* out, bool transposed, float dx, float dy) {
   ApplyRefSign(&dx, &dy);
   if (g_ref_swap_axes) { const float t = dx; dx = dy; dy = t; }
   // Built from canonical ref so a changing jitter never accumulates on the pool bytes.
   float shifted[16];
   memcpy(shifted, ref, 64);
   if (g_ref_column_shift) {
      // v*M: clip x is column 0, w is column 3.
      for (int r = 0; r < 4; ++r) {
         shifted[r * 4 + 0] += dx * ref[r * 4 + 3];
         shifted[r * 4 + 1] += dy * ref[r * 4 + 3];
      }
   } else {
      for (int col = 0; col < 4; ++col) {
         shifted[0 * 4 + col] += dx * ref[12 + col];
         shifted[4 + col] += dy * ref[12 + col];
      }
   }
   for (int r = 0; r < 4; ++r)
      for (int col = 0; col < 4; ++col)
         out[r * 4 + col] = transposed ? shifted[col * 4 + r] : shifted[r * 4 + col];
}
static void PatchRefBlock(const float* ref, float* m, bool transposed, float dx, float dy) {
   float out[16];
   BuildShiftedRef(ref, out, transposed, dx, dy);
   memcpy(m, out, 64);
}
// --- Sticky camera identification (jitsticky=1) ------------------------------------
static void StickyRecord(uint64_t handle, uint64_t offset, const float* pristine,
   const float* written, int transposed) {
   if (g_sticky_n != 0) return;
   LONG staged = g_sticky_staged;
   if (staged >= 4) return;
   for (LONG i = 0; i < staged; ++i)
      if (g_sticky[i].handle == (LONG64)handle && g_sticky[i].offset == (LONG64)offset) return;
   StickyCam& s = g_sticky[staged];
   memset(&s, 0, sizeof(s));
   s.handle = (LONG64)handle; s.offset = (LONG64)offset; s.state = 0;
   s.transposed = transposed; s.last_frame = -1;
   memcpy(s.last_ref, pristine, 64); memcpy(s.last_written, written, 64);
   s.written_valid = 1;
   InterlockedExchange(&g_sticky_staged, staged + 1);
}
static bool StickyLooksLikeRef(const float* m, const float* ref) {
   for (int i = 0; i < 16; ++i) {
      const float scale = (fabsf(ref[i]) > 1.0f) ? fabsf(ref[i]) : 1.0f;
      if (fabsf(m[i] - ref[i]) > 0.02f * scale) return false;
   }
   return true;
}
// Steady state: one block, one shift, straight off the bytes the engine just uploaded.
static void StickyRefreshReference(uint8_t* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, LONG frame) {
   const LONG n = g_sticky_n;
   if (n <= 0 || base == nullptr || region_size == 0) return;
   if (g_sticky_ref_frame == frame) return;
   InterlockedIncrement(&g_sticky_regions);
   for (LONG i = 0; i < n && i < 4; ++i) {
      StickyCam& s = g_sticky[i];
      if (s.state != 1) continue;
      const uint64_t off = (uint64_t)s.offset;
      if (off < region_offset || off + 64ull > region_offset + region_size) {
         InterlockedIncrement(&g_sticky_miss_region); continue;
      }
      const float* m = (const float*)(base + (off - region_offset));
      if (s.handle != (LONG64)handle) {
         // Unknown pool: only take it over when the content proves it is the same matrix.
         InterlockedIncrement(&g_sticky_miss_handle);
         if (!StickyLooksLikeRef(m, s.last_ref)) { InterlockedIncrement(&g_sticky_miss_content); continue; }
         InterlockedExchange64(&s.handle, (LONG64)handle);
      }
      float canonical[16];
      for (int r = 0; r < 4; ++r)
         for (int c = 0; c < 4; ++c)
            canonical[r * 4 + c] = s.transposed ? m[c * 4 + r] : m[r * 4 + c];
      memcpy(&g_taa_cb[kRefWindow], canonical, 64);
      PublishJitRef(canonical);   // readers take the seqlock copy, never this array
      if (g_taa_cb_len < kRefWindow + 16) InterlockedExchange(&g_taa_cb_len, kTaaCbMax);
      memcpy(s.last_ref, m, 64);
      InterlockedExchange(&s.last_frame, frame);
      InterlockedExchange(&g_sticky_ref_frame, frame);
      InterlockedIncrement(&g_sticky_writes);
      return;
   }
}
// A block that already carries the shift must not be shifted again.
static bool RefAlreadyShifted(const float* ref, const float* m, bool transposed, float dx, float dy) {
   ApplyRefSign(&dx, &dy);
   if (g_ref_swap_axes) { const float t = dx; dx = dy; dy = t; }
   float out[16];
   memcpy(out, ref, 64);
   if (g_ref_column_shift) {
      for (int r = 0; r < 4; ++r) {
         out[r * 4 + 0] += dx * ref[r * 4 + 3];
         out[r * 4 + 1] += dy * ref[r * 4 + 3];
      }
   } else {
      for (int col = 0; col < 4; ++col) {
         out[0 * 4 + col] += dx * ref[12 + col];
         out[4 + col] += dy * ref[12 + col];
      }
   }
   for (int r = 0; r < 4; ++r)
      for (int col = 0; col < 4; ++col) {
         const float want = transposed ? out[col * 4 + r] : out[r * 4 + col];
         const float have = m[r * 4 + col];
         const float scale = (fabsf(want) > 1.0f) ? fabsf(want) : 1.0f;
         if (fabsf(have - want) > 1e-5f * scale) return false;
      }
   return true;
}
// --- Mode 38 sweep -----------------------------------------------------------------
static LONG g_ref38_blocks = 0, g_ref38_direct = 0, g_ref38_flipped = 0, g_ref38_hits = 0, g_ref38_written = 0;
static constexpr LONG kMaxScanBlkIdentify = 524288, kMaxScanBlkSteady = 262144;
static constexpr double kMaxScanMsIdentify = 8.0, kMaxScanMsSteady = 1.5;
static volatile LONG g_scan_budget_frame = -1, g_scan_blk_frame = 0, g_scan_roll_lock = 0, g_scan_trunc_frame = -1;
static LARGE_INTEGER s_scan_freq = {};
static volatile LONG g_scan_budget_stop = 0, g_scan_budget_hits = 0, g_scan_fastskip_drops = 0, g_scan_bind_cursor = 0;
// Diagonal elements are fixed by transpose and are a free necessary condition for the gate.
static bool ScanPrefilterRejects(const float* m, const float* ref) {
   for (int i = 0; i < 16; i += 5) {
      const float v = m[i];
      if (v != v || fabsf(v) > 1e12f) return true;
      const float r = ref[i];
      const float scale = (fabsf(r) > 1.0f) ? fabsf(r) : 1.0f;
      if (fabsf(v - r) / scale > 0.02f) return true;
   }
   return false;
}
// Mode 40 hit table; mode 38 feeds it for instant p42 promotion. Lock serializes workers.
static StickyTable* StickyTableLive(void);
static void StickyTableAdd(uint64_t handle, uint64_t offset, uint64_t rt0, int transposed, LONG frame);
static bool IsAffineCameraV2(const float* m, bool* transposed_out)
{
   for (int transpose = 0; transpose < 2; ++transpose)
   {
      float v[4][3];
      for (int r = 0; r < 4; ++r)
         for (int c = 0; c < 3; ++c)
            v[r][c] = transpose ? m[c * 4 + r] : m[r * 4 + c];

      float len[4];
      for (int r = 0; r < 4; ++r)
         len[r] = sqrtf(v[r][0] * v[r][0] + v[r][1] * v[r][1] + v[r][2] * v[r][2]);

      for (int t = 0; t < 4; ++t)
      {
         if (len[t] < 0.05f || len[t] > 1e6f)
            continue;                     // the translation row/column must be somewhere else
         int axis[3];
         int n = 0;
         bool unit = true;
         for (int r = 0; r < 4; ++r)
         {
            if (r == t)
               continue;
            if (len[r] < 0.7f || len[r] > 1.4f)
            {
               unit = false;
               break;
            }
            axis[n++] = r;
         }
         if (!unit)
            continue;
         bool ortho = true;
         for (int a = 0; a < 3 && ortho; ++a)
            for (int b = a + 1; b < 3 && ortho; ++b)
            {
               const float dot = (v[axis[a]][0] * v[axis[b]][0] + v[axis[a]][1] * v[axis[b]][1] +
                  v[axis[a]][2] * v[axis[b]][2]) / (len[axis[a]] * len[axis[b]]);
               if (fabsf(dot) > 0.02f)
                  ortho = false;
            }
         if (!ortho)
            continue;
         if (transposed_out != nullptr)
            *transposed_out = (transpose != 0);
         return true;
      }
   }
   return false;
}

static volatile LONG g_p40_rt_lock = 0;
static uint64_t g_p40_hit_rt[8] = {};
static LONG g_p40_hit_rt_cnt[8] = {}, g_p40_warm_frames = 0;
static int g_p40_hit_rt_n = 0;
static uint8_t g_p40_hit_rt_dsv[8] = {};
static int PatchSceneCbRef38Window(void* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, float dx, float dy) {
   if (g_patch_off != 0) return 0;
   if (JitterForcedOff()) return 0;
   if (dx == 0.0f && dy == 0.0f) return 0;
   if (g_taa_cb_len < kRefWindow + 16) return 0;
   // Per-frame CPU budget, measured from this thread's actual time inside the sweep.
   const LONG scan_frame = g_pass_frame_id;
   const bool scan_ident = (g_sticky_identify != 0);
   const LONG max_blk = scan_ident ? kMaxScanBlkIdentify : kMaxScanBlkSteady;
   const double max_ms = scan_ident ? kMaxScanMsIdentify : kMaxScanMsSteady;
   if (s_scan_freq.QuadPart == 0) {
      LARGE_INTEGER freq = {};
      QueryPerformanceFrequency(&freq);
      InterlockedExchange64(&s_scan_freq.QuadPart, freq.QuadPart);
   }
   LARGE_INTEGER scan_t0 = {};
   QueryPerformanceCounter(&scan_t0);
   if (InterlockedCompareExchange(&g_scan_budget_frame, 0, 0) != scan_frame) {
      while (InterlockedCompareExchange(&g_scan_roll_lock, 1, 0) != 0) YieldProcessor();
      if (g_scan_budget_frame != scan_frame) {
         InterlockedExchange(&g_scan_blk_frame, 0);
         InterlockedExchange(&g_scan_budget_stop, 0);
         MemoryBarrier();
         InterlockedExchange(&g_scan_budget_frame, scan_frame);
      }
      InterlockedExchange(&g_scan_roll_lock, 0);
   }
   static thread_local LONG s_tl_scan_frame = -1;
   static thread_local LONGLONG s_tl_scan_qpc = 0;
   if (s_tl_scan_frame != scan_frame) { s_tl_scan_frame = scan_frame; s_tl_scan_qpc = 0; }
   if (g_scan_budget_stop != 0) return 0;
   if (s_scan_freq.QuadPart > 0) {
      const double pre_ms = (double)s_tl_scan_qpc * 1000.0 / (double)s_scan_freq.QuadPart;
      if (pre_ms >= max_ms) {
         InterlockedExchange(&g_scan_budget_stop, 1);
         InterlockedExchange(&g_scan_trunc_frame, scan_frame);
         if (InterlockedIncrement(&g_scan_budget_hits) == 1)
            StickyLog("SR: scan budget hit (%ld blocks, %.2f ms), sweep deferred",
               (long)g_scan_blk_frame, pre_ms);
         return 0;
      }
   }
   struct ScanCpuGuard {
      LONGLONG t0; LONGLONG& accum;
      ~ScanCpuGuard() {
         LARGE_INTEGER end = {}; QueryPerformanceCounter(&end);
         const LONGLONG dt = end.QuadPart - t0;
         if (dt > 0) accum += dt;
      }
   } scan_cpu_guard{ scan_t0.QuadPart, s_tl_scan_qpc };
   // Prefilter only while no live table delivers a shift; rescans over a live table only learn.
   const bool scan_fastskip = !(g_sticky_identify != 0 && StickyTableLive() != nullptr);
   const bool sweep_store = !(g_sticky_identify != 0 && g_sticky_enable == 2 && StickyTableLive() != nullptr);
   float ref[16];
   SnapshotJitRef(ref);
   uint8_t* bytes = (uint8_t*)base;
   int written = 0;
   uint32_t raw_iter = 0;
   LONG local_fastskip = 0, local_blk = 0, local_ref38_blocks = 0, local_probe_blocks = 0;
   const int n_binds = g_scene_bind_count;
   const int start_i = (n_binds > 0) ? (int)((uint32_t)InterlockedCompareExchange(&g_scan_bind_cursor, 0, 0) % (uint32_t)n_binds) : 0;
   int next_step = 0;
   for (int step = 0; step < n_binds; ++step) {
      next_step = step;
      if (g_scan_budget_stop != 0) break;
      const int i = (start_i + step) % n_binds;
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle) continue;
      const uint64_t off = (uint64_t)bind.first * 16ull;
      uint32_t count = (bind.num > 0) ? bind.num : 1u;
      if (count > 16u) count = 16u;
      const uint64_t end = off + (uint64_t)count * 16ull;
      if (off < region_offset || end > region_offset + region_size) continue;
      if (g_ref_only_rt && P42HasSelection() && !P42Selected(bind.rt0) &&
          (g_sticky_identify == 0 || g_shit_scan.n > 0 || g_ident_probe_p42drop >= 128))
         continue;
      for (uint32_t k = 0; k < count; ++k) {
         if (g_scan_budget_stop != 0) break;
         if (((++raw_iter) & 0x7FFu) == 0u && s_scan_freq.QuadPart > 0) {
            LARGE_INTEGER scan_now = {}; QueryPerformanceCounter(&scan_now);
            const LONGLONG dt = scan_now.QuadPart - scan_t0.QuadPart;
            const LONGLONG total_qpc = s_tl_scan_qpc + ((dt > 0) ? dt : 0);
            const double elapsed_ms = (double)total_qpc * 1000.0 / (double)s_scan_freq.QuadPart;
            if (elapsed_ms >= max_ms) {
               InterlockedExchange(&g_scan_budget_stop, 1);
               InterlockedExchange(&g_scan_trunc_frame, scan_frame);
               if (InterlockedIncrement(&g_scan_budget_hits) == 1)
                  StickyLog("SR: scan budget hit (%ld blocks, %.2f ms), sweep deferred",
                     (long)g_scan_blk_frame, elapsed_ms);
               break;
            }
         }
         float* m = (float*)(bytes + (off - region_offset) + (uint64_t)k * 16ull);
         if (scan_fastskip && ScanPrefilterRejects(m, ref)) { ++local_fastskip; continue; }
         ++local_blk;
         if ((local_blk & 0xFF) == 0) {
            InterlockedExchangeAdd(&g_scan_blk_frame, local_blk);
            const LONG total_blk = InterlockedCompareExchange(&g_scan_blk_frame, 0, 0);
            local_blk = 0;
            double elapsed_ms = 0.0;
            if (s_scan_freq.QuadPart > 0) {
               LARGE_INTEGER scan_now = {}; QueryPerformanceCounter(&scan_now);
               const LONGLONG dt = scan_now.QuadPart - scan_t0.QuadPart;
               const LONGLONG total_qpc = s_tl_scan_qpc + ((dt > 0) ? dt : 0);
               elapsed_ms = (double)total_qpc * 1000.0 / (double)s_scan_freq.QuadPart;
            }
            if (elapsed_ms >= max_ms || total_blk >= max_blk) {
               InterlockedExchange(&g_scan_budget_stop, 1);
               InterlockedExchange(&g_scan_trunc_frame, scan_frame);
               if (InterlockedIncrement(&g_scan_budget_hits) == 1)
                  StickyLog("SR: scan budget hit (%ld blocks, %.2f ms), sweep deferred",
                     (long)total_blk, elapsed_ms);
               break;
            }
         }
         const float direct = ScoreAgainstRefWindow(m, ref, false);
         const float flipped = ScoreAgainstRefWindow(m, ref, true);
         ++local_ref38_blocks;
         // Trust the orientation only when the other one is 100x worse.
         const bool is_flipped = (flipped < direct);
         const float good = is_flipped ? flipped : direct;
         const float bad = is_flipped ? direct : flipped;
         const bool gate_ok = !(good > 0.002f || bad < 0.02f || bad < good * 100.0f);
         if (g_sticky_identify != 0) { ++local_probe_blocks; IdentProbeScore(good); }
         if (g_ref_only_rt && !P42Selected(bind.rt0)) {
            if (gate_ok) {
               InterlockedIncrement(&g_ident_probe_p42drop);
               if (bind.rt0 != 0 && g_ident_probe_p42drop_rt == 0)
                  InterlockedCompareExchange64(&g_ident_probe_p42drop_rt, (LONG64)bind.rt0, 0);
               // Feed the mode 40 hit table so p42 can promote on the first 3D frame.
               if (g_p42_big_n == 0 && (bind.p40_frame != scan_frame || bind.p40_vp == 0)) {
                  bind.p40_frame = scan_frame;
                  bind.p40_vp = 1;
                  while (InterlockedCompareExchange(&g_p40_rt_lock, 1, 0) != 0) YieldProcessor();
                  bool known = false;
                  for (int r = 0; r < g_p40_hit_rt_n; ++r)
                     if (g_p40_hit_rt[r] == bind.rt0) {
                        ++g_p40_hit_rt_cnt[r];
                        if (bind.has_dsv != 0) g_p40_hit_rt_dsv[r] = 1;
                        known = true; break;
                     }
                  if (!known && g_p40_hit_rt_n < 8) {
                     g_p40_hit_rt[g_p40_hit_rt_n] = bind.rt0;
                     g_p40_hit_rt_cnt[g_p40_hit_rt_n] = 1;
                     g_p40_hit_rt_dsv[g_p40_hit_rt_n] = bind.has_dsv;
                     ++g_p40_hit_rt_n;
                  }
                  MemoryBarrier();
                  InterlockedExchange(&g_p40_rt_lock, 0);
               }
            }
            continue;
         }
         if (!gate_ok) {
            // A scan over a live table sees ref+shift blocks; record them by orientation.
            if (g_sticky_identify != 0 && g_sticky_enable == 2 && (dx != 0.0f || dy != 0.0f)) {
               int orient = is_flipped ? 1 : 0;
               bool already = RefAlreadyShifted(ref, m, is_flipped, dx, dy);
               if (!already) { already = RefAlreadyShifted(ref, m, !is_flipped, dx, dy); orient = orient ? 0 : 1; }
               if (already) {
                  StickyTableAdd(handle, off + (uint64_t)k * 16ull, bind.rt0, orient, g_pass_frame_id);
                  InterlockedIncrement(&g_ref38_hits);
                  break;
               }
            }
            continue;
         }
         InterlockedIncrement(is_flipped ? &g_ref38_flipped : &g_ref38_direct);
         InterlockedIncrement(&g_ref38_hits);
         if (RefAlreadyShifted(ref, m, is_flipped, dx, dy)) {
            if (g_sticky_identify != 0 && g_sticky_enable == 2)
               StickyTableAdd(handle, off + (uint64_t)k * 16ull, bind.rt0, (int)is_flipped, g_pass_frame_id);
            break;
         }
         float pristine[16];
         memcpy(pristine, m, 64);
         if (sweep_store) PatchRefBlock(ref, m, is_flipped, dx, dy);
         if (g_sticky_identify != 0) {
            if (g_sticky_enable == 2)
               StickyTableAdd(handle, off + (uint64_t)k * 16ull, bind.rt0, (int)is_flipped, g_pass_frame_id);
            else if (g_sticky_n == 0)
               StickyRecord(handle, off + (uint64_t)k * 16ull, pristine, m, (int)is_flipped);
         }
         memcpy(bind.value, m, 64);
         bind.state = 1;
         if (sweep_store) {
            ++written; ++g_ref38_written;
            InterlockedIncrement(&g_shit_sweep_wr);
            InterlockedIncrement(&g_frame_geom_jit_writes[(uint32_t)scan_frame & 15u]);
         }
         break;
      }
   }
   if (g_scan_budget_stop != 0 && n_binds > 0)
      InterlockedExchange(&g_scan_bind_cursor, (LONG)((start_i + next_step) % n_binds));
   if (local_fastskip != 0) InterlockedExchangeAdd(&g_scan_fastskip_drops, local_fastskip);
   if (local_blk != 0) InterlockedExchangeAdd(&g_scan_blk_frame, local_blk);
   if (local_ref38_blocks != 0) InterlockedExchangeAdd(&g_ref38_blocks, local_ref38_blocks);
   if (local_probe_blocks != 0) InterlockedExchangeAdd(&g_ident_probe_blocks, local_probe_blocks);
   return written;
}
// --- Mode 40 probe -----------------------------------------------------------------
static LONG g_p40_binds = 0, g_p40_view = 0, g_p40_vp = 0;
static LONG g_p40_slot_binds[kSlotProbeMax] = {};
static LONG g_p40_slot_view[kSlotProbeMax] = {};
static LONG g_p40_slot_vp[kSlotProbeMax] = {};
static float ScoreAgainstRef16(const float* block, const float* ref, bool transposed) {
   float worst = 0.0f;
   for (int i = 0; i < 16; ++i) {
      const float r = transposed ? ref[(i % 4) * 4 + (i / 4)] : ref[i];
      const float scale = (fabsf(r) > 1.0f) ? fabsf(r) : 1.0f;
      const float d = fabsf(block[i] - r) / scale;
      if (d > worst) worst = d;
   }
   return worst;
}
static void ProbeSceneCbRef40Window(void* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle) {
   if (g_taa_cam_valid == 0 || g_taa_cb_len < kRefWindow + 16) return;
   uint8_t* bytes = (uint8_t*)base;
   for (int i = 0; i < g_scene_bind_count; ++i) {
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle) continue;
      const uint64_t off = (uint64_t)bind.first * 16ull;
      uint32_t count = (bind.num > 0) ? bind.num : 1u;
      if (count > 16u) count = 16u;
      const uint64_t end = off + (uint64_t)count * 16ull;
      if (off < region_offset || end > region_offset + region_size) continue;
      if (bind.p40_frame == g_pass_frame_id) continue;
      bind.p40_frame = g_pass_frame_id;
      bind.p40_view = 0; bind.p40_vp = 0;
      for (uint32_t k = 0; k < count && bind.p40_vp == 0; ++k) {
         const float* m = (const float*)(bytes + (off - region_offset) + (uint64_t)k * 16ull);
         if (ScoreAgainstRef16(m, g_taa_cb + kRefWindow, false) <= 0.004f ||
            ScoreAgainstRef16(m, g_taa_cb + kRefWindow, true) <= 0.004f)
            bind.p40_vp = 1;
         if (ScoreAgainstRef16(m, g_taa_cam, false) <= 0.004f ||
            ScoreAgainstRef16(m, g_taa_cam, true) <= 0.004f)
            bind.p40_view = 1;
      }
      const int slot = (bind.slot >= 0 && bind.slot < kSlotProbeMax) ? bind.slot : 0;
      ++g_p40_binds; ++g_p40_slot_binds[slot];
      if (bind.p40_view != 0) { ++g_p40_view; ++g_p40_slot_view[slot]; }
      if (bind.p40_vp != 0) {
         ++g_p40_vp; ++g_p40_slot_vp[slot];
         while (InterlockedCompareExchange(&g_p40_rt_lock, 1, 0) != 0) YieldProcessor();
         bool known = false;
         for (int r = 0; r < g_p40_hit_rt_n; ++r)
            if (g_p40_hit_rt[r] == bind.rt0) {
               ++g_p40_hit_rt_cnt[r];
               if (bind.has_dsv != 0) g_p40_hit_rt_dsv[r] = 1;
               known = true;
            }
         if (!known && g_p40_hit_rt_n < 8) {
            g_p40_hit_rt[g_p40_hit_rt_n] = bind.rt0;
            g_p40_hit_rt_cnt[g_p40_hit_rt_n] = 1;
            g_p40_hit_rt_dsv[g_p40_hit_rt_n] = bind.has_dsv;
            ++g_p40_hit_rt_n;
         }
         MemoryBarrier();
         InterlockedExchange(&g_p40_rt_lock, 0);
      }
   }
}
// Resets p42/p40 RT selection so the next frame re-promotes the real scene RT.
static void ResetP42Selection() {
   while (InterlockedCompareExchange(&g_p40_rt_lock, 1, 0) != 0) YieldProcessor();
   g_p42_big_n = 0;
   g_p42_sel_n = 0;
   g_p40_hit_rt_n = 0;
   for (int r = 0; r < 8; ++r) {
      g_p40_hit_rt[r] = 0;
      g_p40_hit_rt_cnt[r] = 0;
      g_p40_hit_rt_dsv[r] = 0;
   }
   g_p40_warm_frames = 0;
   MemoryBarrier();
   InterlockedExchange(&g_p40_rt_lock, 0);
}
// ---------------------------------------------------------------------------
// Hit-table scan, commit, reference refresh, and overflow discovery.
// ---------------------------------------------------------------------------
static StickyTable* StickyTableLive(void)
{
   return (StickyTable*)InterlockedCompareExchangePointer((PVOID volatile*)&g_shit_pub, nullptr, nullptr);
}

// Called from the ref38 writer for every block it hits while the scan window is open.
// Deduplicates in-place on (handle, offset) under a spinlock so repeated alias binds and
// multi-frame scans stay within kStickyTableMax.
static void StickyTableAdd(uint64_t handle, uint64_t offset, uint64_t rt0, int transposed, LONG frame)
{
   while (InterlockedCompareExchange(&g_shit_scan_lock, 1, 0) != 0)
      YieldProcessor();
   LONG n = g_shit_scan.n;
   if (n > kStickyTableMax)
      n = kStickyTableMax;
   for (LONG k = 0; k < n; ++k)
   {
      if (g_shit_scan.e[k].handle == handle && g_shit_scan.e[k].offset == offset)
      {
         g_shit_scan.e[k].rt0 = rt0;
         g_shit_scan.e[k].transposed = transposed;
         if (frame > g_shit_scan.e[k].frame)
            g_shit_scan.e[k].frame = frame;
         MemoryBarrier();
         InterlockedExchange(&g_shit_scan_lock, 0);
         return;
      }
   }
   if (n < kStickyTableMax)
   {
      g_shit_scan.e[n].handle = handle;
      g_shit_scan.e[n].offset = offset;
      g_shit_scan.e[n].rt0 = rt0;
      g_shit_scan.e[n].transposed = transposed;
      g_shit_scan.e[n].frame = frame;
      InterlockedExchange(&g_shit_scan.n, n + 1);
   }
   MemoryBarrier();
   InterlockedExchange(&g_shit_scan_lock, 0);
}

// First entry whose handle is >= the requested handle; the table is sorted by (handle, offset),
// so each map's blocks form one contiguous run starting here.
static int StickyLowerBound(const StickyTable* t, LONG n, uint64_t handle)
{
   int lo = 0;
   int hi = (int)n;
   while (lo < hi)
   {
      const int mid = (lo + hi) / 2;
      if (t->e[mid].handle < handle)
         lo = mid + 1;
      else
         hi = mid;
   }
   return lo;
}

// Maximum relative deviation between canonical ref and pool matrix in the stored orientation.
// The delivery gate compares this against kRefMatchEps (1e-3) in either orientation.
static float StickyCanonDelta(const float* ref, const float* m, bool transposed)
{
   float worst = 0.0f;
   for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c)
      {
         const float have = transposed ? m[c * 4 + r] : m[r * 4 + c];
         const float want = ref[r * 4 + c];
         const float scale = (fabsf(want) > 1.0f) ? fabsf(want) : 1.0f;
         const float d = fabsf(have - want) / scale;
         if (d > worst)
            worst = d;
      }
   return worst;
}

// Loose all-or-nothing pre-gate; the delivery decision uses StickyCanonDelta against kRefMatchEps.
static bool StickyCanonLooksLikeRef(const float* ref, const float* m, bool transposed)
{
   return StickyCanonDelta(ref, m, transposed) <= 0.02f;
}

// Sorts the scan, drops duplicates, and publishes into the next round-robin buffer.
static LONG StickyTableCommit(LONG frame)
{
   while (InterlockedCompareExchange(&g_shit_scan_lock, 1, 0) != 0)
      YieldProcessor();
   struct ScanLockGuard
   {
      ~ScanLockGuard()
      {
         MemoryBarrier();
         InterlockedExchange(&g_shit_scan_lock, 0);
      }
   } scan_lock_guard;
   LONG n = g_shit_scan.n;
   if (n > kStickyTableMax)
      n = kStickyTableMax;
   if (n <= 0)
      return 0;
   StickyHit* e = g_shit_scan.e;
   // Keep each handle's newest even and odd scan frames so both double-buffered CB pool
   // parities remain covered without mixing stale scans from other frames.
   struct HandleParity
   {
      uint64_t handle;
      LONG newest_even;
      LONG newest_odd;
      bool has_even;
      bool has_odd;
   };
   HandleParity hp[kStickyHandlesMax] = {};
   int hp_n = 0;
   bool hp_overflow = false;
   LONG newest_even = 0;
   LONG newest_odd = 0;
   bool have_even = false;
   bool have_odd = false;
   for (LONG i = 0; i < n; ++i)
   {
      const uint64_t h = e[i].handle;
      HandleParity* slot = nullptr;
      for (int j = 0; j < hp_n; ++j)
         if (hp[j].handle == h)
         {
            slot = &hp[j];
            break;
         }
      if (slot == nullptr)
      {
         if (hp_n < kStickyHandlesMax)
         {
            slot = &hp[hp_n++];
            slot->handle = h;
         }
         else
            hp_overflow = true;
      }
      if (slot != nullptr)
      {
         if ((e[i].frame & 1) == 0)
         {
            if (!slot->has_even || e[i].frame > slot->newest_even)
            {
               slot->newest_even = e[i].frame;
               slot->has_even = true;
            }
         }
         else
         {
            if (!slot->has_odd || e[i].frame > slot->newest_odd)
            {
               slot->newest_odd = e[i].frame;
               slot->has_odd = true;
            }
         }
      }
      if ((e[i].frame & 1) == 0)
      {
         if (!have_even || e[i].frame > newest_even)
         {
            newest_even = e[i].frame;
            have_even = true;
         }
      }
      else
      {
         if (!have_odd || e[i].frame > newest_odd)
         {
            newest_odd = e[i].frame;
            have_odd = true;
         }
      }
   }
   LONG keep = 0;
   for (LONG i = 0; i < n; ++i)
   {
      bool keep_entry = false;
      if (hp_overflow)
      {
         keep_entry = (have_even && e[i].frame == newest_even) ||
            (have_odd && e[i].frame == newest_odd);
      }
      else
      {
         const HandleParity* slot = nullptr;
         for (int j = 0; j < hp_n; ++j)
            if (hp[j].handle == e[i].handle)
            {
               slot = &hp[j];
               break;
            }
         if (slot != nullptr)
            keep_entry = (slot->has_even && e[i].frame == slot->newest_even) ||
               (slot->has_odd && e[i].frame == slot->newest_odd);
      }
      if (keep_entry)
         e[keep++] = e[i];
   }
   n = keep;
   if (n <= 0)
      return 0;
   // Merge the outgoing table so coverage stays monotone across rebuilds; entries whose bytes no
   // longer hold the reference fail the delivery identity test and cost one comparison.
   {
      StickyTable* prev = StickyTableLive();
      if (prev != nullptr && prev->n > 0)
      {
         const LONG room = kStickyTableMax - n;
         LONG take = prev->n;
         if (take > room)
            take = room;
         for (LONG i = 0; i < take; ++i)
            e[n + i] = prev->e[i];
         n += take;
      }
   }
   // Shell sort by (handle, offset); no allocator or <algorithm> dependency.
   for (LONG gap = n / 2; gap > 0; gap /= 2)
      for (LONG i = gap; i < n; ++i)
      {
         const StickyHit tmp = e[i];
         LONG j = i;
         while (j >= gap && (e[j - gap].handle > tmp.handle ||
            (e[j - gap].handle == tmp.handle && e[j - gap].offset > tmp.offset)))
         {
            e[j] = e[j - gap];
            j -= gap;
         }
         e[j] = tmp;
      }
   LONG out = 0;
   for (LONG i = 0; i < n; ++i)
   {
      if (out > 0 && e[out - 1].handle == e[i].handle && e[out - 1].offset == e[i].offset)
         continue;
      e[out++] = e[i];
   }
   // Rank the three most frequent rt0 values for handle slot assignment and StickyRtAllowed.
   {
      uint64_t v[8] = {};
      LONG vc[8] = {};
      int nv = 0;
      for (LONG i = 0; i < out; ++i)
      {
         int slot = -1;
         for (int r = 0; r < nv; ++r)
            if (v[r] == e[i].rt0)
            {
               slot = r;
               break;
            }
         if (slot < 0 && nv < 8)
         {
            slot = nv;
            v[nv] = e[i].rt0;
            vc[nv] = 0;
            ++nv;
         }
         if (slot >= 0)
            ++vc[slot];
      }
      for (int r = 0; r < 3; ++r)
      {
         int best = -1;
         for (int q = 0; q < nv; ++q)
            if (vc[q] > 0 && (best < 0 || vc[q] > vc[best]))
               best = q;
         if (best < 0)
         {
            g_shit_rt[r] = 0;
            g_shit_rt_cnt[r] = 0;
            continue;
         }
         g_shit_rt[r] = v[best];
         g_shit_rt_cnt[r] = vc[best];
         vc[best] = 0;
      }
   }
   // Build the deduplicated handle table directly inside the atomically published StickyTable.
   LONG hcnt = 0;
   StickyHandleInfo htmp[kStickyHandlesMax] = {};
   for (LONG i = 0; i < out; )
   {
      const uint64_t cur_h = e[i].handle;
      LONG j = i + 1;
      while (j < out && e[j].handle == cur_h)
         ++j;
      if (hcnt < kStickyHandlesMax)
      {
         LONG tr_votes = 0;
         uint64_t h_max_off = 0;
         for (LONG k = i; k < j; ++k)
         {
            if (e[k].transposed != 0)
               ++tr_votes;
            if (e[k].offset > h_max_off)
               h_max_off = e[k].offset;
         }
         uint8_t slot = 3;
         for (int r = 0; r < 3; ++r)
         {
            if (g_shit_rt_cnt[r] != 0 && e[i].rt0 == g_shit_rt[r])
            {
               slot = (uint8_t)r;
               break;
            }
         }
         htmp[hcnt].handle = cur_h;
         htmp[hcnt].rt0 = e[i].rt0;
         htmp[hcnt].transposed = (tr_votes * 2 >= (j - i)) ? 1 : 0;
         htmp[hcnt].rt_slot = slot;
         htmp[hcnt].max_off = (h_max_off <= 0xFFFFFFFFull) ? (uint32_t)h_max_off : 0xFFFFFFFFu;
         ++hcnt;
      }
      i = j;
   }
   StickyTable* dst = &g_shit_buf[g_shit_buf_next];
   memcpy(dst->e, e, sizeof(StickyHit) * (size_t)out);
   memcpy(dst->handles, htmp, sizeof(StickyHandleInfo) * (size_t)hcnt);
   dst->handle_count = hcnt;
   InterlockedExchange(&g_ovf_base_handle_count, hcnt);
   for (int h = 0; h < kStickyHandlesMax; ++h)
   {
      InterlockedExchange(&g_hdl_max_off[h],
         (h < hcnt && htmp[h].max_off <= (uint32_t)LONG_MAX) ? (LONG)htmp[h].max_off : 0);
      InterlockedExchange(&g_hdl_logged_commit[h], 0);
      InterlockedExchange(&g_ref_hdl_frame[h], 0);
      InterlockedExchange(&g_ref_hdl_tries[h], 0);
   }
   InterlockedExchange(&dst->n, out);
   InterlockedExchangePointer((PVOID volatile*)&g_shit_pub, (PVOID)dst);
   g_shit_buf_next = (g_shit_buf_next + 1) % kStickyTableBuffers;
   InterlockedExchange(&g_shit_pub_frame, frame);
   InterlockedExchange64(&g_shit_hdl_seen, 0);
   InterlockedExchange64(&g_shit_hdl_seen_prev, 0);
   InterlockedExchange(&g_ovf_cand_count, 0);
   InterlockedExchange64(&g_ovf_probed_mask, 0);
   InterlockedExchange(&g_ovf_watch_until, frame + 12);
   InterlockedExchange(&g_ovf_last_trigger, -1000);
   for (int r = 0; r < 4; ++r)
      InterlockedExchange(&g_shit_hdl_rt_wr[r], 0);
   InterlockedExchange(&g_shit_last_cov_frame, frame);
   // A new table starts a new coverage window.
   InterlockedExchange(&g_shit_win_cov, 0);
   InterlockedExchange(&g_shit_win_miss, 0);
   InterlockedExchange(&g_shit_stale, 0);
   InterlockedExchange(&g_shit_ref_unconfirmed, 0);
   InterlockedExchange(&g_shit_miss_tick, 0);
   for (int i = 0; i < kShitSeenWords; ++i)
   {
      InterlockedExchange(&g_shit_seen[i], 0);
      InterlockedExchange(&g_shit_seen_prev[i], 0);
   }
   // Clear stale scene binds once the table is published so steady-state unmaps skip them.
   g_scene_bind_count = 0;
   StickyLog("sticky commit frame=%ld entries=%ld handles=%ld\n",
      (long)frame, (long)out, (long)hcnt);
   return out;
}

static bool StickyShiftCached(const float* m, LONG frame, float dx, float dy);

// Adopts this frame's unjittered view projection from the first live table block the map still
// holds unmodified. Runs before delivery regardless of dx/dy because the camera motion gate reads
// this reference even when nothing is written.
static void StickyTableRefreshRef(uint8_t* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, LONG frame)
{
   if (g_sticky_ref_frame == frame || base == nullptr || region_size == 0)
      return;
   StickyTable* t = StickyTableLive();
   if (t == nullptr)
      return;
   const LONG n = t->n;
   const uint64_t region_end = region_offset + region_size;
   float rdx = 0.0f, rdy = 0.0f;
   const bool have_shift = ComputeFrameMatJitDelta(frame, &rdx, &rdy);
   float cur_ref[16];
   const bool have_cur = (g_taa_cb_len >= kRefWindow + 16) &&
      SnapshotJitRef(cur_ref) && IsValidViewProj(cur_ref);

   // Track up to 8 distinct valid VP candidates in this map so a stray non-main VP at offset 0
   // cannot block later copies of the main-camera VP in the same map.
   float cands[8][16];
   int   counts[8] = {};
   int   ncands = 0;
   for (LONG i = StickyLowerBound(t, n, handle); i < n; ++i)
   {
      const StickyHit& h = t->e[i];
      if (h.handle != handle)
         break;
      if (h.offset < region_offset)
         continue;
      if (h.offset + 64ull > region_end)
         break;
      // Liveness only; taking the reference is not a delivery and must not enter the ratio.
      InterlockedExchange(&g_shit_last_cov_frame, frame);
      if (i < kStickyTableMax)
         InterlockedOr(&g_shit_seen[i >> 5], (LONG)(1u << (i & 31)));
      const float* m = (const float*)(base + (h.offset - region_offset));
      bool uploaded = false;
      for (int k = 0; k < 16; ++k)
         if (m[k] != 0.0f)
         {
            uploaded = true;
            break;
         }
      if (!uploaded)
         continue;   // nothing uploaded in this slot yet; a later map of this frame will have it
      // Skip our own shifted stores so we never re-adopt ref+shift.
      if (have_shift && StickyShiftCached(m, frame, rdx, rdy))
      {
         InterlockedIncrement(&g_shit_ref_from_shift);
         continue;
      }
      float can[16];
      for (int r = 0; r < 4; ++r)
         for (int c = 0; c < 4; ++c)
            can[r * 4 + c] = h.transposed ? m[c * 4 + r] : m[r * 4 + c];
      if (!IsValidViewProj(can))
         continue;
      float dx_in = 0.0f, dy_in = 0.0f;
      UnjitterViewProj(can, &dx_in, &dy_in);
      if (fabsf(dx_in) > 0.01f || fabsf(dy_in) > 0.01f)
         continue;

      int match = -1;
      for (int ci = 0; ci < ncands; ++ci)
      {
         bool agree = true;
         for (int k = 0; k < 16; ++k)
         {
            const float scale = (fabsf(cands[ci][k]) > 1.0f) ? fabsf(cands[ci][k]) : 1.0f;
            if (fabsf(can[k] - cands[ci][k]) > 0.002f * scale)
            {
               agree = false;
               break;
            }
         }
         if (agree)
         {
            match = ci;
            break;
         }
      }
      if (match >= 0)
      {
         ++counts[match];
      }
      else if (ncands < 8)
      {
         memcpy(cands[ncands], can, sizeof(can));
         counts[ncands] = 1;
         ++ncands;
      }
   }
   // Anti-zombie candidate selection across priority tiers so dormant past-frame VP(N-k) slots
   // in the CB ring cannot beat the current frame's live VP(N).
   int best_k = -1;
   int best_tier = 99;
   for (int ci = 0; ci < ncands; ++ci)
   {
      if (counts[ci] < 2)
         continue;
      const bool is_cur = have_cur && RefMaxDelta(cands[ci], cur_ref) <= 0.001f;
      const bool is_zombie = !is_cur && MatchesJitHist(cands[ci], 0.002f);
      const bool is_cont = !have_cur || ViewProjContinuous(cands[ci], cur_ref);
      int tier = 0;
      if (!is_zombie && is_cont)
         tier = 1;
      else if (!is_zombie && have_cur && SameCameraIntrinsics(cands[ci], cur_ref))
         tier = 2;
      else if (!is_zombie)
         tier = 3;
      else if (counts[ci] >= 8)
         tier = 4;
      else
         continue;
      if (best_k < 0 || tier < best_tier || (tier == best_tier && counts[ci] > counts[best_k]))
      {
         best_k = ci;
         best_tier = tier;
      }
   }
   if (best_k >= 0 && AdoptJitRef(cands[best_k], frame))
   {
      InterlockedExchange(&g_shit_latch_cov, (LONG)g_shit_frame_cov);
      InterlockedExchange(&g_sticky_ref_frame, frame);
      return;
   }
   if (ncands > 0)
      InterlockedIncrement(&g_shit_ref_unconfirmed);
}

// O(handle_count) lookup into the atomically published handle table.
static inline int StickyFindHandleIndex(const StickyTable* t, uint64_t handle)
{
   if (t == nullptr)
      return -1;
   const LONG hc = t->handle_count;
   for (LONG i = 0; i < hc; ++i)
      if (t->handles[i].handle == handle)
         return (int)i;
   return -1;
}

// Anti-zombie, priority-tiered handle-level reference refresh. Scans 256B-aligned slots in the
// first 256 KB of a known handle, rejects previously jittered slots (|dx|,|dy| >= 1e-5), tracks up
// to 16 candidates, exits early only for an unmistakable Tier-1 moving camera with count >= 4, and
// ranks the rest across Tiers 1..4 using the 256-frame jitter history.
static void HandleRefreshRef(uint8_t* base, uint64_t region_offset, uint64_t region_size,
   const StickyHandleInfo& H, LONG frame, int hidx)
{
   if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame || base == nullptr || region_size < 64ull)
      return;
   // Per-handle per-frame call throttle; the pool maps ~1678 times a frame, so allow only a few
   // late retries in case an uncached handle's first unmap was a non-VP upload.
   LONG tries = 0;
   if (hidx >= 0 && hidx < kStickyHandlesMax)
   {
      const LONG prev_f = InterlockedCompareExchange(&g_ref_hdl_frame[hidx], frame, frame);
      if (prev_f != frame)
      {
         if (InterlockedCompareExchange(&g_ref_hdl_frame[hidx], frame, prev_f) == prev_f)
            InterlockedExchange(&g_ref_hdl_tries[hidx], 1);
         tries = 1;
      }
      else
      {
         tries = InterlockedIncrement(&g_ref_hdl_tries[hidx]);
      }
      if (tries > 8 && tries != 12 && tries != 16 && tries != 24 && tries != 32)
         return;
   }
   const LONG last_ref_f = InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0);
   // rt=1 first-call yield: when the previous frame's reference was latched, let this frame's
   // rt=0 depth pre-pass upload the new camera before rt=1 tries to refresh.
   if (H.rt_slot != 0 && tries == 1 && (last_ref_f > 0 && frame <= last_ref_f + 1))
      return;
   const size_t start_off = (size_t)(((region_offset + 255ull) & ~255ull) - region_offset);
   const size_t reg_sz = (size_t)region_size;
   const size_t cap_end = start_off + (size_t)262144;
   const size_t scan_end = (reg_sz < cap_end) ? reg_sz : cap_end;
   const bool tr = (H.transposed != 0);

   // Lazy per-call snapshot of the jitter histories, taken at most once per call so the zombie
   // check does not lock and copy 16 KB inside the candidate loop.
   static thread_local float hist_snap[kJitHistMax][16];
   static thread_local float bad_hist_snap[kBadJitHistMax][16];
   LONG hist_snap_count = 0;
   LONG bad_hist_snap_count = 0;
   bool hist_snap_loaded = false;
   auto matches_hist_local = [&](const float can[16], float eps) -> bool
   {
      if (!hist_snap_loaded)
      {
         while (InterlockedCompareExchange(&g_jit_hist_lock, 1, 0) != 0)
            YieldProcessor();
         hist_snap_count = (g_jit_hist_count <= kJitHistMax) ? g_jit_hist_count : kJitHistMax;
         if (hist_snap_count > 0)
            memcpy(hist_snap, g_jit_hist, (size_t)hist_snap_count * 64u);
         bad_hist_snap_count = (g_bad_vp_hist_count <= kBadJitHistMax) ? g_bad_vp_hist_count : kBadJitHistMax;
         if (bad_hist_snap_count > 0)
            memcpy(bad_hist_snap, g_bad_vp_hist, (size_t)bad_hist_snap_count * 64u);
         InterlockedExchange(&g_jit_hist_lock, 0);
         hist_snap_loaded = true;
      }
      for (LONG k = 0; k < hist_snap_count; ++k)
      {
         if (RefMaxDelta(can, hist_snap[k]) <= eps)
            return true;
      }
      for (LONG k = 0; k < bad_hist_snap_count; ++k)
      {
         if (RefMaxDelta(can, bad_hist_snap[k]) <= eps)
            return true;
      }
      if (g_jit_prev_valid != 0 && RefMaxDelta(can, g_jit_prev_ref) <= eps)
         return true;
      return false;
   };

   float cur_ref[16];
   const bool cur_ok = (g_taa_cb_len >= kRefWindow + 16) &&
      SnapshotJitRef(cur_ref) && IsValidViewProj(cur_ref);

   float  cands[16][16];
   int    counts[16] = {};
   size_t first_off[16] = {};
   int    ncands = 0;

   for (size_t off = start_off; off + 64 <= scan_end; off += 256)
   {
      if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame)
         return;
      const float* m = reinterpret_cast<const float*>(base + off);
      if (m[0] == 0.0f && m[1] == 0.0f && m[2] == 0.0f && m[3] == 0.0f)
         continue;
      float can[16];
      for (int r = 0; r < 4; ++r)
         for (int c = 0; c < 4; ++c)
            can[r * 4 + c] = tr ? m[c * 4 + r] : m[r * 4 + c];
      if (!IsValidViewProj(can))
         continue;
      float dx_in = 0.0f, dy_in = 0.0f;
      UnjitterViewProj(can, &dx_in, &dy_in);
      // Reject any previously patched slot (max(|dx_in|, |dy_in|) >= 3.26e-5).
      if (fabsf(dx_in) >= 1e-5f || fabsf(dy_in) >= 1e-5f)
         continue;

      int match = -1;
      for (int ci = 0; ci < ncands; ++ci)
      {
         if (RefMaxDelta(can, cands[ci]) <= 0.001f)
         {
            match = ci;
            break;
         }
      }
      if (match >= 0)
      {
         if (counts[match] < 0)
            continue;
         ++counts[match];
         // Fast-path exit only for an unmistakable Tier-1 continuous moving camera: never latch a
         // residue candidate behind the ring head, and only from the second try of the frame.
         if (tries >= 2 && match == 0 && counts[match] == 4 && cur_ok &&
             RefMaxDelta(cands[match], cur_ref) > 0.001f &&
             SameCameraIntrinsics(cands[match], cur_ref) &&
             ViewProjContinuous(cands[match], cur_ref) &&
             !matches_hist_local(cands[match], 0.0005f))
         {
            while (InterlockedCompareExchange(&g_sticky_ref_lock, 1, 0) != 0)
               YieldProcessor();
            if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame)
            {
               InterlockedExchange(&g_sticky_ref_lock, 0);
               return;
            }
            const bool adopted = AdoptJitRef(cands[match], frame);
            if (adopted)
            {
               InterlockedExchange(&g_shit_latch_cov, (LONG)g_shit_frame_cov);
               InterlockedExchange(&g_sticky_ref_frame, frame);
            }
            MemoryBarrier();
            InterlockedExchange(&g_sticky_ref_lock, 0);
            if (adopted)
               return;
            counts[match] = -10000;
         }
      }
      else if (ncands < 16)
      {
         memcpy(cands[ncands], can, sizeof(can));
         counts[ncands] = 1;
         first_off[ncands] = off;
         ++ncands;
      }
   }

   // Head guard: if the first unmap wrote a single fresh VP(N) while later candidates are stale
   // residues, wait for the second unmap instead of latching a tail zombie VP(N-k).
   if (ncands >= 2 && first_off[0] <= 4096 && counts[0] == 1 && cur_ok &&
       (RefMaxDelta(cands[0], cur_ref) <= 0.001f ||
        (RefMaxDelta(cands[0], cur_ref) > 0.001f &&
         SameCameraIntrinsics(cands[0], cur_ref) &&
         ViewProjContinuous(cands[0], cur_ref) &&
         !matches_hist_local(cands[0], 0.0005f))))
   {
      return;
   }

   // Classify all candidates with count >= 2 across Tiers 1..4 and adopt the highest-priority
   // winner, retrying with rejected candidates suppressed if adoption races another worker.
   for (int attempt = 0; attempt < ncands; ++attempt)
   {
      if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame)
         return;
      int best_k = -1;
      int best_tier = 99;
      for (int ci = 0; ci < ncands; ++ci)
      {
         if (counts[ci] < 2)
            continue;
         const bool is_cur = cur_ok && RefMaxDelta(cands[ci], cur_ref) <= 0.001f;
         const bool is_old_hist = !is_cur && matches_hist_local(cands[ci], 0.0005f);
         int tier = 0;
         if (!is_cur && !is_old_hist && cur_ok &&
             SameCameraIntrinsics(cands[ci], cur_ref) &&
             ViewProjContinuous(cands[ci], cur_ref))
            tier = 1;
         else if (is_cur)
            tier = 2;
         // Non-history Tier 3 requires a true cut at the pool head (offset <= 4096) or strong
         // repeated support outside the last two frames.
         else if (!is_old_hist &&
            (first_off[ci] <= 4096 || (counts[ci] >= 16 && (last_ref_f <= 0 || frame > last_ref_f + 2))))
            tier = 3;
         else if (is_old_hist && counts[ci] >= 16 && (last_ref_f <= 0 || frame > last_ref_f + 2))
            tier = 4;
         else
            continue;

         bool better = false;
         if (best_k < 0 || tier < best_tier)
            better = true;
         else if (tier == best_tier)
         {
            if (tier <= 3)
               better = (first_off[ci] < first_off[best_k]);
            else
               better = (counts[ci] > counts[best_k]) ||
                        (counts[ci] == counts[best_k] && first_off[ci] < first_off[best_k]);
         }
         if (better)
         {
            best_k = ci;
            best_tier = tier;
         }
      }
      if (best_k < 0)
         break;

      while (InterlockedCompareExchange(&g_sticky_ref_lock, 1, 0) != 0)
         YieldProcessor();
      if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame)
      {
         InterlockedExchange(&g_sticky_ref_lock, 0);
         return;
      }
      const bool adopted = AdoptJitRef(cands[best_k], frame);
      if (adopted)
      {
         InterlockedExchange(&g_shit_latch_cov, (LONG)g_shit_frame_cov);
         InterlockedExchange(&g_sticky_ref_frame, frame);
      }
      MemoryBarrier();
      InterlockedExchange(&g_sticky_ref_lock, 0);
      if (adopted)
         return;
      counts[best_k] = -10000;
   }
}

// ref+shift in both orientations, built once per frame per thread. The delivery loop asks many
// times a frame and "already carries this frame's shift" is the common case, so rebuilding the
// shifted reference per entry would cost more than the sweep it replaced.
static bool StickyShiftCached(const float* m, LONG frame, float dx, float dy)
{
   // Per thread: the four recording threads share a frame, and a shared cache would let one
   // rebuild the pair while another compares against it.
   static thread_local float s_ash[2][16];
   static thread_local LONG  s_ash_frame = -1;
   static thread_local float s_ash_dx = 0.0f;
   static thread_local float s_ash_dy = 0.0f;
   static thread_local LONG  s_ash_seq = -1;
   const LONG ref_seq = InterlockedCompareExchange(&g_jit_ref_seq, 0, 0);
   if (s_ash_frame != frame || s_ash_dx != dx || s_ash_dy != dy || s_ash_seq != ref_seq)
   {
      float ref[16];
      SnapshotJitRef(ref);   // both orientations from one generation
      const LONG snap_seq = InterlockedCompareExchange(&g_jit_ref_seq, 0, 0);
      BuildShiftedRef(ref, s_ash[0], false, dx, dy);
      BuildShiftedRef(ref, s_ash[1], true, dx, dy);
      s_ash_dx = dx;
      s_ash_dy = dy;
      s_ash_seq = ((snap_seq & 1) == 0) ? snap_seq : -1;
      s_ash_frame = frame;   // last, so a half-built pair is rebuilt instead of trusted
   }
   for (int t = 0; t < 2; ++t)
   {
      bool same = true;
      for (int i = 0; i < 16; ++i)
      {
         const float want = s_ash[t][i];
         const float scale = (fabsf(want) > 1.0f) ? fabsf(want) : 1.0f;
         if (fabsf(m[i] - want) > 1e-5f * scale)
         {
            same = false;
            break;
         }
      }
      if (same)
         return true;
   }
   return false;
}

// Lightweight per-draw probe for dynamically allocated overflow CB pool handles. Runs only while
// g_ovf_watch_until covers the current frame and records untracked 4 MB VS CB handles rendering
// into P42Selected passes so OnUnmapBufferRegion can promote them atomically.
static void WatchOverflowCbBindings(ID3D11DeviceContext* ctx, const StickyTable* live_tbl)
{
   if (ctx == nullptr || live_tbl == nullptr || g_graph_width <= 0 || g_graph_height <= 0)
      return;
   UINT vp_count = 1;
   D3D11_VIEWPORT vp = {};
   ctx->RSGetViewports(&vp_count, &vp);
   if (vp_count != 1 ||
      (unsigned int)vp.Width != (unsigned int)g_graph_width ||
      (unsigned int)vp.Height != (unsigned int)g_graph_height)
      return;

   uint64_t rt0 = 0;
   {
      ID3D11RenderTargetView* rtv = nullptr;
      ctx->OMGetRenderTargets(1, &rtv, nullptr);
      if (rtv != nullptr)
      {
         ID3D11Resource* res = nullptr;
         rtv->GetResource(&res);
         if (res != nullptr)
         {
            rt0 = (uint64_t)(uintptr_t)res;
            res->Release();
         }
         rtv->Release();
      }
   }
   if (rt0 == 0 || !P42Selected(rt0))
      return;

   uint8_t rt_slot = 3;
   bool slot_found = false;
   for (LONG i = 0; i < live_tbl->handle_count; ++i)
      if (live_tbl->handles[i].rt0 == rt0)
      {
         rt_slot = live_tbl->handles[i].rt_slot;
         slot_found = true;
         break;
      }
   if (!slot_found)
   {
      for (int r = 0; r < 3; ++r)
         if (g_shit_rt_cnt[r] != 0 && rt0 == g_shit_rt[r])
         {
            rt_slot = (uint8_t)r;
            slot_found = true;
            break;
         }
   }
   if (!slot_found)
   {
      for (int i = 0; i < g_p42_big_n; ++i)
         if (g_p42_big[i] == rt0)
         {
            rt_slot = (uint8_t)((i < 3) ? i : 3);
            break;
         }
   }

   if (g_scene_bind_ctx.ctx != ctx)
   {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() == nullptr)
      return;

   ID3D11Buffer* cbs[8] = {};
   UINT firsts[8] = {};
   UINT nums[8] = {};
   g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, 8, cbs, firsts, nums);
   for (int s = 0; s < 8; ++s)
   {
      ID3D11Buffer* cb = cbs[s];
      if (cb == nullptr)
         continue;
      if (nums[s] != 0)
      {
         D3D11_BUFFER_DESC bdesc = {};
         cb->GetDesc(&bdesc);
         if (bdesc.ByteWidth != 4194304u)
         {
            cb->Release();
            continue;
         }
         const uint64_t h = (uint64_t)(uintptr_t)cb;
         if (StickyFindHandleIndex(live_tbl, h) < 0)
         {
            while (InterlockedCompareExchange(&g_ovf_cand_lock, 1, 0) != 0)
               YieldProcessor();
            const LONG cnt = InterlockedCompareExchange(&g_ovf_cand_count, 0, 0);
            bool dup = false;
            for (LONG ci = 0; ci < cnt && ci < kOverflowCandMax; ++ci)
               if (g_ovf_cands[ci].handle == h)
               {
                  dup = true;
                  break;
               }
            if (!dup && cnt < kOverflowCandMax)
            {
               OverflowHandleCand& c = g_ovf_cands[cnt];
               c.handle = h;
               c.rt0 = rt0;
               c.rt_slot = rt_slot;
               MemoryBarrier();
               InterlockedIncrement(&g_ovf_cand_count);
            }
            MemoryBarrier();
            InterlockedExchange(&g_ovf_cand_lock, 0);
         }
      }
      cb->Release();
   }
}

// 0 = everything allowed (production). Ranks come from StickyTableCommit: 1/2/3 select one pass's
// copies and 4 selects the long tail. The mask is read once per entry and may change mid-frame.
static bool StickyRtAllowed(uint64_t rt0)
{
   const LONG m = g_rt_mask;
   if (m == 0)
      return true;
   bool ranked = false;
   for (int r = 0; r < 3; ++r)
      if (g_shit_rt_cnt[r] != 0 && rt0 == g_shit_rt[r])
      {
         if (m == (r + 1))
            return true;
         ranked = true;
      }
   return (m == 4) ? !ranked : false;
}

// Delivery-side state for alternate reference-identity paths.
static volatile LONG g_ref_prev_ok = 0;
static volatile LONG g_shit_stale_fix = 0;   // blocks corrected from ref(frame-1) to ref(frame)
static volatile LONG g_struct_id = 0;
static volatile LONG g_shit_struct_wr = 0;   // writes through the structural path
static volatile LONG g_shit_struct_rej = 0;  // entries the structural test refused
#define kStickyBaseSlots kStickyTableMax
static float g_shit_base[kStickyBaseSlots][16];       // unjittered block value per entry
static volatile LONG g_shit_base_frame[kStickyBaseSlots];

// Canonical column 3 is the translation for the v*M layout used by this game.
static float StickyCanonCol3(const float* m, bool transposed, int row)
{
   return transposed ? m[12 + row] : m[row * 4 + 3];
}

static bool StickyStructLooksLikeRef(const float* m, const float* ref, bool transposed_in,
   bool* transposed_out)
{
   bool tr = transposed_in;
   if (!IsAffineCameraV2(m, &tr))
      return false;
   for (int r = 0; r < 3; ++r)
   {
      const float a = StickyCanonCol3(m, tr, r);
      const float b = ref[r * 4 + 3];
      const float scale = (fabsf(b) > 1.0f) ? fabsf(b) : 1.0f;
      if (fabsf(a - b) > 0.10f * scale)
         return false;
   }
   if (transposed_out != nullptr)
      *transposed_out = tr;
   return true;
}
// --- Part 3: table delivery and dynamic handle delivery -----------------------------
// Production behavior is folded from the diagnostic defaults: patch/deliver/sweep attribution
// off, groupall on, tabgate/tablediag/structid/refprev/tabrestore/rtmask off,
// tabledeliver_minpct 0.

static int StickyDeliverTable(uint8_t* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, LONG frame, float dx, float dy)
{
   if (!ComputeFrameMatJitDelta(frame, &dx, &dy))
      return 0;
   if ((dx == 0.0f && dy == 0.0f) || g_taa_cb_len < kRefWindow + 16 ||
      base == nullptr || region_size == 0)
      return 0;
   StickyTable* t = StickyTableLive();
   if (t == nullptr)
      return 0;
   float ref[16];
   SnapshotJitRef(ref);   // what gets written is built from this copy, never from the array
   const LONG n = t->n;
   const uint64_t region_end = region_offset + region_size;
   int written = 0;
   // The handle's copy set is all or nothing. This pass classifies every entry the execution pass
   // below would store and counts the ones it would refuse; a single refusal drops the whole
   // handle. It stores nothing (so StickyShiftCached cannot move between the two passes) and
   // increments no existing counter. Entries the gate does not release are not part of the verdict
   // (they are skipped either way).
   LONG ga_drop = 0;
   {
      LONG refused = 0;
      const float ga_eps = (float)g_ref_match_x1e6 * 1e-6f;
      for (LONG i = StickyLowerBound(t, n, handle); i < n; ++i)
      {
         const StickyHit& h = t->e[i];
         if (h.handle != handle)
            break;
         if (h.offset < region_offset)
            continue;
         if (h.offset + 64ull > region_end)
            break;
         const float* gp = (const float*)(base + (h.offset - region_offset));
         if (StickyShiftCached(gp, frame, dx, dy))
            continue;   // already carries this frame's shift; settled, like in the write path
         const bool gtr = (h.transposed != 0);
         float gd = StickyCanonDelta(ref, gp, gtr);
         if (gd > ga_eps)
         {
            const float gother = StickyCanonDelta(ref, gp, !gtr);
            if (gother < gd)
               gd = gother;
         }
         if (gd <= ga_eps)
            continue;   // REF - this frame's unjittered view projection
         // Only count a genuinely conflicting camera VP as a groupall split; unrelated recycled
         // CB pool slots (non-VP data) must not drop valid camera writes in the same handle.
         bool matched_unjit = false;
         bool conflict_vp = false;
         for (int oi = 0; oi < 2; ++oi)
         {
            const bool use_tr = (oi == 0) ? gtr : !gtr;
            float gcan[16];
            for (int r = 0; r < 4; ++r)
               for (int c = 0; c < 4; ++c)
                  gcan[r * 4 + c] = use_tr ? gp[c * 4 + r] : gp[r * 4 + c];
            if (!IsValidViewProj(gcan))
               continue;
            float udx = 0.0f, udy = 0.0f;
            UnjitterViewProj(gcan, &udx, &udy);
            if (fabsf(udx) <= 0.01f && fabsf(udy) <= 0.01f)
            {
               const float du = RefMaxDelta(gcan, ref);
               if (du <= ga_eps || MatchesJitHist(gcan, ga_eps) ||
                   SameCameraIntrinsics(gcan, ref))
               {
                  matched_unjit = true;
                  break;
               }
            }
            conflict_vp = true;
         }
         if (!matched_unjit && conflict_vp)
            ++refused;   // genuinely conflicting camera VP - the set would split
      }
      if (refused > 0)
      {
         ga_drop = 1;
         InterlockedIncrement(&g_shit_group_drop_handles);
         InterlockedAdd64(&g_shit_group_drop_entries, (LONG64)refused);
      }
   }
   for (LONG i = StickyLowerBound(t, n, handle); i < n; ++i)
   {
      const StickyHit& h = t->e[i];
      if (h.handle != handle)
         break;
      if (h.offset < region_offset)
         continue;
      if (h.offset + 64ull > region_end)
         break;
      InterlockedIncrement64(&g_shit_covered);
      InterlockedIncrement(&g_shit_win_cov);
      InterlockedIncrement(&g_shit_frame_cov);
      InterlockedExchange(&g_shit_last_cov_frame, frame);
      if (i < kStickyTableMax)
         InterlockedOr(&g_shit_seen[i >> 5], (LONG)(1u << (i & 31)));
      float* m = (float*)(base + (h.offset - region_offset));
      bool transposed = (h.transposed != 0);
      // The same 64 bytes are covered by several entries (the pool holds one copy per draw) and by
      // every later map of the frame, and the first of those maps already wrote ref+shift into them.
      // Those bytes therefore match neither orientation of ref, so this test has to come first:
      // running it after the content check turned every healthy re-cover into a miss and made the
      // table rebuild on every window while it was in fact delivering.
      if (StickyShiftCached(m, frame, dx, dy))
      {
         InterlockedIncrement64(&g_shit_already);
         continue;
      }
      // Three state identity, in this order:
      //   SHIFTED (the check above) - already carries this frame's shift, leave it alone
      //   REF                        - this frame's unjittered view projection, patch it
      //   OTHER                      - anything else, never write it
      // The shift test above separates ref from ref+shift at 1e-5, so the REF test is an identity
      // and not a neighbourhood: anything between 1e-3 and 2% is a different matrix, and writing
      // our shift into it painted the black geometry. Orientation is still taken from whichever
      // side wins, and a winning flipped side updates the entry for this write.
      float dref = StickyCanonDelta(ref, m, transposed);
      const float ref_eps = (float)g_ref_match_x1e6 * 1e-6f;
      bool flipped = false;
      if (dref > ref_eps)
      {
         const float other = StickyCanonDelta(ref, m, !transposed);
         if (other < dref)
         {
            dref = other;
            flipped = true;
         }
      }
      if (dref > ref_eps)
      {
         // Recognize previous-frame-jittered copies of ref (ref + old_shift) as a valid match
         // so persistent CB slots refresh cleanly to ref + shift(N) instead of counting as a miss.
         for (int oi = 0; oi < 2; ++oi)
         {
            const bool tr_used = (oi == 0) ? transposed : !transposed;
            float ucan[16];
            for (int r = 0; r < 4; ++r)
               for (int c = 0; c < 4; ++c)
                  ucan[r * 4 + c] = tr_used ? m[c * 4 + r] : m[r * 4 + c];
            if (!IsValidViewProj(ucan))
               continue;
            float udx = 0.0f, udy = 0.0f;
            UnjitterViewProj(ucan, &udx, &udy);
            if (fabsf(udx) <= 0.01f && fabsf(udy) <= 0.01f)
            {
               const float du = RefMaxDelta(ucan, ref);
               if (du <= ref_eps)
               {
                  dref = du;
                  flipped = (tr_used != transposed);
                  break;
               }
            }
         }
      }
      if (dref > ref_eps)
      {
         // Dormant past-frame VP(N-k) (or VP(N-k)+old_shift) slot in the ring buffer.
         // Leave untouched (do not overwrite with ref(N)+shift) and do not charge as a miss.
         bool dormant_hist = false;
         for (int oi = 0; oi < 2; ++oi)
         {
            const bool tr_used = (oi == 0) ? transposed : !transposed;
            float ucan[16];
            for (int r = 0; r < 4; ++r)
               for (int c = 0; c < 4; ++c)
                  ucan[r * 4 + c] = tr_used ? m[c * 4 + r] : m[r * 4 + c];
            if (!IsValidViewProj(ucan))
               continue;
            float udx = 0.0f, udy = 0.0f;
            UnjitterViewProj(ucan, &udx, &udy);
            if (fabsf(udx) <= 0.01f && fabsf(udy) <= 0.01f)
            {
               if (MatchesJitHist(ucan, ref_eps) || SameCameraIntrinsics(ucan, ref))
               {
                  dormant_hist = true;
                  break;
               }
            }
         }
         if (dormant_hist)
            continue;
         InterlockedIncrement(&g_sticky_miss_content);
         if (ga_drop == 0)
         {
            InterlockedIncrement64(&g_shit_miss);
            InterlockedIncrement(&g_shit_win_miss);
            InterlockedIncrement(&g_shit_frame_miss);
         }
         // How far the refused block sat from the reference: "near" (within 2%) is the same
         // camera a frame off or one of its sibling projections, anything further is foreign.
         if (dref <= 0.02f)
            InterlockedIncrement(&g_shit_miss_near_f);
         const int wb = (dref <= 0.02f) ? 2 : 3;
         InterlockedIncrement(&g_shit_wd[wb]);
         // Six buckets with the same edges as the refjump histogram.
         {
            const int db = (dref <= 1e-5f) ? 0 : (dref <= 1e-3f) ? 1 : (dref <= 0.02f) ? 2
                       : (dref <= 0.05f) ? 3 : (dref <= 0.20f) ? 4 : 5;
            InterlockedIncrement(&g_shit_dref[db]);
         }
         if (wb == 2)
            InterlockedIncrement(&g_shit_band);
         continue;
      }
      // The identity test decided REF in this orientation; a flipped win means the entry's
      // recorded orientation is stale for this alias, so correct it for this write.
      if (flipped)
         transposed = !transposed;
      InterlockedIncrement(&g_shit_wd[(dref <= 1e-5f) ? 0 : 1]);
      InterlockedIncrement(&g_shit_dw[(dref <= 1e-5f) ? 0 : 1]);
      if (ga_drop == 0)
      {
         if (i < kStickyTableMax)
            InterlockedOr(&g_shit_wrote[i >> 5], (LONG)(1u << (i & 31)));
         PatchRefBlock(ref, m, transposed, dx, dy);
         ++written;
         InterlockedIncrement(&g_frame_geom_jit_writes[(uint32_t)frame & 15u]);
         InterlockedIncrement(&g_shit_frame_wr);
         InterlockedIncrement64(&g_shit_writes);
         InterlockedIncrement(&g_ref38_written);
      }
   }
   return written;
}

// Handle-level dynamic bump-cursor delivery. Scans 256B-aligned slots starting from a
// thread-local bump cursor per handle, riding already-shifted breadcrumbs across worker threads
// and strictly patching only fresh unjittered VP(N) slots (|dx_in| < 1e-5 && |dy_in| < 1e-5).
struct TlHandleCursor
{
   uint64_t    handle = 0;
   uint64_t    region_offset = 0;
   const void* data = nullptr;
   size_t      cursor = 0;
   LONG        frame = -1;
};

static int DeliverHandle(uint8_t* base, uint64_t region_offset, uint64_t region_size,
   const StickyHandleInfo& H, int hidx, bool write_discard, LONG frame, float dx, float dy)
{
   // Source per-frame jitter atomically from g_frame_jitter[frame & 15] so every worker thread
   // patching frame uses the exact same (dx, dy) as DLSS.
   if (!ComputeFrameMatJitDelta(frame, &dx, &dy))
      return 0;
   if ((dx == 0.0f && dy == 0.0f) || g_taa_cb_len < kRefWindow + 16 ||
      base == nullptr || region_size < 64ull)
      return 0;
   if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) != frame)
      return 0;

   float ref[16];
   SnapshotJitRef(ref);
   const float ax = fabsf(dx) * 1.5f + 0.001f;
   const float ay = fabsf(dy) * 1.5f + 0.001f;
   const float diag_tol_x = (ax > 0.002f) ? ax : 0.002f;
   const float diag_tol_y = (ay > 0.002f) ? ay : 0.002f;
   const float ref0  = ref[0];
   const float ref5  = ref[5];
   const float ref10 = ref[10];
   const float ref15 = ref[15];
   const float ref0_tol  = diag_tol_x * ((fabsf(ref0)  > 1.0f) ? fabsf(ref0)  : 1.0f);
   const float ref5_tol  = diag_tol_y * ((fabsf(ref5)  > 1.0f) ? fabsf(ref5)  : 1.0f);
   const float ref10_tol = 0.002f     * ((fabsf(ref10) > 1.0f) ? fabsf(ref10) : 1.0f);
   const float ref15_tol = 0.002f     * ((fabsf(ref15) > 1.0f) ? fabsf(ref15) : 1.0f);
   const float ref0_lo  = ref0  - ref0_tol;
   const float ref0_hi  = ref0  + ref0_tol;
   const float ref5_lo  = ref5  - ref5_tol;
   const float ref5_hi  = ref5  + ref5_tol;
   const float ref10_lo = ref10 - ref10_tol;
   const float ref10_hi = ref10 + ref10_tol;
   const float ref15_lo = ref15 - ref15_tol;
   const float ref15_hi = ref15 + ref15_tol;
   const float ref_eps = (float)g_ref_match_x1e6 * 1e-6f;
   const bool tr = (H.transposed != 0);
   // Precompute both orientations (256 B on stack) so a pool mixing tr=0/tr=1 VP matrices, or a
   // promoted overflow handle whose tr vote points to the other side, still matches and writes
   // without any extra memory access inside the 256 B scan.
   float shifted[2][16];
   float shifted_tol[2][16];
   BuildShiftedRef(ref, shifted[0], false, dx, dy);
   BuildShiftedRef(ref, shifted[1], true, dx, dy);
   for (int t = 0; t < 2; ++t)
      for (int i = 0; i < 16; ++i)
      {
         const float a = fabsf(shifted[t][i]);
         shifted_tol[t][i] = 1e-5f * ((a > 1.0f) ? a : 1.0f);
      }
   const int pref_t = tr ? 1 : 0;
   const int alt_t = 1 - pref_t;

   static thread_local TlHandleCursor tl_cursors[64] = {};
   static thread_local int tl_cursor_next = 0;
   TlHandleCursor* c = nullptr;
   for (int i = 0; i < 64; ++i)
   {
      if (tl_cursors[i].handle == H.handle)
      {
         c = &tl_cursors[i];
         break;
      }
      if (tl_cursors[i].handle == 0 && c == nullptr)
         c = &tl_cursors[i];
   }
   if (c == nullptr)
   {
      c = &tl_cursors[tl_cursor_next & 63];
      ++tl_cursor_next;
   }
   if (c->handle != H.handle)
   {
      c->handle = H.handle;
      c->frame = -1;
      c->data = nullptr;
      c->region_offset = 0;
      c->cursor = 0;
   }

   const size_t start_align = (size_t)(((region_offset + 255ull) & ~255ull) - region_offset);
   const size_t reg_sz = (size_t)region_size;
   if (c->frame != frame || c->data != (const void*)base || c->region_offset != region_offset || write_discard)
   {
      c->frame = frame;
      c->data = (const void*)base;
      c->region_offset = region_offset;
      c->cursor = start_align;
   }

   // Strictly size-based cursor-free bounded scan (local_max <= 256 KB or pub_frame+4 warmup),
   // invariant to rt_slot rank swaps. Small handles (23-170 KB) use scan_cap = min(reg_sz,
   // max(256 KB, align256(local_max + 128 KB))). Large handles (584 KB..1.53 MB) after warmup
   // advance a tentative cand_cursor on breadcrumbs and commit it to c->cursor ONLY when seen_fresh
   // is true, preventing non-VP unmaps from advancing c->cursor past valid slots without full scans.
   const LONG pub_frame = InterlockedCompareExchange(&g_shit_pub_frame, 0, 0);
   if (hidx >= 0 && hidx < kStickyHandlesMax &&
       InterlockedCompareExchange(&g_hdl_logged_commit[hidx], 1, 0) == 0)
      StickyLog("SR: hdl tg=%ld idx=%d h=%08llX reg_sz=%llu rt=%u tr=%u max_off=%u\n",
         (long)pub_frame, hidx, (unsigned long long)(H.handle & 0xFFFFFFFFull),
         (unsigned long long)reg_sz, (unsigned)H.rt_slot, (unsigned)H.transposed,
         (unsigned)H.max_off);
   const LONG dyn_max = (hidx >= 0 && hidx < kStickyHandlesMax)
      ? InterlockedCompareExchange(&g_hdl_max_off[hidx], 0, 0) : 0;
   const size_t h_max_off = ((size_t)H.max_off > (size_t)dyn_max) ? (size_t)H.max_off : (size_t)dyn_max;
   const size_t local_max = (h_max_off > (size_t)region_offset) ? (h_max_off - (size_t)region_offset) : 0;
   const bool no_cursor = (local_max <= (size_t)262144) ||
      (frame <= pub_frame + 4 && h_max_off <= (size_t)262144);
   // Complete 512 KB pre-lookahead bridge for both rt slots and a 64 KB post-fresh tail
   // after the first fresh matrix is found (4x tighter than 512 KB with zero missed writes).
   const size_t pre_lookahead = (size_t)524288;
   const size_t post_fresh_tail = (size_t)65536;
   size_t start = start_align;
   size_t end = reg_sz;
   if (no_cursor)
   {
      const size_t min_cap = (size_t)262144;
      const size_t dyn_cap = (local_max + (size_t)131072 + (size_t)255) & ~(size_t)255;
      const size_t raw_cap = (min_cap > dyn_cap) ? min_cap : dyn_cap;
      end = (reg_sz < raw_cap) ? reg_sz : raw_cap;
      c->cursor = start_align;
   }
   else
   {
      start = (c->cursor < reg_sz) ? c->cursor : start_align;
      const size_t pre_end = start + pre_lookahead;
      end = (pre_end < reg_sz) ? pre_end : reg_sz;
   }

   bool seen_fresh = false;
   size_t cand_cursor = start;
   int written = 0;
   LONG64 local_already = 0;
   size_t off = start;
   for (; off + 64 <= end; off += 256)
   {
      _mm_prefetch(reinterpret_cast<const char*>(base + off + 1024), _MM_HINT_T0);
      float* m = reinterpret_cast<float*>(base + off);
      // 1-float prefilter (also rejects NaN via !(<=))
      const float m0 = m[0];
      if (!(m0 >= ref0_lo && m0 <= ref0_hi))
         continue;
      // 4-diagonal prefilter (diagonal elements are transpose-invariant)
      const float m5 = m[5];
      if (!(m5 >= ref5_lo && m5 <= ref5_hi))
         continue;
      const float m10 = m[10];
      if (!(m10 >= ref10_lo && m10 <= ref10_hi))
         continue;
      const float m15 = m[15];
      if (!(m15 >= ref15_lo && m15 <= ref15_hi))
         continue;
      // Already-shifted check first so ref+shift(frame) always rides breadcrumbs even when
      // |dy * ref[15]| exceeds ref_eps. Check preferred orientation then the other one; each
      // uses its own 2-element fast reject (transposed: 8,9; plain: 2,6).
      bool is_shifted = false;
      for (int t = pref_t; ; t = alt_t)
      {
         const int fi0 = t ? 8 : 2;
         const int fi1 = t ? 9 : 6;
         if (fabsf(m[fi0] - shifted[t][fi0]) <= shifted_tol[t][fi0] &&
             fabsf(m[fi1] - shifted[t][fi1]) <= shifted_tol[t][fi1])
         {
            bool all = true;
            for (int i = 0; i < 16; ++i)
            {
               if (i == fi0 || i == fi1)
                  continue;
               if (!(fabsf(m[i] - shifted[t][i]) <= shifted_tol[t][i]))
               {
                  all = false;
                  break;
               }
            }
            if (all)
            {
               is_shifted = true;
               break;
            }
         }
         if (t == alt_t)
            break;
      }
      if (is_shifted)
      {
         ++local_already;
         if (!no_cursor && !seen_fresh && local_already <= 24)
         {
            cand_cursor = off + 256;
            const size_t next_end = cand_cursor + pre_lookahead;
            if (next_end > end)
               end = (next_end < reg_sz) ? next_end : reg_sz;
         }
         continue;
      }
      // No-division unjittered prefilter ahead of the 16-float canonical compare; rejects stale
      // VP + shift(N-k) matrices in ~3 cycles instead of two StickyCanonDelta calls.
      auto is_unjit_fast = [](const float* mm, bool t) -> bool {
         const float l3sq = t
            ? (mm[12] * mm[12] + mm[13] * mm[13] + mm[14] * mm[14])
            : (mm[3] * mm[3] + mm[7] * mm[7] + mm[11] * mm[11]);
         if (l3sq < 0.5f)
            return true;
         const float dx_dot = t
            ? (mm[0] * mm[12] + mm[1] * mm[13] + mm[2] * mm[14])
            : (mm[0] * mm[3] + mm[4] * mm[7] + mm[8] * mm[11]);
         const float dy_dot = t
            ? (mm[4] * mm[12] + mm[5] * mm[13] + mm[6] * mm[14])
            : (mm[1] * mm[3] + mm[5] * mm[7] + mm[9] * mm[11]);
         const float lim = 1e-5f * l3sq;
         return (fabsf(dx_dot) < lim) && (fabsf(dy_dot) < lim);
      };
      float dref = 1.0f;
      int use_t = pref_t;
      bool matched = false;
      if (is_unjit_fast(m, pref_t != 0))
      {
         dref = StickyCanonDelta(ref, m, pref_t != 0);
         if (dref <= ref_eps)
         {
            matched = true;
            use_t = pref_t;
         }
      }
      if (!matched && is_unjit_fast(m, alt_t != 0))
      {
         dref = StickyCanonDelta(ref, m, alt_t != 0);
         if (dref <= ref_eps)
         {
            matched = true;
            use_t = alt_t;
         }
      }
      if (!matched)
         continue;
      // Matched only unjittered canonicals, so the fresh check has already passed.
      {
         InterlockedIncrement64(&g_shit_covered);
         InterlockedIncrement(&g_shit_win_cov);
         InterlockedIncrement(&g_shit_frame_cov);
         InterlockedIncrement(&g_shit_wd[(dref <= 1e-5f) ? 0 : 1]);
         InterlockedIncrement(&g_shit_dw[(dref <= 1e-5f) ? 0 : 1]);
         memcpy(m, shifted[use_t], 64);
         ++written;
         InterlockedIncrement(&g_frame_geom_jit_writes[(uint32_t)frame & 15u]);
         InterlockedIncrement(&g_shit_frame_wr);
         InterlockedIncrement64(&g_shit_writes);
         InterlockedIncrement(&g_ref38_written);
         InterlockedIncrement(&g_shit_hdl_rt_wr[H.rt_slot & 3]);
         // Trigger overflow CB pool handle discovery before a known handle's writes reach the
         // last 384 KB of a >= 1 MB pool.
         const size_t abs_off_chk = (size_t)region_offset + off;
         if (hidx >= 0 && hidx < 63 && reg_sz >= (size_t)1048576 &&
             abs_off_chk >= reg_sz - (size_t)393216)
         {
            const LONG64 bit = (LONG64)(1ULL << hidx);
            if ((InterlockedCompareExchange64(&g_ovf_probed_mask, 0, 0) & bit) == 0)
            {
               InterlockedOr64(&g_ovf_probed_mask, bit);
               const LONG want_until = frame + 8;
               LONG cur_u = InterlockedCompareExchange(&g_ovf_watch_until, 0, 0);
               while (cur_u < want_until)
               {
                  const LONG prev_u = InterlockedCompareExchange(&g_ovf_watch_until, want_until, cur_u);
                  if (prev_u == cur_u)
                     break;
                  cur_u = prev_u;
               }
               InterlockedExchange(&g_ovf_last_trigger, frame);
            }
         }
         const bool first_fresh = !seen_fresh;
         seen_fresh = true;
         if (no_cursor)
         {
            if (off + (size_t)65536 >= end && end < reg_sz)
            {
               const size_t next_end = off + (size_t)131072;
               end = (next_end < reg_sz) ? next_end : reg_sz;
            }
            const size_t abs_off = (size_t)region_offset + off;
            if (hidx >= 0 && hidx < kStickyHandlesMax && abs_off <= (size_t)0x7FFFFFFFull)
            {
               LONG cur_max = InterlockedCompareExchange(&g_hdl_max_off[hidx], 0, 0);
               while ((LONG)abs_off > cur_max)
               {
                  const LONG prev_max = InterlockedCompareExchange(&g_hdl_max_off[hidx], (LONG)abs_off, cur_max);
                  if (prev_max == cur_max)
                     break;
                  cur_max = prev_max;
               }
            }
         }
         else
         {
            // Tighten the window to the post-fresh tail once the first fresh matrix is found,
            // and only extend forward for subsequent fresh writes of the same Unmap batch.
            const size_t want_end = off + 256 + post_fresh_tail;
            const size_t clamped = (want_end < reg_sz) ? want_end : reg_sz;
            if (first_fresh)
               end = clamped;
            else if (clamped > end)
               end = clamped;
         }
      }
   }
   if (local_already > 0)
   {
      InterlockedAdd64(&g_shit_covered, local_already);
      InterlockedExchangeAdd(&g_shit_win_cov, (LONG)local_already);
      InterlockedExchangeAdd(&g_shit_frame_cov, (LONG)local_already);
      InterlockedAdd64(&g_shit_already, local_already);
   }
   if (!no_cursor && seen_fresh)
      c->cursor = cand_cursor;
   return written;
}
static void OnDigimonUnmapBufferRegion(reshade::api::device* device, reshade::api::resource resource)
{
   (void)device;
   BigBufferMap* map = nullptr;
   for (int i = 0; i < 8; ++i)
   {
      if (g_big_maps[i].handle == resource.handle)
      {
         map = &g_big_maps[i];
         break;
      }
   }

   if (resource.handle != 0)
   {
      for (int i = 0; i < kTlMappedMax; ++i)
      {
         if (tl_mapped[i].handle != resource.handle)
            continue;
         void* bytes = tl_mapped[i].data;
         const uint64_t region_offset = tl_mapped[i].offset;
         const uint64_t region_size = tl_mapped[i].size;
         const bool write_discard = tl_mapped[i].write_discard;
         tl_mapped[i].data = nullptr;
         tl_mapped[i].write_discard = false;
         InterlockedIncrement(&g_bind_unmap_events);
         if (bytes != nullptr && region_size != 0)
         {
            const LONG frame = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
            const LONG bp_gen = g_bind_progress_gen;
            int slot = -1;
            for (int h = 0; h < 8; ++h)
               if (g_bind_progress[h].handle == resource.handle)
               {
                  slot = h;
                  break;
               }
            BindHandleProgress& prog = g_bind_progress[(slot >= 0) ? slot : 0];
            const bool fresh = (prog.handle != resource.handle || prog.frame != frame || prog.gen != bp_gen);
            if (fresh)
            {
               prog.handle = resource.handle;
               prog.frame = frame;
               prog.gen = bp_gen;
               prog.total = 0;
               prog.written = 0;
               for (int b = 0; b < g_scene_bind_count; ++b)
                  if (g_scene_binds[b].handle == resource.handle)
                  {
                     ++prog.total;
                     if (!g_scene_binds[b].mapseen)
                        g_scene_binds[b].mapseen = true;
                  }
            }

            // Sticky delivery (jitsticky=2): the live table is patched directly, and while it is
            // being built the ref38 sweep learns the entries. Runs on every map of the frame.
            if ((g_sticky_identify == 0 || StickyTableLive() != nullptr) && !JitterForcedOff())
            {
               StickyTable* live_tbl = StickyTableLive();
               if (live_tbl != nullptr && live_tbl->handle_count > 0)
               {
                  int hidx = StickyFindHandleIndex(live_tbl, resource.handle);
                  // 101: atomically promote a dynamically allocated overflow CB pool handle whose
                  // candidate was observed bound to a P42Selected(rt0) draw during the watch window.
                  if (hidx < 0 && region_size == 4194304ull &&
                      frame <= InterlockedCompareExchange(&g_ovf_watch_until, 0, 0) + 8 &&
                      InterlockedCompareExchange(&g_ovf_cand_count, 0, 0) > 0 &&
                      InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame)
                  {
                     OverflowHandleCand cand = {};
                     bool cand_hit = false;
                     const LONG cnt = InterlockedCompareExchange(&g_ovf_cand_count, 0, 0);
                     for (LONG ci = 0; ci < cnt && ci < kOverflowCandMax; ++ci)
                        if (g_ovf_cands[ci].handle == resource.handle)
                        {
                           cand = g_ovf_cands[ci];
                           cand_hit = true;
                           break;
                        }
                     if (cand_hit)
                     {
                        float ref[16];
                        float sdx = 0.0f, sdy = 0.0f;
                        if (g_taa_cb_len >= kRefWindow + 16 && SnapshotJitRef(ref) &&
                            ComputeFrameMatJitDelta(frame, &sdx, &sdy))
                        {
                           const float ref_eps = (float)g_ref_match_x1e6 * 1e-6f;
                           const float ax = fabsf(sdx) * 1.5f + 0.001f;
                           const float ay = fabsf(sdy) * 1.5f + 0.001f;
                           const float diag_tol_x = (ax > 0.002f) ? ax : 0.002f;
                           const float diag_tol_y = (ay > 0.002f) ? ay : 0.002f;
                           const float r0 = ref[0], r5 = ref[5], r10 = ref[10], r15 = ref[15];
                           const float r0_tol = diag_tol_x * ((fabsf(r0) > 1.0f) ? fabsf(r0) : 1.0f);
                           const float r5_tol = diag_tol_y * ((fabsf(r5) > 1.0f) ? fabsf(r5) : 1.0f);
                           const float r10_tol = 0.002f * ((fabsf(r10) > 1.0f) ? fabsf(r10) : 1.0f);
                           const float r15_tol = 0.002f * ((fabsf(r15) > 1.0f) ? fabsf(r15) : 1.0f);
                           const size_t start_align = (size_t)(((region_offset + 255ull) & ~255ull) - region_offset);
                           const size_t reg_sz = (size_t)region_size;
                           const size_t scan_end = (reg_sz < (size_t)1048576) ? reg_sz : (size_t)1048576;
                           const uint8_t* ubytes = reinterpret_cast<const uint8_t*>(bytes);
                           int tr0_hits = 0, tr1_hits = 0;
                           for (size_t off = start_align; off + 64 <= scan_end &&
                                tr0_hits < 2 && tr1_hits < 2; off += 256)
                           {
                              const float* m = reinterpret_cast<const float*>(ubytes + off);
                              if (!(fabsf(m[0] - r0) <= r0_tol))
                                 continue;
                              if (!(fabsf(m[5] - r5) <= r5_tol) ||
                                  !(fabsf(m[10] - r10) <= r10_tol) ||
                                  !(fabsf(m[15] - r15) <= r15_tol))
                                 continue;
                              if (StickyShiftCached(m, frame, sdx, sdy))
                                 continue;
                              for (int t = 0; t < 2; ++t)
                              {
                                 const bool tr = (t != 0);
                                 if (StickyCanonDelta(ref, m, tr) > ref_eps)
                                    continue;
                                 float can[16];
                                 for (int r = 0; r < 4; ++r)
                                    for (int col = 0; col < 4; ++col)
                                       can[r * 4 + col] = tr ? m[col * 4 + r] : m[r * 4 + col];
                                 float ux = 0.0f, uy = 0.0f;
                                 UnjitterViewProj(can, &ux, &uy);
                                 if (fabsf(ux) < 1e-5f && fabsf(uy) < 1e-5f)
                                 {
                                    if (tr)
                                       ++tr1_hits;
                                    else
                                       ++tr0_hits;
                                 }
                              }
                           }
                           if (tr0_hits > 0 || tr1_hits > 0)
                           {
                              while (InterlockedCompareExchange(&g_ovf_append_lock, 1, 0) != 0)
                                 YieldProcessor();
                              int new_idx = -1;
                              if (StickyFindHandleIndex(live_tbl, resource.handle) < 0 &&
                                  live_tbl->handle_count < kStickyHandlesMax)
                              {
                                 new_idx = (int)live_tbl->handle_count;
                                 StickyHandleInfo& nh = live_tbl->handles[new_idx];
                                 memset(&nh, 0, sizeof(nh));
                                 nh.handle = cand.handle;
                                 nh.rt0 = cand.rt0;
                                 nh.rt_slot = cand.rt_slot;
                                 nh.transposed = (tr1_hits > tr0_hits) ? 1 : 0;
                                 nh.max_off = 4194304u;
                                 InterlockedExchange(&g_hdl_max_off[new_idx], 4194304);
                                 InterlockedExchange(&g_hdl_logged_commit[new_idx], 0);
                                 MemoryBarrier();
                                 InterlockedIncrement(&live_tbl->handle_count);
                              }
                              MemoryBarrier();
                              InterlockedExchange(&g_ovf_append_lock, 0);
                              if (new_idx >= 0)
                              {
                                 // 105: remove the promoted handle from the candidate pool (swap-pop).
                                 while (InterlockedCompareExchange(&g_ovf_cand_lock, 1, 0) != 0)
                                    YieldProcessor();
                                 const LONG pcnt = InterlockedCompareExchange(&g_ovf_cand_count, 0, 0);
                                 const LONG pclamped = (pcnt < kOverflowCandMax) ? pcnt : kOverflowCandMax;
                                 for (LONG ci = 0; ci < pclamped; ++ci)
                                 {
                                    if (g_ovf_cands[ci].handle == cand.handle)
                                    {
                                       const LONG last = pclamped - 1;
                                       if (ci != last)
                                          g_ovf_cands[ci] = g_ovf_cands[last];
                                       InterlockedExchange(&g_ovf_cand_count, last);
                                       break;
                                    }
                                 }
                                 MemoryBarrier();
                                 InterlockedExchange(&g_ovf_cand_lock, 0);
                                 hidx = new_idx;
                              }
                           }
                        }
                     }
                  }
                  if (hidx >= 0)
                  {
                     InterlockedExchange(&g_shit_last_cov_frame, frame);
                     if (hidx < 63)
                        InterlockedOr64(&g_shit_hdl_seen, (LONG64)(1ULL << hidx));
                     const StickyHandleInfo& hi = live_tbl->handles[hidx];
                     // 102/110: overflow-promoted handles and secondary depth-bound passes (rt_slot >= 2) are
                     // delivery-only; never let them latch the global reference matrix (HandleRefreshRef).
                     const LONG base_hc = InterlockedCompareExchange(&g_ovf_base_handle_count, 0, 0);
                     if ((base_hc <= 0 || hidx < base_hc) && hi.rt_slot <= 1)
                        HandleRefreshRef((uint8_t*)bytes, region_offset, region_size, hi, frame, hidx);
                     float table_dx = 0.0f, table_dy = 0.0f;
                     const bool ref_latched = (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame);
                     if (ref_latched && ComputeFrameMatJitDelta(frame, &table_dx, &table_dy))
                        DeliverHandle((uint8_t*)bytes, region_offset, region_size,
                           hi, hidx, write_discard, frame, table_dx, table_dy);
                  }
               }
               else
               {
                  StickyTableRefreshRef((uint8_t*)bytes, region_offset, region_size, resource.handle, frame);
                  float table_dx = 0.0f, table_dy = 0.0f;
                  if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame &&
                      ComputeFrameMatJitDelta(frame, &table_dx, &table_dy))
                     StickyDeliverTable((uint8_t*)bytes, region_offset, region_size,
                        resource.handle, frame, table_dx, table_dy);
               }
            }

            // patch_every_map=true: the ref38 sweep learns the pass table while empty, then only
            // runs while a live table is absent or a rescan is open.
            {
               float dx = 0.0f, dy = 0.0f;
               if (ComputeFrameMatJitDelta(frame, &dx, &dy))
               {
                  if (g_p42_big_n == 0)
                     ProbeSceneCbRef40Window(bytes, region_offset, region_size, resource.handle);
                  if (StickyTableLive() == nullptr || g_shit_scanning != 0)
                     prog.written += PatchSceneCbRef38Window(bytes, region_offset, region_size,
                        resource.handle, dx, dy);
               }
            }
         }
         break;
      }
   }

   if (map == nullptr || map->handle == 0)
      return;
   map->data = nullptr;
}

static void StickyUpdateMotionGate(LONG current_frame)
{
   if (g_taa_cb_len >= kRefWindow + 16)
   {
      float cur[16];
      SnapshotJitRef(cur);   // 65: a torn read here would fake camera motion
      bool moved = false;
      if (g_jit_prev_valid != 0)
      {
         for (int i = 0; i < 16; ++i)
         {
            const float a = g_jit_prev_ref[i];
            const float b = cur[i];
            const float scale = (fabsf(a) > 1.0f) ? fabsf(a) : 1.0f;
            if (fabsf(a - b) > 1e-5f * scale)
            {
               moved = true;
               break;
            }
         }
      }
      memcpy(g_jit_prev_ref, cur, 64);
      InterlockedExchange(&g_jit_prev_valid, 1);
      if (IsValidViewProj(cur))
         RecordJitHist(cur);
      InterlockedIncrement(&g_sticky_samples);
      if (moved)
      {
         InterlockedIncrement(&g_sticky_moved_events);
         InterlockedExchange(&g_cam_moved_frame, current_frame);
      }
   }
}

static void StickyTick(LONG current_frame, LONG ending_ref_frame)
{
   const LONG frame = current_frame;
   const LONG ending_frame = frame - 1;

   // 93: Instant g_p42_big promotion. As soon as one 3D frame produces >= 100 p40 VP hits on
   // any RT, immediately promote every heavy RT (cnt >= max(30, max_cnt / 4)).
   if (g_p42_big_n == 0 && g_p40_hit_rt_n > 0)
   {
      uint64_t loc_rt[8] = {};
      LONG loc_cnt[8] = {};
      uint8_t loc_dsv[8] = {};
      int rn = 0;
      while (InterlockedCompareExchange(&g_p40_rt_lock, 1, 0) != 0)
         YieldProcessor();
      rn = (g_p40_hit_rt_n <= 8) ? g_p40_hit_rt_n : 8;
      for (int r = 0; r < rn; ++r)
      {
         loc_rt[r] = g_p40_hit_rt[r];
         loc_cnt[r] = g_p40_hit_rt_cnt[r];
         loc_dsv[r] = g_p40_hit_rt_dsv[r];
      }
      MemoryBarrier();
      InterlockedExchange(&g_p40_rt_lock, 0);

      LONG max_cnt = 0;
      for (int r = 0; r < rn; ++r)
         if (loc_cnt[r] > max_cnt)
            max_cnt = loc_cnt[r];
      if (max_cnt >= 100)
      {
         // Build 110: wait 4 frames so both Frame A & B ping-pong depth-bound passes are seen.
         if (++g_p40_warm_frames >= 4)
         {
            const LONG min_cnt = ((max_cnt / 4) > 30) ? (max_cnt / 4) : 30;
            int nb = 0;
            // Pass 1: heavy RTs FIRST (keep primary Z-prepass / main opaque at slots [0..1])
            for (int r = 0; r < rn && nb < 8; ++r)
               if (loc_cnt[r] >= min_cnt)
                  g_p42_big[nb++] = loc_rt[r];
            const int n_heavy = nb;
            // Pass 2: secondary depth-bound 3D RTs (transparent/glass/billboard/sky)
            for (int r = 0; r < rn && nb < 8; ++r)
               if (loc_cnt[r] < min_cnt && loc_dsv[r] != 0)
                  g_p42_big[nb++] = loc_rt[r];
            if (nb > 0)
            {
               MemoryBarrier();
               g_p42_big_n = nb;
               g_p40_warm_frames = 0;
               // 98: release the 600-frame identify cooldown right away so the next frame opens
               // sticky identify start instead of idling in sweep mode for ~12 s.
               if (StickyTableLive() == nullptr && g_sticky_identify == 0)
                  InterlockedExchange(&g_sticky_attempt_frame, frame - 600);
               if (g_p42_sel_n == 0)
               {
                  g_p42_rt = g_p42_big[0];
                  g_p42_sel[0] = g_p42_big[0];
                  g_p42_sel_n = 1;
               }
               StickyLog("SR: p42 instant-promoted big=%d heavy=%d max_cnt=%ld min_cnt=%ld rt0=%llX rt1=%llX f=%ld",
                  nb, n_heavy, (long)max_cnt, (long)min_cnt,
                  (unsigned long long)g_p42_big[0],
                  (unsigned long long)((nb > 1) ? g_p42_big[1] : 0ull),
                  (long)frame);
            }
         }
      }
   }

   // jitsticky=2: with a table published there is nothing to identify. Three things send it
   // back to the scan window - no entry covered for kStickyDeadFrames (the pool handles were
   // recycled), a miss rate above kStickyMissPct over one 240 frame window (the offsets moved
   // inside a live pool), or kStickyRescanFrames passing (fallback: a scene change that keeps
   // the handles alive would otherwise never be noticed).
   if (StickyTableLive() != nullptr)
   {
      // 52: split the window miss instead of only counting it. Walk the published table run by
      // run of handle and popcount the seen bits of the frame that just ended.
      {
         StickyTable* tp = StickyTableLive();
         if (tp->handle_count > 0)
         {
            const LONG64 seen_mask = InterlockedExchange64(&g_shit_hdl_seen, 0);
            const LONG64 prev_mask = InterlockedExchange64(&g_shit_hdl_seen_prev, seen_mask);
            const LONG64 combined = seen_mask | prev_mask;
            LONG h_gone = 0;
            for (LONG hi = 0; hi < tp->handle_count; ++hi)
               if (!(combined & (LONG64)(1ULL << hi)))
                  ++h_gone;
            InterlockedExchange(&g_shit_stale, 0);
            InterlockedExchange(&g_shit_handle_gone, h_gone);
            // 94: count refunc once per frame (instead of per unmap) when a live handle frame
            // ended without confirming g_sticky_ref_frame == ending_frame.
            if (seen_mask != 0 && !JitterForcedOff() &&
                ending_ref_frame != ending_frame)
               InterlockedIncrement(&g_shit_ref_unconfirmed);
         }
         else
         {
            const LONG tn = tp->n;
            LONG stale = 0;
            LONG gone = 0;
            LONG i = 0;
            while (i < tn)
            {
               LONG j = i + 1;
               while (j < tn && tp->e[j].handle == tp->e[i].handle)
                  ++j;
               LONG cov = 0;
               for (LONG k = i; k < j; ++k)
                  if ((g_shit_seen[k >> 5] | g_shit_seen_prev[k >> 5]) & (LONG)(1u << (k & 31)))
                     ++cov;
               if (cov == 0)
                  gone += j - i;
               else
                  stale += (j - i) - cov;
               i = j;
            }
            InterlockedExchange(&g_shit_stale, stale);
            InterlockedExchange(&g_shit_handle_gone, gone);
         }
      }
      LONG last_fc = 0;
      {
         const LONG fc = (LONG)InterlockedExchange(&g_shit_frame_cov, 0);
         last_fc = fc;
         InterlockedExchange(&g_shit_frame_miss, 0);
         InterlockedExchange(&g_shit_frame_wr, 0);
         LONG hdl_wrt[4] = {};
         for (int r = 0; r < 4; ++r)
            hdl_wrt[r] = InterlockedExchange(&g_shit_hdl_rt_wr[r], 0);
         const LONG hdl_wr_sum = hdl_wrt[0] + hdl_wrt[1] + hdl_wrt[2] + hdl_wrt[3];
         // 101: fallback overflow CB pool discovery trigger on per-pass write count skew.
         {
            const LONG w0 = hdl_wrt[0];
            const LONG w1 = hdl_wrt[1];
            const LONG wdiff = (w0 > w1) ? (w0 - w1) : (w1 - w0);
            const bool ovf_skew = ((w0 > 0 && w1 > 0 && wdiff >= 8) ||
               (w0 > 32 && w1 == 0) || (w1 > 32 && w0 == 0));
            const LONG pub_frame = InterlockedCompareExchange(&g_shit_pub_frame, 0, 0);
            StickyTable* live_ovf = StickyTableLive();
            const LONG hcnt_ovf = live_ovf ? live_ovf->handle_count : 0;
            const LONG ovf_cooldown = (w0 == 0 || w1 == 0 || wdiff >= 300) ? 12
               : ((hcnt_ovf >= 12) ? 120 : 30);
            if (ovf_skew && StickyTableLive() != nullptr && frame > pub_frame + 6 &&
                frame > InterlockedCompareExchange(&g_ovf_last_trigger, 0, 0) + ovf_cooldown)
            {
               const LONG want_until = frame + 6;
               LONG cur_u = InterlockedCompareExchange(&g_ovf_watch_until, 0, 0);
               while (cur_u < want_until)
               {
                  const LONG prev_u = InterlockedCompareExchange(&g_ovf_watch_until, want_until, cur_u);
                  if (prev_u == cur_u)
                     break;
                  cur_u = prev_u;
               }
               InterlockedExchange(&g_ovf_last_trigger, frame);
            }
         }
         // 105: record the ending frame's real VP from g_taa_cb into both history rings.
         {
            float cur_vp[16];
            bool have_vp = false;
            if (g_taa_cb_len >= kRefWindow + 16)
            {
               memcpy(cur_vp, &g_taa_cb[kRefWindow], sizeof(cur_vp));
               have_vp = IsValidViewProj(cur_vp);
            }
            const LONG w0 = hdl_wrt[0];
            const LONG w1 = hdl_wrt[1];
            const LONG wdiff = (w0 > w1) ? (w0 - w1) : (w1 - w0);
            const bool ref_unconfirmed = (ending_ref_frame != ending_frame);
            const bool abnormal = (hdl_wr_sum == 0) || (wdiff >= 30) || ref_unconfirmed;
            if (have_vp)
            {
               PushJitHist(cur_vp);
               if (abnormal)
                  PushBadVpHist(cur_vp);
            }
         }
         for (int s = 0; s < kShitSeenWords; ++s)
         {
            InterlockedExchange(&g_shit_wrote[s], 0);
            const LONG prev_seen = InterlockedExchange(&g_shit_seen[s], 0);
            InterlockedExchange(&g_shit_seen_prev[s], prev_seen);
         }
      }
      StickyTable* tp_chk = StickyTableLive();
      const bool handle_mode = (tp_chk != nullptr && tp_chk->handle_count > 0);
      // 6512298: a paused Digivice frame ends with no fresh coverage (last_fc == 0); only let
      // reason=3 rebuild when the reference was confirmed this frame or the frame covered anything.
      const bool scene_active = (ending_ref_frame == ending_frame) || (last_fc > 0);
      LONG reason = 0;
      if (frame - g_shit_last_cov_frame > kStickyDeadFrames)
         reason = 1;
      else if (frame - g_shit_pub_frame >= kStickyRescanFrames && scene_active)
         reason = 3;
      // Only this table's own deliveries count: the window counters are zeroed by the commit, so
      // the totals of the tables before it can no longer pin the ratio at 99.9% forever.
      if ((InterlockedIncrement(&g_shit_miss_tick) % 240) == 0)
      {
         const LONG cov = (LONG)InterlockedExchange(&g_shit_win_cov, 0);
         const LONG miss = (LONG)InterlockedExchange(&g_shit_win_miss, 0);
         // 93: in handle-level mode, handles no longer rely on fixed offsets so never trigger
         // false offset-miss rebuild reason=4.
         if (!handle_mode && reason == 0 && cov > 500 && (long long)miss * 100 > (long long)cov * kStickyMissPct)
            reason = 4;
         const LONG win_refunc = InterlockedExchange(&g_shit_ref_unconfirmed, 0);
         // If a premature p42 promotion left us stuck on a tiny (<=2 handle) table whose
         // reference stays unconfirmed across a full 240-frame window, reset p42 and rebuild
         // only when a rescan can actually start.
         if (handle_mode && reason == 0 && tp_chk->handle_count <= 2 && win_refunc >= 20 &&
             g_shit_scanning == 0 && frame >= g_shit_scan_cooldown &&
             InterlockedCompareExchange(&g_p42_rescan_reset, 0, 0) < 4)
         {
            InterlockedIncrement(&g_p42_rescan_reset);
            StickyLog("SR: p42 stale handle table (handles=%ld n=%ld refunc=%ld), resetting p42",
               (long)tp_chk->handle_count, (long)tp_chk->n, (long)win_refunc);
            ResetP42Selection();
            reason = 5;
         }
      }
      if (reason != 0 && g_shit_scanning == 0 && frame >= g_shit_scan_cooldown)
      {
         StickyLog("SR: sticky table rebuild reason=%ld cov=%lld miss=%lld stale=%ld gone=%ld f=%ld keep=1",
            (long)reason, (long long)g_shit_covered, (long long)g_shit_miss,
            (long)g_shit_stale, (long)g_shit_handle_gone, (long)frame);
         // 57: the table is NOT unpublished here. It keeps delivering while the sweep learns the
         // new addresses and only a successful commit swaps the pointer.
         while (InterlockedCompareExchange(&g_shit_scan_lock, 1, 0) != 0)
            YieldProcessor();
         InterlockedExchange(&g_shit_scan.n, 0);
         MemoryBarrier();
         InterlockedExchange(&g_shit_scan_lock, 0);
         InterlockedExchange(&g_shit_scanning, 1);
         InterlockedExchange(&g_sticky_attempt_frame, frame - 700);
         InterlockedExchange(&g_sticky_staged, 0);
         InterlockedExchange(&g_sticky_ident_frames, 0);
      }
      if (g_shit_scanning == 0)
         return;
   }

   if (frame < g_shit_scan_cooldown)
      return;

   if (g_sticky_identify != 0)
   {
      // jitsticky=2: the window closes once kStickyScanFrames frames produced hits, or at the
      // deadline. The scan is the expensive sweep, so it is kept as short as the record allows.
      LONG have = 0;
      LONG have_handles = 0;
      while (InterlockedCompareExchange(&g_shit_scan_lock, 1, 0) != 0)
         YieldProcessor();
      have = (g_shit_scan.n > kStickyTableMax) ? kStickyTableMax : g_shit_scan.n;
      {
         uint64_t seen[32];
         for (LONG ii = 0; ii < have; ++ii)
         {
            const uint64_t h = g_shit_scan.e[ii].handle;
            bool dup = false;
            for (LONG s = 0; s < have_handles; ++s)
               if (seen[s] == h)
               {
                  dup = true;
                  break;
               }
            if (!dup && have_handles < 32)
               seen[have_handles++] = h;
         }
      }
      MemoryBarrier();
      InterlockedExchange(&g_shit_scan_lock, 0);
      const LONG cur_binds = (LONG)g_scene_bind_count;
      if (cur_binds > g_ident_peak_binds)
         InterlockedExchange(&g_ident_peak_binds, cur_binds);
      const bool scan_truncated = (g_scan_trunc_frame == frame || g_scan_trunc_frame == frame - 1);
      if (have > 0)
         InterlockedIncrement(&g_sticky_ident_frames);
      const bool enough_clean = (have >= 8 && g_sticky_ident_frames >= kStickyScanFrames && !scan_truncated);
      const bool enough_trunc = (have >= 200 && have_handles >= 8 && g_sticky_ident_frames >= kStickyScanFrames) ||
                                (have >= 8 && g_sticky_ident_frames >= kStickyScanFrames * 3);
      const bool enough = enough_clean || enough_trunc;
      // 86: the per frame scan budget stops the sweep part way through the pool, so a
      // window that ran out of budget gets more frames instead of being judged on a
      // fraction of the pool. Two extensions, then the window closes and the retry
      // gate at the bottom of this function takes over as before.
      if (!enough && frame >= g_sticky_deadline && have < 8 && g_scan_budget_stop != 0 &&
          g_deadline_extended < 2)
      {
         InterlockedIncrement(&g_deadline_extended);
         InterlockedExchange(&g_sticky_deadline, frame + 240);
      }
      if (!enough && frame < g_sticky_deadline)
         return;
      // 57: whether this window replaced a table that is still published (a rescan) or was
      // the first identification of the session. Only the former is aborted after three
      // failures - the initial one has no table to fall back to and just retries.
      const bool had_live = (g_shit_scanning != 0);
      // b5967d4 C30: reject the premature commit when p42 promotion dropped every hit
      // (p42drop >= 16 with no handles or <= 2 handles) and immediately reset p42.
      const bool p42_stale_ident =
         g_ident_probe_p42drop >= 16 && g_p42_big_n > 0 &&
         (have == 0 || have_handles <= 2) &&
         InterlockedCompareExchange(&g_p42_rescan_reset, 0, 0) < 4;
      const LONG committed = p42_stale_ident ? 0 : StickyTableCommit(frame);
      if (committed > 0)
      {
         StickyTable* live_commit = StickyTableLive();
         // b5967d4 C30: only a healthy table (>2 handles) clears the p42 rescan counter.
         if (live_commit != nullptr && live_commit->handle_count > 2)
            InterlockedExchange(&g_p42_rescan_reset, 0);
         StickyLog("SR: sticky table committed n=%ld scan=%ld handles=%ld binds=%ld f=%ld",
            (long)committed, (long)have, (long)(live_commit ? live_commit->handle_count : 0),
            (long)g_ident_peak_binds, (long)frame);
         InterlockedExchange(&g_shit_scan_fail, 0);
      }
      else
      {
         if (p42_stale_ident)
         {
            InterlockedIncrement(&g_p42_rescan_reset);
            StickyLog("SR: p42 stale on ident (p42drop=%ld drop_rt=%llX big0=%llX big1=%llX have=%ld h=%ld), resetting p42",
               (long)g_ident_probe_p42drop,
               (unsigned long long)g_ident_probe_p42drop_rt,
               (unsigned long long)g_p42_big[0],
               (unsigned long long)((g_p42_big_n > 1) ? g_p42_big[1] : 0ull),
               (long)have, (long)have_handles);
            ResetP42Selection();
            if (!had_live)
               InterlockedExchange(&g_sticky_attempt_frame, frame - 600);
         }
         else
         {
            const LONG fails = had_live ? InterlockedIncrement(&g_shit_scan_fail) : 0;
            StickyLog("SR: sticky ident fail scan=%ld h=%ld binds=%d fails=%ld live=%ld p42drop=%ld f=%ld",
               (long)have, (long)have_handles, g_scene_bind_count,
               (long)fails, (long)(had_live ? 1 : 0),
               (long)g_ident_probe_p42drop, (long)frame);
            if (had_live && fails >= 3)
            {
               // 57: three windows in a row learned nothing. Stop sweeping, leave the old table
               // delivering and come back after kStickyRescanFrames.
               InterlockedExchange(&g_shit_scan_fail, 0);
               InterlockedExchange(&g_shit_scan_cooldown, frame + kStickyRescanFrames);
               InterlockedExchange(&g_sticky_attempt_frame, frame + kStickyRescanFrames);
            }
            else
               InterlockedExchange(&g_sticky_attempt_frame, frame);
         }
      }
      InterlockedExchange(&g_shit_scanning, 0);
      InterlockedExchange(&g_sticky_identify, 0);
      InterlockedExchange(&g_cam_readback_forced, 0);
      return;
   }

   if (frame - g_sticky_attempt_frame <= 600)
      return;
   // Do NOT wait for the pass table here. It is built by the unmap path out of
   // ProbeSceneCbRef40Window, which needs g_taa_cam_valid, which needs the camera readback,
   // which is only forced while this window is open: opening the window first unblocks all three.
   InterlockedExchange(&g_sticky_attempt_frame, frame);
   InterlockedExchange(&g_sticky_staged, 0);
   InterlockedExchange(&g_sticky_ident_frames, 0);
   while (InterlockedCompareExchange(&g_shit_scan_lock, 1, 0) != 0)
      YieldProcessor();
   InterlockedExchange(&g_shit_scan.n, 0);
   MemoryBarrier();
   InterlockedExchange(&g_shit_scan_lock, 0);
   IdentProbeReset();
   InterlockedExchange(&g_deadline_extended, 0);
   const LONG deadline = frame + (LONG)kStickyScanFrames * 6;
   InterlockedExchange(&g_sticky_deadline, deadline);
   InterlockedExchange(&g_sticky_identify, 1);
   {
      const bool live_ref_fresh = (StickyTableLive() != nullptr && g_taa_cb_len >= kRefWindow + 16 &&
         (frame - InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0)) <= 10);
      InterlockedExchange(&g_cam_readback_forced, live_ref_fresh ? 0 : 1);
   }
}

static void RegisterCameraJitterEvents()
{
   reshade::register_event<reshade::addon_event::map_buffer_region>(&OnDigimonMapBufferRegion);
   reshade::register_event<reshade::addon_event::unmap_buffer_region>(&OnDigimonUnmapBufferRegion);
}

static void UnregisterCameraJitterEvents()
{
   reshade::unregister_event<reshade::addon_event::map_buffer_region>(&OnDigimonMapBufferRegion);
   reshade::unregister_event<reshade::addon_event::unmap_buffer_region>(&OnDigimonUnmapBufferRegion);
}
