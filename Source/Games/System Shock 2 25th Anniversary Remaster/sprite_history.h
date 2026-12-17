#pragma once

// CPU side of the sprite / particle motion vectors: the game's "darkWorldObjectRenderer" batcher rebuilds one CPU vertex array per frame (world space
// position, uv, colour; stride 0x18) and uploads it once to a dynamic vertex buffer. This tracks who owns each vertex (bitmap sprites by object id and
// order, particle groups by the group and the slot of each quad) and, at the upload, computes a "previous world position" for every vertex into an array
// parallel to the batcher's. Particles are rewound with the game's own integrator, bitmaps use last frame's centre of the same (object id, order) key,
// and the corners of the camera facing quads are re-expressed from the current to the previous camera basis. It touches no D3D object, nothing here
// renders. "GetPrevPositions()" hands the array to the GPU side.
//
// Everything is found by signature in the game's main module (each must be unique in .text): a game update that moves or reshapes one disables ALL the
// hooks (with a warning in the log) instead of crashing. Memory of the game is only read through SEH guarded copies.
//
// Threading: all state is guarded by "Detail::mutex"; it is never held while calling the original game functions. The camera is read from the motion
// history's "DeviceState" (its own mutex, taken before ours is, never inside it), whose pointer arrives with "OnFramePresented()".
// ASSUMPTIONS (not detectable from here, verified only by the game's current build): the batcher is uploaded ONCE per frame (a second upload in a frame is
// logged once and its snapshot replaces the first), the hooks fire on the sim / render thread of the game and the GPU side runs after the upload of the same frame.
// "current_object" is thread_local and only meaningful for bitmaps added inside the object dispatch on the same thread.

#include <Windows.h>
#include <include/reshade.hpp>
#include "../../Core/hooks/Hooks.h" // ENABLE_SAFETYHOOK and SafetyHook

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "motion_history.h"
#include "pe_scan.h"

namespace SS2SpriteHistory
{
   // Published at every present, so the MCP reads a finished frame's numbers
   inline uint32_t g_vertices_last_frame = 0;
   inline uint32_t g_bitmaps_last_frame = 0;
   inline uint32_t g_bitmaps_history_last_frame = 0;
   inline uint32_t g_groups_last_frame = 0;
   inline uint32_t g_particles_last_frame = 0;
   inline uint32_t g_relaunched_last_frame = 0;
   inline uint32_t g_fit_bad_last_frame = 0;
   inline uint32_t g_outliers_last_frame = 0;
   inline uint32_t g_gt_samples_last_frame = 0; // DEVELOPMENT ground truth: our computed previous centre vs last frame's recorded one, in 1/1000 world units
   inline uint32_t g_gt_mean_milli_last_frame = 0;
   inline uint32_t g_gt_max_milli_last_frame = 0;
   inline uint32_t g_hooks_installed = 0; // Expected 7: upload, object dispatch, bitmap add, group begin, type 5 list, update, launch
   // DEVELOPMENT only (ignored in release): the per particle diagnostics and the ground truth comparison ("gt_*" counters, the "[SS2 Particle Diag]" log). Off by default: they cost a map insert per particle.
   inline bool g_diagnostics = false;

#if ENABLE_SAFETYHOOK

   namespace Detail
   {
      constexpr uint32_t kMaxVertices = 1000000;
      constexpr uint32_t kMaxQuads = kMaxVertices / 4;
      constexpr uint32_t kVertexStride = 0x18;
      constexpr double kFitTolerance = 0.05; // World units: the largest rigid fit residual of a group that is trusted
      constexpr int32_t kRenderTypeIndexed = 5; // The type whose quads are listed by the handler (depth sorted)

      constexpr int64_t kMaxGroupAgeFrames = 60;   // Cross frame group records not touched for this long are purged
      constexpr float kMaxRewindSeconds = 0.25f;   // A larger accumulated dt is not rewound (a hitch, or a gap in the group's history)
      constexpr double kStaticTolerance = 0.002;   // World units: last frame's emitter transform still explains every quad this well, so the fit is skipped (float precision of the positions is well below it)

      using Vec3 = std::array<float, 3>;
      using GroupKey = std::pair<uintptr_t, int32_t>; // Group, object id

      struct GroupKeyHash
      {
         size_t operator()(const GroupKey& key) const noexcept { return std::hash<uint64_t>()(static_cast<uint64_t>(key.first) * 0x9E3779B97F4A7C15ull ^ static_cast<uint64_t>(static_cast<uint32_t>(key.second))); }
      };

      // A bitmap sprite's history key: (object id, order within the object in the frame)
      inline uint64_t BitmapKey(int32_t object, uint32_t order) { return (static_cast<uint64_t>(static_cast<uint32_t>(object)) << 32) | order; }

      // A set of slot indices as a bitset (the slots launched since the previous Begin)
      struct SlotSet
      {
         std::vector<uint64_t> words;
         void Insert(uint32_t slot)
         {
            const size_t word = slot >> 6;
            if (word >= words.size())
               words.resize(word + 1, 0);
            words[word] |= 1ull << (slot & 63);
         }
         bool Contains(uint32_t slot) const
         {
            const size_t word = slot >> 6;
            return word < words.size() && (words[word] & (1ull << (slot & 63))) != 0;
         }
      };

      // The emitter's rigid transform: world = R * local + t (R row major)
      struct Rigid
      {
         double r[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
         double t[3] = {0, 0, 0};
      };

      struct BitmapRecord
      {
         uint32_t start;
         int32_t object;
         uint32_t order;
      };

      struct GroupRecord
      {
         uintptr_t group;
         int32_t object;
         uint32_t start;
         uint32_t quads;
         int32_t render_type;
         int32_t motion;
         // The state of the slots when the quads were written (at Begin), what the fit and the rewind use. The simulation runs after Begin within the frame.
         int32_t live = 0;
         float gravity[3] = {};
         std::vector<float> pos, vel;
         double dt_sum = 0.0;              // Sum of the ParticleUpdate dt between the previous Begin of this group and this one (0 if the previous Begin was not last frame)
         SlotSet relaunched;               // The slots launched between the previous Begin and this one
         int32_t prev_live = 0;            // The live count at the previous Begin (slots from it on are new particles), 0 if never seen or not seen last frame
      };

      // What ParticleUpdate / LaunchParticle did to a group since its last Begin (consumed there)
      struct Accum
      {
         double dt_sum = 0.0;
         SlotSet relaunched;
         int64_t last_touched = 0; // Frame of the last update or launch (purged when old)
      };

      // The live count of a group at its last Begin, and the frame of that Begin
      struct BeginInfo
      {
         int32_t live = 0;
         int64_t frame = -1000000;
      };

      // The camera basis of a pass: rows 4-6 .xyz of the "RenderView"
      struct Basis
      {
         bool valid = false;
         float r[3][3] = {};
      };

      struct Counters
      {
         uint32_t vertices = 0, bitmaps = 0, bitmaps_history = 0, groups = 0, particles = 0, relaunched = 0, fit_bad = 0, outliers = 0, gt_samples = 0;
         double gt_sum = 0.0, gt_max = 0.0;
      };

      // What the group's fields hold when the snapshot reads them (POD, read by SEH guarded copies)
      struct GroupData
      {
         uintptr_t positions;
         uintptr_t velocities;
         int32_t live;
         float gravity[3];
      };

      inline std::mutex mutex;
      inline std::atomic<uintptr_t> batcher = 0; // The "darkWorldObjectRendererLocal", learned at its first upload
      inline std::atomic<SS2MotionHistory::DeviceState*> camera_source = nullptr;
      inline thread_local int32_t current_object = -1; // The object the engine is dispatching on this thread
      inline uint32_t frame = 0;
      // Demand driven: the history is only built while the GPU side asked for it within the last "kWantedGraceFrames" frames (set by "NoteWanted()", which the sprite MV draw calls before "GetPrevPositions()").
      // Lock free: the hooks (game threads) and the render thread both read it.
      inline constexpr int64_t kWantedGraceFrames = 120;
      inline std::atomic<int64_t> frame_atomic = 0;                  // Mirror of "frame" for the lock free check
      inline std::atomic<int64_t> last_wanted_frame = -1000000;      // Never wanted
      inline std::atomic<bool> upload_skipped_inactive = false;      // This frame's upload was skipped (not wanted yet): the history built so far is incomplete
      inline bool IsActive() { return frame_atomic.load(std::memory_order_relaxed) - last_wanted_frame.load(std::memory_order_relaxed) <= kWantedGraceFrames; }

