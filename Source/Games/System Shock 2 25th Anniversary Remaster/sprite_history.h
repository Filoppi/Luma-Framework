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

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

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

#if ENABLE_SAFETYHOOK

   namespace Detail
   {
      constexpr uint32_t kMaxVertices = 1000000;
      constexpr uint32_t kMaxQuads = kMaxVertices / 4;
      constexpr uint32_t kVertexStride = 0x18;
      constexpr double kFitTolerance = 0.05; // World units: the largest rigid fit residual of a group that is trusted
      constexpr int32_t kRenderTypeIndexed = 5; // The type whose quads are listed by the handler (depth sorted)

      using Vec3 = std::array<float, 3>;
      using GroupKey = std::pair<uintptr_t, int32_t>; // Group, object id

      // The emitter's rigid transform: world = R * local + t (R row major)
      struct Rigid
      {
         double r[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
         double t[3] = {0, 0, 0};
      };

      struct Section
      {
         const uint8_t* begin;
         size_t size;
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
         double dt_sum = 0.0;              // Sum of the ParticleUpdate dt between the previous Begin of this group and this one
         uint32_t updates = 0;             // Number of those updates
         std::set<uint32_t> relaunched;    // The slots launched between the previous Begin and this one
         int32_t prev_live = 0;            // The live count at the previous Begin (slots from it on are new particles), 0 if never seen
      };

      // What ParticleUpdate / LaunchParticle did to a group since its last Begin (consumed there)
      struct Accum
      {
         double dt_sum = 0.0;
         uint32_t updates = 0;
         std::set<uint32_t> relaunched;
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

      // This frame's records, reset at present
      inline std::vector<BitmapRecord> bitmaps;
      inline std::map<int32_t, uint32_t> bitmap_orders;
      inline std::vector<GroupRecord> groups;
      inline std::unordered_map<uintptr_t, std::vector<int32_t>> group_lists; // Type 5: the slot of each quad
      // Across frames: simulation since the group's last Begin, and the live count at that Begin
      inline std::unordered_map<uintptr_t, Accum> accums;
      inline std::unordered_map<uintptr_t, int32_t> begin_live;
      // History across frames
      inline std::map<std::pair<int32_t, uint32_t>, Vec3> centres_current, centres_previous; // Bitmap centres by (object id, order)
      inline std::map<GroupKey, Rigid> rigids_current, rigids_previous;                      // Particle emitter transforms by (group, object id)
      // The output
      inline std::vector<float> prev_xyz;
      inline uint32_t prev_count = 0;
      inline uint32_t snapshot_frame = 0xFFFFFFFF; // The frame "prev_xyz" belongs to
      inline bool snapshot_done = false;
      inline Counters counters;
      // Scratch, kept to avoid allocating every frame
      inline std::vector<uint8_t> vertex_copy;
#if DEVELOPMENT
      // Ground truth: last frame's world quad centre of every (group, slot) and the live count of every group
      inline std::map<std::pair<uintptr_t, uint32_t>, Vec3> gt_current, gt_previous;
      inline std::unordered_map<uintptr_t, int32_t> live_current, live_previous;
#endif

      inline safetyhook::MidHook upload_hook, list_hook, update_hook, launch_hook;
      inline safetyhook::InlineHook dispatch_hook, bitmap_hook, begin_hook;

      // The reads below touch the game's memory, so they are in functions of their own with no C++ objects (required by __try)
      inline bool SafeCopy(void* destination, const void* source, size_t size)
      {
         __try
         {
            memcpy(destination, source, size);
            return true;
         }
         __except (EXCEPTION_EXECUTE_HANDLER)
         {
            return false;
         }
      }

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

      inline bool SafeReadU32(uintptr_t address, uint32_t& out)
      {
         return SafeCopy(&out, reinterpret_cast<const void*>(address), sizeof(out));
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
            const std::lock_guard lock(state->mutex);
            camera_current = state->pass_current[0].valid ? state->pass_current[0] : state->current_camera;
            camera_previous = state->pass_previous[0].valid ? state->pass_previous[0] : state->previous_camera;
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
      inline std::vector<Quad> inlier_quads;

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

      // Least squares rigid fit local -> centre over the quads (Horn's quaternion method: always a proper rotation, det = +1).
      // False when there are fewer than 3 quads or the centred local cloud is (nearly) collinear (middle singular value <= 1e-4).
      // "residual" is the largest distance between R * local + t and the quad centre.
      inline bool FitRigid(const std::vector<Quad>& quads, Rigid& out, double& residual)
      {
         const size_t n = quads.size();
         if (n < 3)
            return false;
         double pc[3] = {}, cc[3] = {};
         for (const Quad& q : quads)
            for (int c = 0; c < 3; c++)
            {
               pc[c] += q.local[c];
               cc[c] += q.centre[c];
            }
         for (int c = 0; c < 3; c++)
         {
            pc[c] /= static_cast<double>(n);
            cc[c] /= static_cast<double>(n);
         }
         double s[9] = {};    // sum (p - pc) (c - cc)^T
         double cov[9] = {};  // sum (p - pc) (p - pc)^T
         for (const Quad& q : quads)
         {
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
            double w[3], v[9];
            double copy[9];
            memcpy(copy, cov, sizeof(copy));
            JacobiEigen<3>(copy, w, v);
            // The middle eigenvalue: a planar cloud (e.g. a flat launch area) still fixes the rotation, only a collinear one doesn't
            const double middle = w[0] + w[1] + w[2] - (std::min)({w[0], w[1], w[2]}) - (std::max)({w[0], w[1], w[2]});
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
         for (const Quad& q : quads)
         {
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

      // The rotation angle of R in degrees
      inline double RotationDegrees(const Rigid& m)
      {
         const double trace = m.r[0] + m.r[4] + m.r[8];
         return std::acos((std::clamp)((trace - 1.0) * 0.5, -1.0, 1.0)) * (180.0 / 3.14159265358979323846);
      }

#if DEVELOPMENT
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
         const uintptr_t r = static_cast<uintptr_t>(ctx.rcx) - 8;
         Basis current_basis, previous_basis;
         ReadBases(current_basis, previous_basis);

         const std::lock_guard lock(mutex);
         batcher.store(r);
         counters = Counters{};

         uint32_t count = 0;
         uintptr_t array = 0;
         if (!SafeCopy(&array, reinterpret_cast<const void*>(r + 0x28), sizeof(array)) || !SafeReadU32(r + 0x48, count) || array == 0 || count == 0 || count > kMaxVertices)
         {
            prev_count = 0;
            return;
         }
         vertex_copy.resize(static_cast<size_t>(count) * kVertexStride);
         if (!SafeCopy(vertex_copy.data(), reinterpret_cast<const void*>(array), vertex_copy.size()))
         {
            prev_count = 0;
            return;
         }
         std::vector<float> current_xyz(static_cast<size_t>(count) * 3);
         for (uint32_t i = 0; i < count; i++)
            memcpy(&current_xyz[static_cast<size_t>(i) * 3], vertex_copy.data() + static_cast<size_t>(i) * kVertexStride, sizeof(float) * 3);
         prev_xyz = current_xyz; // Vertices without a tracked owner stay on their current position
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
            const Vec3 centre = QuadCentre(current_xyz, bitmap.start);
            const std::pair<int32_t, uint32_t> key{bitmap.object, bitmap.order};
            centres_current[key] = centre;
            const auto it = centres_previous.find(key);
            if (it == centres_previous.end())
               continue;
            counters.bitmaps_history++;
            EmitQuad(prev_xyz, current_xyz, bitmap.start, centre, it->second, current_basis, previous_basis);
         }

         // Particle groups
         std::vector<Quad> quads;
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
            const auto no_history = [&](uint32_t slot) { return group.relaunched.count(slot) != 0 || static_cast<int32_t>(slot) >= group.prev_live; };
            counters.groups++;

            const std::vector<int32_t>* list = nullptr;
            if (group.render_type == kRenderTypeIndexed)
            {
               const auto it = group_lists.find(group.group);
               if (it != group_lists.end())
                  list = &it->second;
            }
            const uint32_t quad_count = list != nullptr ? (std::min)(group.quads, static_cast<uint32_t>(list->size())) : group.quads;
            // Total dt of the updates since the previous Begin. With more than one update this is the same integrator over the sum: gravity makes it approximate
            const float dt = static_cast<float>(group.dt_sum);
            // "[P+0x50]" is the group's motion (0 = immobile emitter), not the particles': SimRange integrates every slot except in mode 2, where velocity and gravity move the host object instead
            const bool rewind = group.motion != 2 && std::isfinite(dt) && dt > 0.f && dt < 10.f;

#if DEVELOPMENT
            if (live >= 10)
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

            // The emitter transform of the group (the quads are in world space, the slots in the emitter's space): a rigid fit, else last frame's, else a translation
            const GroupKey key{group.group, group.object};
            const auto previous_it = rigids_previous.find(key);
            Rigid transform;
            double residual = 0.0;
            const char* state = "fit";
            outlier_flags.assign(quads.size(), 0);
            uint32_t group_outliers = 0;
            bool trusted = false;
            if (FitRigid(quads, transform, residual))
            {
               if (residual <= kFitTolerance)
                  trusted = true;
               else
               {
                  // A few quads can disagree with their slot (updated or relaunched between the vertex build and this read): refit on the others
                  Rigid trial = transform;
                  for (int iteration = 0; iteration < 3; iteration++)
                  {
                     inlier_quads.clear();
                     for (size_t i = 0; i < quads.size(); i++)
                     {
                        const Vec3 fitted = ApplyRigid(trial, quads[i].local);
                        double d2 = 0.0;
                        for (int c = 0; c < 3; c++)
                           d2 += std::pow(static_cast<double>(fitted[c]) - quads[i].centre[c], 2.0);
                        outlier_flags[i] = std::sqrt(d2) > kFitTolerance ? 1 : 0;
                        if (outlier_flags[i] == 0)
                           inlier_quads.push_back(quads[i]);
                     }
                     if (inlier_quads.size() < 3 || inlier_quads.size() * 4 < quads.size() * 3)
                        break;
                     Rigid refit;
                     double refit_residual = 0.0;
                     if (!FitRigid(inlier_quads, refit, refit_residual))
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
               bool translation_only = true;
               if (residual > kFitTolerance)
               {
                  counters.fit_bad++;
                  state = "bad";
               }
               else if (previous_it != rigids_previous.end())
               {
                  transform = previous_it->second;
                  state = "reuse";
                  translation_only = false;
               }
               else
                  state = "translation";
               if (translation_only)
               {
                  transform = Rigid{};
                  double sum[3] = {};
                  for (const Quad& quad : quads)
                     for (int c = 0; c < 3; c++)
                        sum[c] += static_cast<double>(quad.centre[c]) - quad.local[c];
                  for (int c = 0; c < 3; c++)
                     transform.t[c] = sum[c] / static_cast<double>(quads.size());
                  residual = 0.0;
                  for (const Quad& quad : quads)
                  {
                     const Vec3 fitted = ApplyRigid(transform, quad.local);
                     double d2 = 0.0;
                     for (int c = 0; c < 3; c++)
                        d2 += std::pow(static_cast<double>(fitted[c]) - quad.centre[c], 2.0);
                     residual = (std::max)(residual, std::sqrt(d2));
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
            live_current[group.group] = group.live;
            const auto live_it = live_previous.find(group.group);
            const bool live_stable = live_it != live_previous.end() && group.live >= live_it->second; // No swap-remove since last frame
#endif
            for (size_t i = 0; i < quads.size(); i++)
            {
               const Quad& quad = quads[i];
               const Vec3 prev_centre = ApplyRigid(transform_previous, quad.local_prev);
#if DEVELOPMENT
               const std::pair<uintptr_t, uint32_t> slot_key{group.group, static_cast<uint32_t>(quad.slot)};
               gt_current[slot_key] = quad.centre;
               if (trusted && outlier_flags[i] == 0 && live_stable && previous_it != rigids_previous.end() && !no_history(static_cast<uint32_t>(quad.slot)))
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
         if (group == 0 || list == 0 || !SafeReadU32(list, count) || count == 0 || count > kMaxQuads)
            return;
         std::vector<int32_t> slots(count);
         if (!SafeCopy(slots.data(), reinterpret_cast<const void*>(list + 4), slots.size() * sizeof(int32_t)))
            return;
         const std::lock_guard lock(mutex);
         group_lists[group] = std::move(slots);
      }

      // ParticleUpdate (rcx = group, xmm1 = dt in seconds)
      inline void OnUpdate(safetyhook::Context& ctx)
      {
         const uintptr_t group = static_cast<uintptr_t>(ctx.rcx);
         const float dt = ctx.xmm1.f32[0];
         const std::lock_guard lock(mutex);
         if (std::isfinite(dt) && dt > 0.f)
         {
            Accum& accum = accums[group];
            accum.dt_sum += dt;
            accum.updates++;
         }
#if DEVELOPMENT
         auto& updates = diag_updates[group];
         updates.first++;
         updates.second += dt;
#endif
      }

      // LaunchParticle (rcx = group, edx = slot): the slot is a new particle, no history
      inline void OnLaunch(safetyhook::Context& ctx)
      {
         const std::lock_guard lock(mutex);
         accums[static_cast<uintptr_t>(ctx.rcx)].relaunched.insert(static_cast<uint32_t>(ctx.rdx));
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
         const uintptr_t r = batcher.load();
         uint32_t before = 0, after = 0;
         const bool have_before = r != 0 && SafeReadU32(r + 0x48, before);
         const uint64_t result = bitmap_hook.call<uint64_t>(a1, a2, a3, a4, a5, a6, a7, a8);
         if (have_before && SafeReadU32(r + 0x48, after) && after == before + 4 && before < kMaxVertices)
         {
            const int32_t object = current_object;
            const std::lock_guard lock(mutex);
            bitmaps.push_back({before, object, bitmap_orders[object]++});
         }
         return result;
      }

      // The particle group's begin (rcx = group): afterwards its quads' vertex range is known
      inline uint64_t BeginDetour(uint64_t a1)
      {
         const uint64_t result = begin_hook.call<uint64_t>(a1);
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
            Accum& accum = accums[record.group];
            record.dt_sum = accum.dt_sum;
            record.updates = accum.updates;
            record.relaunched = std::move(accum.relaunched);
            accum = Accum{};
            const auto live_it = begin_live.find(record.group);
            record.prev_live = live_it != begin_live.end() ? live_it->second : 0;
            begin_live[record.group] = record.live;
            groups.push_back(std::move(record));
         }
         return result;
      }

      inline bool FindSection(const uint8_t* base, const IMAGE_SECTION_HEADER* sections, WORD count, const char* name, Section& out)
      {
         for (WORD i = 0; i < count; i++)
         {
            if (strncmp(reinterpret_cast<const char*>(sections[i].Name), name, 8) == 0)
            {
               out.begin = base + sections[i].VirtualAddress;
               out.size = sections[i].Misc.VirtualSize;
               return true;
            }
         }
         return false;
      }

      // "48 89 ?? 5C": hex bytes, "??" is a wildcard. Returns the number of hits and the first one
      inline size_t ScanText(const Section& text, const char* signature, const uint8_t*& first)
      {
         std::vector<uint8_t> bytes;
         std::vector<bool> wildcard;
         for (const char* c = signature; *c != '\0';)
         {
            if (*c == ' ')
            {
               c++;
               continue;
            }
            if (c[0] == '?')
            {
               bytes.push_back(0);
               wildcard.push_back(true);
               c += 2;
            }
            else
            {
               bytes.push_back(static_cast<uint8_t>(std::stoul(std::string(c, 2), nullptr, 16)));
               wildcard.push_back(false);
               c += 2;
            }
         }
         size_t hits = 0;
         first = nullptr;
         const size_t length = bytes.size();
         if (text.size < length || length == 0)
            return 0;
         for (size_t i = 0; i + length <= text.size; i++)
         {
            size_t j = 0;
            while (j < length && (wildcard[j] || text.begin[i + j] == bytes[j]))
               j++;
            if (j == length && hits++ == 0)
               first = text.begin + i;
         }
         return hits;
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
      const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
      const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
      if (dos->e_magic != IMAGE_DOS_SIGNATURE || nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
      {
         Detail::Log(reshade::log::level::warning, "main module is not a x64 PE, hooks off");
         return;
      }
      Detail::Section text = {};
      if (!Detail::FindSection(base, IMAGE_FIRST_SECTION(nt), nt->FileHeader.NumberOfSections, ".text", text))
      {
         Detail::Log(reshade::log::level::warning, ".text not found, hooks off");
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
         const size_t hits = Detail::ScanText(text, target.signature, target.address);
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
      if (Detail::snapshot_done) // No upload this frame keeps the last known history
      {
         Detail::centres_previous = std::move(Detail::centres_current);
         Detail::rigids_previous = std::move(Detail::rigids_current);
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
      Detail::centres_current.clear();
      Detail::rigids_current.clear();
      Detail::bitmaps.clear();
      Detail::bitmap_orders.clear();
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
#if DEVELOPMENT
      if (Detail::frame % 300 == 0)
      {
         Detail::Log(reshade::log::level::info, std::format("vertices {}, bitmaps {} (history {}), groups {}, particles {}, relaunched {}, fit bad {}, outliers {}, gt samples {} mean {} max {} (1/1000)", g_vertices_last_frame, g_bitmaps_last_frame,
                                                            g_bitmaps_history_last_frame, g_groups_last_frame, g_particles_last_frame, g_relaunched_last_frame, g_fit_bad_last_frame, g_outliers_last_frame, g_gt_samples_last_frame, g_gt_mean_milli_last_frame, g_gt_max_milli_last_frame));
      }
#endif
   }

   // For the GPU side: the previous world position (xyz per vertex, the batcher's vertex index) of this frame's vertices. False before this frame's upload.
   inline bool GetPrevPositions(std::vector<float>& out_xyz, uint32_t& out_vertex_count, uint64_t& out_frame)
   {
      const std::lock_guard lock(Detail::mutex);
      if (Detail::snapshot_frame != Detail::frame || Detail::prev_count == 0 || Detail::prev_xyz.size() < static_cast<size_t>(Detail::prev_count) * 3)
         return false;
      out_xyz = Detail::prev_xyz;
      out_vertex_count = Detail::prev_count;
      out_frame = Detail::frame;
      return true;
   }

#else // Without SafetyHook nothing is hooked

   inline void Install() {}
   inline void OnFramePresented(SS2MotionHistory::DeviceState* = nullptr) {}
   inline bool GetPrevPositions(std::vector<float>&, uint32_t&, uint64_t&) { return false; }

#endif
} // namespace SS2SpriteHistory