      // This frame's records, reset at present
      inline std::vector<BitmapRecord> bitmaps;
      inline std::unordered_map<int32_t, uint32_t> bitmap_orders;
      inline std::vector<GroupRecord> groups;
      inline std::unordered_map<uintptr_t, std::vector<int32_t>> group_lists; // Type 5: the slot of each quad
      // Emptied vectors of the previous frames' group records and lists, kept with their capacity so the hooks don't allocate per group per frame (all under "mutex")
      constexpr size_t kMaxPooledVectors = 256;
      inline std::vector<std::vector<float>> float_pool;
      inline std::vector<std::vector<int32_t>> slot_pool;
      template <typename T>
      inline std::vector<T> TakePooled(std::vector<std::vector<T>>& pool)
      {
         if (pool.empty())
            return {};
         std::vector<T> out = std::move(pool.back());
         pool.pop_back();
         out.clear();
         return out;
      }
      template <typename T>
      inline void ReturnPooled(std::vector<std::vector<T>>& pool, std::vector<T>&& v)
      {
         if (v.capacity() != 0 && pool.size() < kMaxPooledVectors)
            pool.push_back(std::move(v));
      }
      // Across frames: simulation since the group's last Begin, and the live count (and frame) of that Begin
      inline std::unordered_map<uintptr_t, Accum> accums;
      inline std::unordered_map<uintptr_t, BeginInfo> begin_info;
      // History across frames
      inline std::unordered_map<uint64_t, Vec3> centres_current, centres_previous;                       // Bitmap centres by "BitmapKey(object id, order)"
      inline std::unordered_map<GroupKey, Rigid, GroupKeyHash> rigids_current, rigids_previous;           // Particle emitter transforms by (group, object id)
      // The output
      inline std::vector<float> prev_xyz;
      inline uint32_t prev_count = 0;
      inline uint32_t snapshot_frame = 0xFFFFFFFF; // The frame "prev_xyz" belongs to
      inline bool snapshot_done = false;
      inline uint32_t uploads_this_frame = 0;
      inline Counters counters;
      // Scratch, kept to avoid allocating every frame
      inline std::vector<float> current_xyz;
#if DEVELOPMENT
      // Ground truth: last frame's world quad centre of every (group, slot) and the live count of every group
      inline std::map<std::pair<uintptr_t, uint32_t>, Vec3> gt_current, gt_previous;
      inline std::unordered_map<uintptr_t, int32_t> live_current, live_previous;
#endif

      inline safetyhook::MidHook upload_hook, list_hook, update_hook, launch_hook;
      inline safetyhook::InlineHook dispatch_hook, bitmap_hook, begin_hook;

      // The reads below touch the game's memory, so they are in functions of their own with no C++ objects (required by __try)
      using SS2PEScan::SafeCopy;
      using SS2PEScan::SafeReadU32;

      inline bool SafeReadGroupHeader(uintptr_t group, uint32_t& start, int32_t& quads, int32_t& render_type, int32_t& motion)
      {
         __try
         {
            start = *reinterpret_cast<const uint32_t*>(group + 0x150);
            quads = *reinterpret_cast<const int32_t*>(group + 0x68);
            render_type = *reinterpret_cast<const int32_t*>(group + 0x4C);
            motion = *reinterpret_cast<const int32_t*>(group + 0x50);
            return true;
         }
         __except (EXCEPTION_EXECUTE_HANDLER)
         {
            return false;
         }
      }

      inline bool SafeReadGroupData(uintptr_t group, GroupData& out)
      {
         __try
         {
            out.positions = *reinterpret_cast<const uintptr_t*>(group + 0x70);
            out.velocities = *reinterpret_cast<const uintptr_t*>(group + 0x78);
            out.live = *reinterpret_cast<const int32_t*>(group + 0x68);
            out.gravity[0] = *reinterpret_cast<const float*>(group + 0xB4);
            out.gravity[1] = *reinterpret_cast<const float*>(group + 0xB8);
            out.gravity[2] = *reinterpret_cast<const float*>(group + 0xBC);
            return true;
         }
         __except (EXCEPTION_EXECUTE_HANDLER)
         {
            return false;
         }
      }

      inline void Log(reshade::log::level level, const std::string& text)
      {
         reshade::log::message(level, ("[SS2 Sprite History] " + text).c_str());
      }

      inline Basis BasisOf(const SS2MotionHistory::Camera& camera)
      {
         Basis basis;
         basis.valid = camera.valid;
         for (int row = 0; row < 3; row++)
            for (int column = 0; column < 3; column++)
               basis.r[row][column] = camera.rows[4 + row][column];
         return basis;
      }

      // The camera of the world pass (the same choice as the motion fill): this frame's, and last frame's
      inline void ReadBases(Basis& current, Basis& previous)
      {
         SS2MotionHistory::DeviceState* const state = camera_source.load();
         if (state == nullptr)
            return;
         SS2MotionHistory::Camera camera_current, camera_previous;
         {
            // The per frame cameras (read at the first world draw and its value of last frame) come first: they are refreshed every frame, whereas a pass camera is only
            // recorded by a pass that drew an eligible model or sprite (it can be several frames old, MV-3). The pass cameras are the fallback.
            const std::lock_guard lock(state->mutex);
            camera_current = state->current_camera.valid ? state->current_camera : state->pass_current[0];
            camera_previous = state->previous_camera.valid ? state->previous_camera : state->pass_previous[0];
         }
         current = BasisOf(camera_current);
         previous = BasisOf(camera_previous);
      }

      // A camera facing offset (world) seen from the current camera, as it would be in the world seen from the previous one
      inline Vec3 PrevOffset(const Basis& current, const Basis& previous, const Vec3& o)
      {
         if (!current.valid || !previous.valid)
            return o;
         float v[3];
         for (int i = 0; i < 3; i++)
            v[i] = o[0] * current.r[0][i] + o[1] * current.r[1][i] + o[2] * current.r[2][i]; // Row vector times the view rotation
         Vec3 result;
         for (int i = 0; i < 3; i++)
            result[i] = v[0] * previous.r[i][0] + v[1] * previous.r[i][1] + v[2] * previous.r[i][2]; // The transpose of the previous one (orthonormal)
         return result;
      }

      inline Vec3 QuadCentre(const std::vector<float>& xyz, uint32_t start)
      {
         Vec3 centre = {0.f, 0.f, 0.f};
         for (uint32_t i = 0; i < 4; i++)
            for (int c = 0; c < 3; c++)
               centre[c] += xyz[(static_cast<size_t>(start) + i) * 3 + c] * 0.25f;
         return centre;
      }

      // The prev positions of the 4 vertices of a quad (the current positions are in "current_xyz")
      inline void EmitQuad(std::vector<float>& out, const std::vector<float>& current_xyz, uint32_t start, const Vec3& centre, const Vec3& prev_centre, const Basis& current_basis, const Basis& previous_basis)
      {
         for (uint32_t i = 0; i < 4; i++)
         {
            const size_t index = (static_cast<size_t>(start) + i) * 3;
            const Vec3 offset = {current_xyz[index] - centre[0], current_xyz[index + 1] - centre[1], current_xyz[index + 2] - centre[2]};
            const Vec3 prev_offset = PrevOffset(current_basis, previous_basis, offset);
            for (int c = 0; c < 3; c++)
               out[index + c] = prev_centre[c] + prev_offset[c];
         }
      }

      struct Quad
      {
         uint32_t start;
         int64_t slot;
         Vec3 centre, local_prev, local;
      };

      inline std::vector<uint8_t> outlier_flags;
      inline std::vector<uint32_t> inlier_indices;
      inline std::vector<Quad> quad_scratch;

      inline Vec3 ApplyRigid(const Rigid& m, const Vec3& v)
      {
         Vec3 out;
         for (int i = 0; i < 3; i++)
            out[i] = static_cast<float>(m.r[i * 3] * v[0] + m.r[i * 3 + 1] * v[1] + m.r[i * 3 + 2] * v[2] + m.t[i]);
         return out;
      }

      // Cyclic Jacobi eigen decomposition of a symmetric NxN matrix (a, row major, destroyed): eigenvalues in "w", eigenvectors as the columns of "v"
      template <int N>
      inline void JacobiEigen(double (&a)[N * N], double (&w)[N], double (&v)[N * N])
      {
         for (int i = 0; i < N * N; i++)
            v[i] = (i % (N + 1)) == 0 ? 1.0 : 0.0;
         for (int sweep = 0; sweep < 64; sweep++)
         {
            double off = 0.0;
            for (int p = 0; p < N; p++)
               for (int q = p + 1; q < N; q++)
                  off += a[p * N + q] * a[p * N + q];
            if (off < 1e-30)
               break;
            for (int p = 0; p < N; p++)
            {
               for (int q = p + 1; q < N; q++)
               {
                  const double apq = a[p * N + q];
                  if (std::fabs(apq) < 1e-300)
                     continue;
                  const double theta = (a[q * N + q] - a[p * N + p]) / (2.0 * apq);
                  const double tan_t = (theta >= 0.0 ? 1.0 : -1.0) / (std::fabs(theta) + std::sqrt(theta * theta + 1.0));
                  const double c = 1.0 / std::sqrt(tan_t * tan_t + 1.0);
                  const double s = tan_t * c;
                  for (int k = 0; k < N; k++) // Columns p and q
                  {
                     const double akp = a[k * N + p], akq = a[k * N + q];
                     a[k * N + p] = c * akp - s * akq;
                     a[k * N + q] = s * akp + c * akq;
                  }
                  for (int k = 0; k < N; k++) // Rows p and q
                  {
                     const double apk = a[p * N + k], aqk = a[q * N + k];
                     a[p * N + k] = c * apk - s * aqk;
                     a[q * N + k] = s * apk + c * aqk;
                  }
                  for (int k = 0; k < N; k++)
                  {
                     const double vkp = v[k * N + p], vkq = v[k * N + q];
                     v[k * N + p] = c * vkp - s * vkq;
                     v[k * N + q] = s * vkp + c * vkq;
                  }
               }
            }
         }
         for (int i = 0; i < N; i++)
            w[i] = a[i * N + i];
      }

      // The middle eigenvalue of a symmetric 3x3 matrix (row major), closed form (the trigonometric solution): all that the collinearity test needs
      inline double MiddleEigenvalue3(const double (&a)[9])
      {
         const double q = (a[0] + a[4] + a[8]) / 3.0;
         const double off = a[1] * a[1] + a[2] * a[2] + a[5] * a[5];
         const double p2 = (a[0] - q) * (a[0] - q) + (a[4] - q) * (a[4] - q) + (a[8] - q) * (a[8] - q) + 2.0 * off;
         if (!(p2 > 0.0))
            return q; // Multiple of the identity (or all zero)
         const double p = std::sqrt(p2 / 6.0);
         double b[9];
         for (int i = 0; i < 9; i++)
            b[i] = (a[i] - ((i % 4) == 0 ? q : 0.0)) / p; // (A - qI) / p
         const double det = b[0] * (b[4] * b[8] - b[5] * b[7]) - b[1] * (b[3] * b[8] - b[5] * b[6]) + b[2] * (b[3] * b[7] - b[4] * b[6]);
         const double phi = std::acos((std::clamp)(det * 0.5, -1.0, 1.0)) / 3.0;
         const double largest = q + 2.0 * p * std::cos(phi);
         const double smallest = q + 2.0 * p * std::cos(phi + 2.0 * 3.14159265358979323846 / 3.0);
         return 3.0 * q - largest - smallest;
      }

      // Least squares rigid fit local -> centre over the quads (Horn's quaternion method: always a proper rotation, det = +1), all of them or only "indices" of them.
      // False when there are fewer than 3 quads or the centred local cloud is (nearly) collinear (middle singular value <= 1e-4).
      // "residual" is the largest distance between R * local + t and the quad centre.
      inline bool FitRigid(const std::vector<Quad>& all_quads, const std::vector<uint32_t>* indices, Rigid& out, double& residual)
      {
         const size_t n = indices != nullptr ? indices->size() : all_quads.size();
         if (n < 3)
            return false;
         const auto quad_at = [&](size_t k) -> const Quad& { return all_quads[indices != nullptr ? (*indices)[k] : k]; };
         double pc[3] = {}, cc[3] = {};
         for (size_t k = 0; k < n; k++)
         {
            const Quad& q = quad_at(k);
            for (int c = 0; c < 3; c++)
            {
               pc[c] += q.local[c];
               cc[c] += q.centre[c];
            }
         }
         for (int c = 0; c < 3; c++)
         {
            pc[c] /= static_cast<double>(n);
            cc[c] /= static_cast<double>(n);
         }
         double s[9] = {};    // sum (p - pc) (c - cc)^T
         double cov[9] = {};  // sum (p - pc) (p - pc)^T
         for (size_t k = 0; k < n; k++)
         {
            const Quad& q = quad_at(k);
            double p[3], c[3];
            for (int i = 0; i < 3; i++)
            {
               p[i] = q.local[i] - pc[i];
               c[i] = q.centre[i] - cc[i];
            }
            for (int i = 0; i < 3; i++)
               for (int j = 0; j < 3; j++)
               {
                  s[i * 3 + j] += p[i] * c[j];
                  cov[i * 3 + j] += p[i] * p[j];
               }
         }
         {
            // The middle eigenvalue: a planar cloud (e.g. a flat launch area) still fixes the rotation, only a collinear one doesn't
            const double middle = MiddleEigenvalue3(cov);
            if (!(middle > 0.0) || std::sqrt(middle) <= 1e-4)
               return false;
         }
         const double sxx = s[0], sxy = s[1], sxz = s[2], syx = s[3], syy = s[4], syz = s[5], szx = s[6], szy = s[7], szz = s[8];
         double nm[16] = {sxx + syy + szz, syz - szy,        szx - sxz,         sxy - syx,
                          syz - szy,       sxx - syy - szz,  sxy + syx,         szx + sxz,
                          szx - sxz,       sxy + syx,       -sxx + syy - szz,   syz + szy,
                          sxy - syx,       szx + sxz,        syz + szy,        -sxx - syy + szz};
         double w[4], v[16];
         JacobiEigen<4>(nm, w, v);
         int best = 0;
         for (int i = 1; i < 4; i++)
            if (w[i] > w[best])
               best = i;
         double q0 = v[0 * 4 + best], q1 = v[1 * 4 + best], q2 = v[2 * 4 + best], q3 = v[3 * 4 + best];
         const double norm = std::sqrt(q0 * q0 + q1 * q1 + q2 * q2 + q3 * q3);
         if (!(norm > 0.0) || !std::isfinite(norm))
            return false;
         q0 /= norm;
         q1 /= norm;
         q2 /= norm;
         q3 /= norm;
         Rigid m;
         m.r[0] = q0 * q0 + q1 * q1 - q2 * q2 - q3 * q3;
         m.r[1] = 2.0 * (q1 * q2 - q0 * q3);
         m.r[2] = 2.0 * (q1 * q3 + q0 * q2);
         m.r[3] = 2.0 * (q1 * q2 + q0 * q3);
         m.r[4] = q0 * q0 - q1 * q1 + q2 * q2 - q3 * q3;
         m.r[5] = 2.0 * (q2 * q3 - q0 * q1);
         m.r[6] = 2.0 * (q1 * q3 - q0 * q2);
         m.r[7] = 2.0 * (q2 * q3 + q0 * q1);
         m.r[8] = q0 * q0 - q1 * q1 - q2 * q2 + q3 * q3;
         for (int i = 0; i < 3; i++)
            m.t[i] = cc[i] - (m.r[i * 3] * pc[0] + m.r[i * 3 + 1] * pc[1] + m.r[i * 3 + 2] * pc[2]);
         double max_residual = 0.0;
         for (size_t k = 0; k < n; k++)
         {
            const Quad& q = quad_at(k);
            double sum = 0.0;
            for (int i = 0; i < 3; i++)
            {
               const double d = m.r[i * 3] * q.local[0] + m.r[i * 3 + 1] * q.local[1] + m.r[i * 3 + 2] * q.local[2] + m.t[i] - q.centre[i];
               sum += d * d;
            }
            max_residual = (std::max)(max_residual, std::sqrt(sum));
         }
         if (!std::isfinite(max_residual))
            return false;
         out = m;
         residual = max_residual;
         return true;
      }

      // The largest distance between "m" applied to the local position and the quad centre, over all quads
      inline double MaxResidual(const Rigid& m, const std::vector<Quad>& quads)
      {
         double max_residual = 0.0;
         for (const Quad& q : quads)
         {
            const Vec3 fitted = ApplyRigid(m, q.local);
            double d2 = 0.0;
            for (int c = 0; c < 3; c++)
            {
               const double d = static_cast<double>(fitted[c]) - q.centre[c];
               d2 += d * d;
            }
            max_residual = (std::max)(max_residual, std::sqrt(d2));
         }
         return max_residual;
      }

#if DEVELOPMENT
      // The rotation angle of R in degrees
      inline double RotationDegrees(const Rigid& m)
      {
         const double trace = m.r[0] + m.r[4] + m.r[8];
         return std::acos((std::clamp)((trace - 1.0) * 0.5, -1.0, 1.0)) * (180.0 / 3.14159265358979323846);
      }

      struct GroupDiag
      {
         int32_t render_type, motion, launch, live;
         uint8_t byte_f1;
      };

      inline bool SafeReadGroupDiag(uintptr_t group, GroupDiag& out)
      {
         __try
         {
            out.render_type = *reinterpret_cast<const int32_t*>(group + 0x4C);
            out.motion = *reinterpret_cast<const int32_t*>(group + 0x50);
            out.launch = *reinterpret_cast<const int32_t*>(group + 0x54);
            out.byte_f1 = *reinterpret_cast<const uint8_t*>(group + 0xF1);
            out.live = *reinterpret_cast<const int32_t*>(group + 0x68);
            return true;
         }
         __except (EXCEPTION_EXECUTE_HANDLER)
         {
            return false;
         }
      }

      // Particle diagnostic: raw local state of slots 0..9 as of the last upload, and the ParticleUpdate calls since the last present
      struct SlotDiag
      {
         Vec3 pos;
         int32_t life;
      };
      inline std::map<std::pair<uintptr_t, uint32_t>, SlotDiag> diag_slots;
      inline std::unordered_map<uintptr_t, std::pair<uint32_t, double>> diag_updates; // Calls, sum of dt (seconds)

      inline bool SafeReadLife(uintptr_t group, int32_t* out, int count)
      {
         __try
         {
            const int32_t* life = *reinterpret_cast<const int32_t* const*>(group + 0x80);
            if (life == nullptr)
               return false;
            for (int i = 0; i < count; i++)
               out[i] = life[i];
            return true;
         }
         __except (EXCEPTION_EXECUTE_HANDLER)
         {
            return false;
         }
      }

      // Every 300 frames, for up to 3 groups: why the quad centres don't sit on the particle slots by one offset per group
      inline void LogGroupDiag(const GroupRecord& group, const std::vector<Quad>& quads, const std::vector<float>& current_xyz, const Rigid& fit, double residual, const char* state)
      {
         GroupDiag diag = {};
         if (!SafeReadGroupDiag(group.group, diag))
         {
            reshade::log::message(reshade::log::level::info, std::format("[SS2 Sprite Diag] group 0x{:X}: header unreadable", group.group).c_str());
            return;
         }
         const double angle = RotationDegrees(fit);
         reshade::log::message(reshade::log::level::info, std::format("[SS2 Sprite Diag] group P=0x{:X} obj={} type[4C]={} motion[50]={} launch[54]={} byte[F1]={} live[68]={} start={} quads={} fit={} residual={:.5f} angle={:.2f}deg t=({:.4f},{:.4f},{:.4f})",
                                                                      group.group, group.object, diag.render_type, diag.motion, diag.launch, diag.byte_f1, diag.live, group.start, quads.size(), state, residual, angle, fit.t[0], fit.t[1], fit.t[2])
                                                                 .c_str());
         const size_t picks[4] = {0, 1, 2, quads.size() - 1};
         for (size_t n = 0; n < 4; n++)
         {
            const size_t j = picks[n];
            if (j >= quads.size() || (n == 3 && quads.size() <= 3))
               continue;
            const Quad& quad = quads[j];
            std::string corners;
            for (uint32_t i = 0; i < 4; i++)
            {
               const size_t index = (static_cast<size_t>(quad.start) + i) * 3;
               corners += std::format(" v{}=({:.3f},{:.3f},{:.3f})", i, current_xyz[index], current_xyz[index + 1], current_xyz[index + 2]);
            }
            float vel[3] = {};
            if (quad.slot >= 0 && static_cast<size_t>(quad.slot) * 3 + 2 < group.vel.size())
               for (int c = 0; c < 3; c++)
                  vel[c] = group.vel[static_cast<size_t>(quad.slot) * 3 + c];
            reshade::log::message(reshade::log::level::info, std::format("[SS2 Sprite Diag]  quad {} slot={} vstart={}{} centre=({:.4f},{:.4f},{:.4f}) pos=({:.4f},{:.4f},{:.4f}) vel=({:.4f},{:.4f},{:.4f}) fitres={:.5f}",
                                                                          j, quad.slot, quad.start, corners, quad.centre[0], quad.centre[1], quad.centre[2], quad.local[0], quad.local[1], quad.local[2], vel[0], vel[1], vel[2],
                                                                          [&]
                                                                          {
                                                                             const Vec3 fitted = ApplyRigid(fit, quad.local);
                                                                             return std::sqrt(std::pow(fitted[0] - quad.centre[0], 2.f) + std::pow(fitted[1] - quad.centre[1], 2.f) + std::pow(fitted[2] - quad.centre[2], 2.f));
                                                                          }())
                                                                     .c_str());
         }
      }
#endif

      // The batcher's upload (rcx = batcher + 8): every vertex of the frame exists, the prev array is built here
      inline void OnUpload(safetyhook::Context& ctx)
      {
         if (!IsActive())
         {
            upload_skipped_inactive.store(true, std::memory_order_relaxed);
            return;
         }
         const uintptr_t r = static_cast<uintptr_t>(ctx.rcx) - 8;
         Basis current_basis, previous_basis;
         ReadBases(current_basis, previous_basis);
         // The re-expression of the billboard corners needs the camera of the world pass at the upload (read at the first world draw): if the upload ever precedes it, the corners stay as they are
         static std::atomic<bool> logged_invalid_basis = false;
         if (!current_basis.valid && !logged_invalid_basis.exchange(true))
            Log(reshade::log::level::warning, "no current camera at the batcher upload (it ran before the first world draw?): the corners of the camera facing quads are not re-expressed");

         const std::lock_guard lock(mutex);
         batcher.store(r);
         counters = Counters{};
         static bool logged_multiple_uploads = false;
         if (++uploads_this_frame > 1 && !std::exchange(logged_multiple_uploads, true))
            Log(reshade::log::level::warning, "the batcher was uploaded more than once in a frame: only the last snapshot is kept, the GPU copy of the first may be stale");

         uint32_t count = 0;
         uintptr_t array = 0;
         if (!SafeCopy(&array, reinterpret_cast<const void*>(r + 0x28), sizeof(array)) || !SafeReadU32(r + 0x48, count) || array == 0 || count == 0 || count > kMaxVertices)
         {
            prev_count = 0;
            return;
         }
         // One strided read of the positions (the first 12 bytes of each vertex) straight into the persistent array
         current_xyz.resize(static_cast<size_t>(count) * 3);
         if (!SS2PEScan::SafeCopyStrided(current_xyz.data(), reinterpret_cast<const void*>(array), count, sizeof(float) * 3, kVertexStride))
         {
            prev_count = 0;
            return;
         }
         prev_xyz.assign(current_xyz.begin(), current_xyz.end()); // Vertices without a tracked owner stay on their current position
         prev_count = count;
         snapshot_frame = frame;
         snapshot_done = true;
         counters.vertices = count;

         // Bitmap sprites
         for (const BitmapRecord& bitmap : bitmaps)
         {
            if (static_cast<uint64_t>(bitmap.start) + 4 > count)
               continue;
            counters.bitmaps++;
            if (bitmap.object < 0)
               continue; // Added outside the object dispatch: its order key is not stable, so no history (previous = current)
            const Vec3 centre = QuadCentre(current_xyz, bitmap.start);
            const uint64_t key = BitmapKey(bitmap.object, bitmap.order);
            centres_current[key] = centre;
            const auto it = centres_previous.find(key);
            if (it == centres_previous.end())
               continue;
            counters.bitmaps_history++;
            EmitQuad(prev_xyz, current_xyz, bitmap.start, centre, it->second, current_basis, previous_basis);
         }

         // Particle groups
         std::vector<Quad>& quads = quad_scratch;
#if DEVELOPMENT
         uint32_t diag_groups = 0;
         bool particle_diag_done = false;
#endif
         for (const GroupRecord& group : groups)
         {
            // The slot state is the Begin time snapshot (the one the quads were written from), not the arrays as they are now
            if (group.live <= 0)
               continue;
            const uint32_t live = static_cast<uint32_t>(group.live);
            const std::vector<float>& positions_copy = group.pos;
            const std::vector<float>& velocities_copy = group.vel;
            // A slot without particle history: launched since the previous Begin, or past the previous live count (emitted since)
            const auto no_history = [&](uint32_t slot) { return group.relaunched.Contains(slot) || static_cast<int32_t>(slot) >= group.prev_live; };

            const std::vector<int32_t>* list = nullptr;
            if (group.render_type == kRenderTypeIndexed)
            {
               const auto it = group_lists.find(group.group);
               if (it != group_lists.end())
                  list = &it->second;
               else
                  continue; // The quad order is the depth sorted list: without it the slot of a quad is unknown (pairing quad j with slot j would be wrong)
            }
            counters.groups++;
            const uint32_t quad_count = list != nullptr ? (std::min)(group.quads, static_cast<uint32_t>(list->size())) : group.quads;
            // Total dt of the updates since the previous Begin. With more than one update this is the same integrator over the sum: gravity makes it approximate
            const float dt = static_cast<float>(group.dt_sum);
            // "[P+0x50]" is the group's motion (0 = immobile emitter), not the particles': SimRange integrates every slot except in mode 2, where velocity and gravity move the host object instead
            const bool rewind = group.motion != 2 && std::isfinite(dt) && dt > 0.f && dt <= kMaxRewindSeconds;

#if DEVELOPMENT
            if (g_diagnostics && live >= 10)
            {
               int32_t life[10] = {};
               const bool have_life = SafeReadLife(group.group, life, 10);
               const bool log_it = frame % 300 == 0 && !particle_diag_done;
               std::string text;
               if (log_it)
               {
                  particle_diag_done = true;
                  GroupDiag header = {};
                  SafeReadGroupDiag(group.group, header);
                  const auto upd = diag_updates.find(group.group);
                  text = std::format("[SS2 Particle Diag] P=0x{:X} obj={} motion[50]={} launch[54]={} dt={:.6f}s ms={} updates={} dtsum={:.6f} life_ok={}", group.group, group.object, header.motion, header.launch, dt,
                                     static_cast<int32_t>(dt * 1000.f), upd != diag_updates.end() ? upd->second.first : 0u, upd != diag_updates.end() ? upd->second.second : 0.0, have_life);
               }
               for (uint32_t s = 0; s < 10; s++)
               {
                  const float* p = &positions_copy[static_cast<size_t>(s) * 3];
                  const float* v = &velocities_copy[static_cast<size_t>(s) * 3];
                  const std::pair<uintptr_t, uint32_t> slot_key{group.group, s};
                  const auto old = diag_slots.find(slot_key);
                  if (log_it)
                  {
                     float rw[3];
                     for (int c = 0; c < 3; c++)
                        rw[c] = (dt > 0.f && std::isfinite(dt)) ? p[c] - v[c] * dt + 0.5f * group.gravity[c] * dt * dt : p[c];
                     std::string last = " last=n/a";
                     if (old != diag_slots.end())
                     {
                        const float* q = old->second.pos.data();
                        const double err = std::sqrt(std::pow(static_cast<double>(rw[0]) - q[0], 2.0) + std::pow(static_cast<double>(rw[1]) - q[1], 2.0) + std::pow(static_cast<double>(rw[2]) - q[2], 2.0));
                        last = std::format(" life_last={} pos_last=({:.4f},{:.4f},{:.4f}) err={:.4f}", old->second.life, q[0], q[1], q[2], err);
                     }
                     text += std::format(" | s{} reL={} life={} pos=({:.4f},{:.4f},{:.4f}) vel=({:.4f},{:.4f},{:.4f}) prev=({:.4f},{:.4f},{:.4f}){}", s, no_history(s) ? 1 : 0, life[s], p[0], p[1], p[2], v[0], v[1], v[2],
                                         rw[0], rw[1], rw[2], last);
                  }
                  diag_slots[slot_key] = SlotDiag{{p[0], p[1], p[2]}, life[s]};
               }
               if (log_it)
                  reshade::log::message(reshade::log::level::info, text.c_str());
            }
#endif

            quads.clear();
            for (uint32_t j = 0; j < quad_count; j++)
            {
               const int64_t slot = list != nullptr ? (*list)[j] : static_cast<int64_t>(j);
               if (slot < 0 || slot >= static_cast<int64_t>(live))
                  continue;
               const uint64_t start = static_cast<uint64_t>(group.start) + static_cast<uint64_t>(j) * 4;
               if (start + 4 > count)
                  break;
               const float* p = &positions_copy[static_cast<size_t>(slot) * 3];
               const float* v = &velocities_copy[static_cast<size_t>(slot) * 3];
               Quad quad;
               quad.start = static_cast<uint32_t>(start);
               quad.slot = slot;
               quad.centre = QuadCentre(current_xyz, quad.start);
               quad.local = {p[0], p[1], p[2]};
               quad.local_prev = quad.local;
               if (rewind)
               {
                  if (no_history(static_cast<uint32_t>(slot)))
                     counters.relaunched++;
                  else
                     for (int c = 0; c < 3; c++)
                        quad.local_prev[c] = p[c] - v[c] * dt + 0.5f * group.gravity[c] * dt * dt;
               }
               else if (no_history(static_cast<uint32_t>(slot)))
                  counters.relaunched++;
               quads.push_back(quad);
            }
            if (quads.empty())
               continue;

            // The emitter transform of the group (the quads are in world space, the slots in the emitter's space): last frame's if it still explains every quad (a static emitter, no fit),
            // else a rigid fit, else the previous rotation (or none) with a translation solved from the quads
            const GroupKey key{group.group, group.object};
            const auto previous_it = rigids_previous.find(key);
            Rigid transform;
            double residual = 0.0;
            const char* state = "fit";
            outlier_flags.assign(quads.size(), 0);
            uint32_t group_outliers = 0;
            bool trusted = false;
            bool fit_exists = false; // A fit was possible (3 or more quads, not collinear), whether or not it was good
            if (previous_it != rigids_previous.end() && (residual = MaxResidual(previous_it->second, quads)) <= kStaticTolerance)
            {
               transform = previous_it->second;
               trusted = true;
               state = "static";
            }
            else if (FitRigid(quads, nullptr, transform, residual))
            {
               fit_exists = true;
               if (residual <= kFitTolerance)
                  trusted = true;
               else
               {
                  // A few quads can disagree with their slot (updated or relaunched between the vertex build and this read): refit on the others
                  Rigid trial = transform;
                  for (int iteration = 0; iteration < 3; iteration++)
                  {
                     inlier_indices.clear();
                     for (size_t i = 0; i < quads.size(); i++)
                     {
                        const Vec3 fitted = ApplyRigid(trial, quads[i].local);
                        double d2 = 0.0;
                        for (int c = 0; c < 3; c++)
                        {
                           const double d = static_cast<double>(fitted[c]) - quads[i].centre[c];
                           d2 += d * d;
                        }
                        outlier_flags[i] = std::sqrt(d2) > kFitTolerance ? 1 : 0;
                        if (outlier_flags[i] == 0)
                           inlier_indices.push_back(static_cast<uint32_t>(i));
                     }
                     if (inlier_indices.size() < 3 || inlier_indices.size() * 4 < quads.size() * 3)
                        break;
                     Rigid refit;
                     double refit_residual = 0.0;
                     if (!FitRigid(quads, &inlier_indices, refit, refit_residual))
                        break;
                     trial = refit;
                     if (refit_residual <= kFitTolerance)
                     {
                        transform = trial;
                        residual = refit_residual;
                        trusted = true;
                        state = "robust";
                        break;
                     }
                  }
                  if (!trusted)
                     std::fill(outlier_flags.begin(), outlier_flags.end(), static_cast<uint8_t>(0));
               }
            }
            if (!trusted)
            {
               // No usable fit (fewer than 3 live quads, collinear, or a bad one): keep the previous rotation if there is one and solve only the translation, t = mean(centre - R * local)
               transform = Rigid{};
               if (previous_it != rigids_previous.end())
                  std::memcpy(transform.r, previous_it->second.r, sizeof(transform.r));
               const auto solve_translation = [&]()
               {
                  double sum[3] = {};
                  for (const Quad& quad : quads)
                     for (int i = 0; i < 3; i++)
                        sum[i] += static_cast<double>(quad.centre[i]) - (transform.r[i * 3] * quad.local[0] + transform.r[i * 3 + 1] * quad.local[1] + transform.r[i * 3 + 2] * quad.local[2]);
                  for (int i = 0; i < 3; i++)
                     transform.t[i] = sum[i] / static_cast<double>(quads.size());
                  residual = MaxResidual(transform, quads);
               };
               solve_translation();
               state = previous_it != rigids_previous.end() ? "rotation kept" : "translation";
               if (fit_exists)
               {
                  // A fit exists but disagrees with the slots (counted): trust the previous rotation only if it explains the quads, else a plain translation
                  counters.fit_bad++;
                  state = "bad";
                  if (residual > kFitTolerance)
                  {
                     transform = Rigid{};
                     solve_translation();
                  }
               }
            }
            for (const uint8_t flag : outlier_flags)
               group_outliers += flag;
#if DEVELOPMENT
            if (frame % 300 == 0 && diag_groups < 3)
            {
               diag_groups++;
               LogGroupDiag(group, quads, current_xyz, transform, residual, state);
            }
#endif
            const Rigid transform_previous = previous_it != rigids_previous.end() ? previous_it->second : transform;
            rigids_current[key] = transform;

#if DEVELOPMENT
            bool live_stable = false;
            if (g_diagnostics)
            {
               live_current[group.group] = group.live;
               const auto live_it = live_previous.find(group.group);
               live_stable = live_it != live_previous.end() && group.live >= live_it->second; // No swap-remove since last frame
            }
#endif
            for (size_t i = 0; i < quads.size(); i++)
            {
               const Quad& quad = quads[i];
               const Vec3 prev_centre = ApplyRigid(transform_previous, quad.local_prev);
#if DEVELOPMENT
               const std::pair<uintptr_t, uint32_t> slot_key{group.group, static_cast<uint32_t>(quad.slot)};
               if (g_diagnostics)
                  gt_current[slot_key] = quad.centre;
               if (g_diagnostics && trusted && outlier_flags[i] == 0 && live_stable && previous_it != rigids_previous.end() && !no_history(static_cast<uint32_t>(quad.slot)))
               {
                  const auto truth = gt_previous.find(slot_key);
                  if (truth != gt_previous.end())
                  {
                     double d2 = 0.0;
                     for (int c = 0; c < 3; c++)
                        d2 += std::pow(static_cast<double>(prev_centre[c]) - truth->second[c], 2.0);
                     const double error = std::sqrt(d2);
                     counters.gt_samples++;
                     counters.gt_sum += error;
                     counters.gt_max = (std::max)(counters.gt_max, error);
                  }
               }
#endif
               if (outlier_flags[i] == 0)
                  EmitQuad(prev_xyz, current_xyz, quad.start, quad.centre, prev_centre, current_basis, previous_basis);
            }
            counters.particles += static_cast<uint32_t>(quads.size()) - group_outliers;
            counters.outliers += group_outliers;
         }
      }

      // The type 5 quad handler (rcx = group, rdx = list: a dword count, then the slot of each quad in draw order)
      inline void OnList(safetyhook::Context& ctx)
      {
         const uintptr_t group = static_cast<uintptr_t>(ctx.rcx);
         const uintptr_t list = static_cast<uintptr_t>(ctx.rdx);
         uint32_t count = 0;
         if (!IsActive())
            return;
         if (group == 0 || list == 0 || !SafeReadU32(list, count) || count == 0 || count > kMaxQuads)
            return;
         std::vector<int32_t> slots;
         {
            const std::lock_guard lock(mutex);
            slots = TakePooled(slot_pool);
         }
         slots.resize(count);
         if (!SafeCopy(slots.data(), reinterpret_cast<const void*>(list + 4), slots.size() * sizeof(int32_t)))
            return;
         const std::lock_guard lock(mutex);
         std::vector<int32_t>& stored = group_lists[group];
         ReturnPooled(slot_pool, std::move(stored)); // A second list for the same group in one frame: the first one's storage is recycled
         stored = std::move(slots);
      }

      // ParticleUpdate (rcx = group, xmm1 = dt in seconds)
      inline void OnUpdate(safetyhook::Context& ctx)
      {
         const uintptr_t group = static_cast<uintptr_t>(ctx.rcx);
         const float dt = ctx.xmm1.f32[0];
         if (!IsActive())
            return;
         const std::lock_guard lock(mutex);
         if (std::isfinite(dt) && dt > 0.f)
         {
            Accum& accum = accums[group];
            accum.dt_sum += dt;
            accum.last_touched = frame_atomic.load(std::memory_order_relaxed);
         }
#if DEVELOPMENT
         if (g_diagnostics)
         {
            auto& updates = diag_updates[group];
            updates.first++;
            updates.second += dt;
         }
#endif
      }

      // LaunchParticle (rcx = group, edx = slot): the slot is a new particle, no history
      inline void OnLaunch(safetyhook::Context& ctx)
      {
         if (!IsActive())
            return;
         const uint32_t slot = static_cast<uint32_t>(ctx.rdx);
         if (slot >= kMaxQuads)
            return;
         const std::lock_guard lock(mutex);
         Accum& accum = accums[static_cast<uintptr_t>(ctx.rcx)];
         accum.relaunched.Insert(slot);
         accum.last_touched = frame_atomic.load(std::memory_order_relaxed);
      }

      struct ObjectScope
      {
         int32_t saved;
         explicit ObjectScope(int32_t object) : saved(current_object) { current_object = object; }
         ~ObjectScope() { current_object = saved; }
      };

      // The object dispatch (ecx = object id)
      inline uint64_t DispatchDetour(uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
      {
         const ObjectScope scope(static_cast<int32_t>(static_cast<uint32_t>(a1)));
         return dispatch_hook.call<uint64_t>(a1, a2, a3, a4, a5, a6);
      }

      // The bitmap sprite add: the 4 vertices it allocates start at the batcher's vertex count before the call
      inline uint64_t BitmapDetour(uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8)
      {
         if (!IsActive())
            return bitmap_hook.call<uint64_t>(a1, a2, a3, a4, a5, a6, a7, a8);
         const uintptr_t r = batcher.load();
         uint32_t before = 0, after = 0;
         const bool have_before = r != 0 && SafeReadU32(r + 0x48, before);
         const uint64_t result = bitmap_hook.call<uint64_t>(a1, a2, a3, a4, a5, a6, a7, a8);
         if (have_before && SafeReadU32(r + 0x48, after) && after == before + 4 && before < kMaxVertices)
         {
            const int32_t object = current_object;
            const std::lock_guard lock(mutex);
            bitmaps.push_back({before, object, object >= 0 ? bitmap_orders[object]++ : 0u}); // Object -1 (outside the dispatch): recorded for the counters only, it gets no history
         }
         return result;
      }

      // The particle group's begin (rcx = group): afterwards its quads' vertex range is known
      inline uint64_t BeginDetour(uint64_t a1)
      {
         const uint64_t result = begin_hook.call<uint64_t>(a1);
         if (!IsActive())
            return result;
         uint32_t start = 0;
         int32_t quads = 0, render_type = 0, motion = 0;
         if (a1 != 0 && SafeReadGroupHeader(static_cast<uintptr_t>(a1), start, quads, render_type, motion) && start != 0xFFFFFFFF && quads > 0 && static_cast<uint32_t>(quads) <= kMaxQuads &&
             static_cast<uint64_t>(start) + static_cast<uint64_t>(quads) * 4 <= kMaxVertices)
         {
            GroupRecord record;
            record.group = static_cast<uintptr_t>(a1);
            record.object = current_object;
            record.start = start;
            record.quads = static_cast<uint32_t>(quads);
            record.render_type = render_type;
            record.motion = motion;
            // Snapshot the slots now, right after the quads were written from them (the simulation step comes later in the frame)
            GroupData data = {};
            if (SafeReadGroupData(record.group, data) && data.positions != 0 && data.velocities != 0 && data.live > 0 && static_cast<uint32_t>(data.live) <= kMaxQuads)
            {
               {
                  const std::lock_guard lock(mutex);
                  record.pos = TakePooled(float_pool);
                  record.vel = TakePooled(float_pool);
               }
               record.pos.resize(static_cast<size_t>(data.live) * 3);
               record.vel.resize(static_cast<size_t>(data.live) * 3);
               if (SafeCopy(record.pos.data(), reinterpret_cast<const void*>(data.positions), record.pos.size() * sizeof(float)) &&
                   SafeCopy(record.vel.data(), reinterpret_cast<const void*>(data.velocities), record.vel.size() * sizeof(float)))
               {
                  record.live = data.live;
                  for (int c = 0; c < 3; c++)
                     record.gravity[c] = data.gravity[c];
               }
               else
               {
                  record.pos.clear();
                  record.vel.clear();
               }
            }
            const std::lock_guard lock(mutex);
            const int64_t now = frame_atomic.load(std::memory_order_relaxed);
            Accum& accum = accums[record.group];
            BeginInfo& info = begin_info.try_emplace(record.group).first->second;
            // Only a group that was Begin'd last frame (or earlier in this one) has a usable history: after a gap (culled, or a new group at a reused address) the simulation
            // since its last Begin spans more than the previous camera does, and its slots are not those of the last Begin
            if (info.frame >= now - 1)
            {
               record.dt_sum = accum.dt_sum;
               record.relaunched = std::move(accum.relaunched);
               record.prev_live = info.live;
            }
            accum = Accum{};
            info.live = record.live;
            info.frame = now;
            groups.push_back(std::move(record));
         }
         return result;
      }

      struct Target
      {
         const char* name;
         const char* signature;
         const uint8_t* address;
      };
   } // namespace Detail

   // Once, from "OnInit()" (all builds). Any failure leaves every hook off.
   inline void Install()
   {
      static bool attempted = false;
      if (attempted)
         return;
      attempted = true;

      const uint8_t* const base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
      if (base == nullptr)
      {
         Detail::Log(reshade::log::level::warning, "no main module, hooks off");
         return;
      }
      SS2PEScan::Section text;
      if (!SS2PEScan::FindSection(base, ".text", text))
      {
         Detail::Log(reshade::log::level::warning, "main module is not a x64 PE or has no .text, hooks off");
         return;
      }

      // Signatures of the function entries (rip relative displacements are wildcards)
      Detail::Target targets[7] = {
         {"batcher upload", "48 89 5C 24 10 48 89 6C 24 18 56 57 41 56 48 83 EC 30 8B 71 40 48 8B D9 8B 49 48 BF FF FF FF FF 3B CE", nullptr},
         {"object dispatch", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 50 49 8B F9 41 8B E8 44 8B F2 8B D9", nullptr},
         {"bitmap add", "4C 89 4C 24 20 53 55 56 57 41 56 41 57 48 83 EC 68 8B 69 14 4C 8B FA", nullptr},
         {"group begin", "40 53 48 83 EC 20 8B 51 68 48 8B D9 85 D2 74 ?? 80 3D ?? ?? ?? ?? 00", nullptr},
         {"type 5 quads", "40 53 55 57 48 81 EC B0 00 00 00 4C 8B 0D ?? ?? ?? ?? 48 8B FA 0F 29 B4 24 80 00 00 00 48 8B D9", nullptr},
         {"particle update", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 0F 57 C0 F3 0F 11 0D ?? ?? ?? ??", nullptr},
         {"particle launch", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 54 41 56 41 57 48 83 EC 40 48 8B 41 70 41 8B D8", nullptr},
      };
      bool all_found = true;
      for (Detail::Target& target : targets)
      {
         const size_t hits = SS2PEScan::Scan(text, target.signature, target.address, 2); // 2: only "exactly one" matters
         if (hits != 1)
         {
            Detail::Log(reshade::log::level::warning, std::format("signature of '{}' has {} hits (expected 1)", target.name, hits));
            all_found = false;
         }
         else
            Detail::Log(reshade::log::level::info, std::format("{} RVA 0x{:X}", target.name, static_cast<uint32_t>(target.address - base)));
      }
      if (!all_found)
      {
         Detail::Log(reshade::log::level::warning, "hooks off");
         return;
      }

      uint32_t installed = 0;
      const auto create_mid = [&](safetyhook::MidHook& hook, const Detail::Target& target, safetyhook::MidHookFn function)
      {
         auto created = safetyhook::MidHook::create(const_cast<uint8_t*>(target.address), function);
         if (!created)
            return false;
         hook = std::move(*created);
         installed++;
         return true;
      };
      const auto create_inline = [&](safetyhook::InlineHook& hook, const Detail::Target& target, void* function)
      {
         auto created = safetyhook::InlineHook::create(const_cast<uint8_t*>(target.address), function);
         if (!created)
            return false;
         hook = std::move(*created);
         installed++;
         return true;
      };
      const bool ok = create_mid(Detail::upload_hook, targets[0], &Detail::OnUpload) && create_inline(Detail::dispatch_hook, targets[1], reinterpret_cast<void*>(&Detail::DispatchDetour)) &&
                      create_inline(Detail::bitmap_hook, targets[2], reinterpret_cast<void*>(&Detail::BitmapDetour)) && create_inline(Detail::begin_hook, targets[3], reinterpret_cast<void*>(&Detail::BeginDetour)) &&
                      create_mid(Detail::list_hook, targets[4], &Detail::OnList) && create_mid(Detail::update_hook, targets[5], &Detail::OnUpdate) && create_mid(Detail::launch_hook, targets[6], &Detail::OnLaunch);
      if (!ok)
      {
         // Take back whatever was installed (the destructors unhook)
         Detail::upload_hook = {};
         Detail::list_hook = {};
         Detail::update_hook = {};
         Detail::launch_hook = {};
         Detail::dispatch_hook = {};
         Detail::bitmap_hook = {};
         Detail::begin_hook = {};
         Detail::Log(reshade::log::level::warning, std::format("creating a hook failed after {}, hooks off", installed));
         return;
      }
      g_hooks_installed = installed;
      Detail::Log(reshade::log::level::info, std::format("{} hooks installed", installed));
   }

   // Called from "OnPresent()": this frame's history becomes the previous one, the counters are published. The motion history is where the camera is read.
   inline void OnFramePresented(SS2MotionHistory::DeviceState* camera_source = nullptr)
   {
      if (g_hooks_installed == 0)
         return;
      if (camera_source != nullptr)
         Detail::camera_source.store(camera_source);
      const std::lock_guard lock(Detail::mutex);
      // Not wanted (anymore), or this frame's upload was skipped because it wasn't wanted yet: drop every cross frame history, so a later reactivation never pairs a pre gap snapshot with a post gap one.
      // The first active frame then has no history (zero object motion, "GetPrevPositions()" is false), the second one onwards pairs two consecutive complete frames.
      if (Detail::upload_skipped_inactive.exchange(false) || !Detail::IsActive())
      {
         Detail::snapshot_done = false;
         Detail::prev_count = 0;
         Detail::prev_xyz.clear();
         Detail::centres_previous.clear();
         Detail::rigids_previous.clear();
         Detail::accums.clear();
         Detail::begin_info.clear();
#if DEVELOPMENT
         Detail::gt_previous.clear();
         Detail::live_previous.clear();
#endif
      }
      if (Detail::snapshot_done) // No upload this frame keeps the last known history
      {
         std::swap(Detail::centres_previous, Detail::centres_current); // (swapped, not moved: the maps keep their buckets, "current" is cleared below)
         std::swap(Detail::rigids_previous, Detail::rigids_current);
#if DEVELOPMENT
         Detail::gt_previous = std::move(Detail::gt_current);
         Detail::live_previous = std::move(Detail::live_current);
#endif
      }
#if DEVELOPMENT
      Detail::gt_current.clear();
      Detail::live_current.clear();
      Detail::diag_updates.clear();
#endif
      // Cross frame group records of groups that stopped being seen (destroyed, or far away for a long time) are dropped, so the maps don't grow with every group address ever used
      if (Detail::frame % 60 == 0)
      {
         const int64_t oldest = static_cast<int64_t>(Detail::frame) - Detail::kMaxGroupAgeFrames;
         std::erase_if(Detail::begin_info, [&](const auto& entry) { return entry.second.frame < oldest; });
         std::erase_if(Detail::accums, [&](const auto& entry) { return entry.second.last_touched < oldest; });
#if DEVELOPMENT
         std::erase_if(Detail::diag_slots, [&](const auto& entry) { return !Detail::live_previous.contains(entry.first.first) && !Detail::live_current.contains(entry.first.first); });
#endif
      }
      Detail::uploads_this_frame = 0;
      Detail::centres_current.clear();
      Detail::rigids_current.clear();
      Detail::bitmaps.clear();
      Detail::bitmap_orders.clear();
      for (Detail::GroupRecord& group : Detail::groups) // Recycle the records' and lists' storage for the next frame
      {
         Detail::ReturnPooled(Detail::float_pool, std::move(group.pos));
         Detail::ReturnPooled(Detail::float_pool, std::move(group.vel));
      }
      for (auto& entry : Detail::group_lists)
         Detail::ReturnPooled(Detail::slot_pool, std::move(entry.second));
      Detail::groups.clear();
      Detail::group_lists.clear();
      const Detail::Counters counters = Detail::snapshot_done ? Detail::counters : Detail::Counters{};
      g_vertices_last_frame = counters.vertices;
      g_bitmaps_last_frame = counters.bitmaps;
      g_bitmaps_history_last_frame = counters.bitmaps_history;
      g_groups_last_frame = counters.groups;
      g_particles_last_frame = counters.particles;
      g_relaunched_last_frame = counters.relaunched;
      g_fit_bad_last_frame = counters.fit_bad;
      g_outliers_last_frame = counters.outliers;
      g_gt_samples_last_frame = counters.gt_samples;
      g_gt_mean_milli_last_frame = counters.gt_samples != 0 ? static_cast<uint32_t>((std::min)(counters.gt_sum / counters.gt_samples * 1000.0, 4.0e9)) : 0;
      g_gt_max_milli_last_frame = static_cast<uint32_t>((std::min)(counters.gt_max * 1000.0, 4.0e9));
      Detail::snapshot_done = false;
      Detail::counters = Detail::Counters{};
      ++Detail::frame;
      Detail::frame_atomic.store(static_cast<int64_t>(Detail::frame), std::memory_order_relaxed);
#if DEVELOPMENT
      if (Detail::frame % 300 == 0)
      {
         Detail::Log(reshade::log::level::info, std::format("vertices {}, bitmaps {} (history {}), groups {}, particles {}, relaunched {}, fit bad {}, outliers {}, gt samples {} mean {} max {} (1/1000)", g_vertices_last_frame, g_bitmaps_last_frame,
                                                            g_bitmaps_history_last_frame, g_groups_last_frame, g_particles_last_frame, g_relaunched_last_frame, g_fit_bad_last_frame, g_outliers_last_frame, g_gt_samples_last_frame, g_gt_mean_milli_last_frame, g_gt_max_milli_last_frame));
      }
#endif
   }

   // The GPU side wants the previous positions this frame (call before "GetPrevPositions()", at every eligible draw): keeps the history pipeline running
   inline void NoteWanted()
   {
      Detail::last_wanted_frame.store(Detail::frame_atomic.load(std::memory_order_relaxed), std::memory_order_relaxed);
   }

   // For the GPU side: the vertex count of this frame's previous positions (what "CopyPrevPositions()" will write), false before this frame's upload. Lets the caller map its buffer first.
   inline bool PeekPrevPositionCount(uint32_t& out_vertex_count)
   {
      const std::lock_guard lock(Detail::mutex);
      if (Detail::snapshot_frame != Detail::frame || Detail::prev_count == 0 || Detail::prev_xyz.size() < static_cast<size_t>(Detail::prev_count) * 3)
         return false;
      out_vertex_count = Detail::prev_count;
      return true;
   }

   // Copies this frame's previous positions (xyz per vertex, 12 bytes each) straight into the caller's memory (a mapped buffer of at least "vertex_count" * 12 bytes). False if the history changed since the peek.
   inline bool CopyPrevPositions(void* destination, uint32_t vertex_count)
   {
      const std::lock_guard lock(Detail::mutex);
      if (destination == nullptr || Detail::snapshot_frame != Detail::frame || Detail::prev_count != vertex_count || Detail::prev_xyz.size() < static_cast<size_t>(vertex_count) * 3)
         return false;
      std::memcpy(destination, Detail::prev_xyz.data(), static_cast<size_t>(vertex_count) * 3 * sizeof(float));
      return true;
   }

   // For the GPU side: the previous world position (xyz per vertex, the batcher's vertex index) of this frame's vertices. False before this frame's upload.
   inline bool GetPrevPositions(std::vector<float>& out_xyz, uint32_t& out_vertex_count, uint64_t& out_frame)
   {
      const std::lock_guard lock(Detail::mutex);
      if (Detail::snapshot_frame != Detail::frame || Detail::prev_count == 0 || Detail::prev_xyz.size() < static_cast<size_t>(Detail::prev_count) * 3)
         return false;
      out_xyz.assign(Detail::prev_xyz.begin(), Detail::prev_xyz.begin() + static_cast<size_t>(Detail::prev_count) * 3); // Into the caller's (persistent) vector: no allocation after the first frames
      out_vertex_count = Detail::prev_count;
      out_frame = Detail::frame;
      return true;
   }

#else // Without SafetyHook nothing is hooked

   inline void Install() {}
   inline void OnFramePresented(SS2MotionHistory::DeviceState* = nullptr) {}
   inline void NoteWanted() {}
   inline bool GetPrevPositions(std::vector<float>&, uint32_t&, uint64_t&) { return false; }
   inline bool PeekPrevPositionCount(uint32_t&) { return false; }
   inline bool CopyPrevPositions(void*, uint32_t) { return false; }

#endif
} // namespace SS2SpriteHistory
