#pragma once

// Edits the final camera of player views, by hooking "FMinimalViewInfo::CalculateProjectionMatrixGivenView()" (UE 4.8+).
// "ULocalPlayer::GetProjectionData()" calls it after writing the view origin and rotation, for rendering and for world<->screen projections,
// so the scene and the widgets anchored to it follow the edits, while gameplay code (aim traces, audio listener, ...) keeps using the game's own camera.
// The function is found through the shape of that call, as it has no strings nor exports in shipping builds.
// Before 4.8 "ULocalPlayer::GetProjectionData()" built the projection itself, so that's the function hooked there, found through its two conversions of the FOV to radians.
// Nothing is scanned nor hooked until the feature is enabled.

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>
#include <unordered_map>
#include <utility>
#include <Windows.h>
#include "engine_version.hpp"
#include "game_id.h"
#include "head_tracking.hpp"

#if defined(ENABLE_SAFETYHOOK) && ENABLE_SAFETYHOOK && defined(_M_X64)
#define UE_CAMERA_HOOK_SUPPORTED 1
#include <safetyhook.hpp>
#else
#define UE_CAMERA_HOOK_SUPPORTED 0
#endif

namespace UE::CameraHook
{
   enum class Status : uint8_t
   {
      Disabled,
      Unsupported,       // Build without hooking support
      UnsupportedEngine, // Unknown engine version, or older than 4.8
      NotFound,
      Ambiguous,
      HookFailed,
      UnexpectedArguments,
      Hooked,
   };

   struct Settings
   {
      std::atomic<bool> enabled = false;
      // Views constrained to the camera's aspect ratio are extended to the whole viewport
      std::atomic<bool> remove_black_bars = true;
      // Views that aren't of the reference aspect ratio show at least all of what it would: wider ones keep its vertical FOV, narrower ones its horizontal FOV
      std::atomic<bool> fix_fov_scaling = true;

      // View space offset, applied on top of the game's camera
      std::atomic<float> yaw = 0.f;   // Degrees, positive looks right
      std::atomic<float> pitch = 0.f; // Degrees, positive looks up
      std::atomic<float> roll = 0.f;  // Degrees, positive tilts clockwise
      std::atomic<float> right = 0.f; // World units (cm)
      std::atomic<float> up = 0.f;
      std::atomic<float> forward = 0.f;
      // Meters. If above zero, the moved view is turned to keep the point at this distance along the game's view direction in the center of the screen.
      std::atomic<float> pivot_distance = 0.f;

      // Scale of the tracked head movement on each view axis. At 1 it's matched to the size of the screen and to the FOV; negative values invert it.
      std::atomic<float> head_scale_right = 1.f;
      std::atomic<float> head_scale_up = 1.f;
      std::atomic<float> head_scale_forward = 1.f;
      // World units. The head movement approaches it without ever passing it.
      std::atomic<float> head_max_offset = 30.f;
   };
   inline Settings settings;

   enum EditFlags : uint32_t
   {
      EditFlags_ValidLayout = 1 << 0,
      EditFlags_BlackBars = 1 << 1,
      EditFlags_BlackBarsRemoved = 1 << 2,
      EditFlags_FovScaling = 1 << 3,
      EditFlags_ViewOffset = 1 << 4,
      EditFlags_Pivot = 1 << 5,
      EditFlags_HeadTracking = 1 << 6,
   };

   // The aspect ratio games set their FOV for, when the view isn't constrained to the camera's own
   constexpr double reference_aspect_ratio = 16.0 / 9.0;
   constexpr double world_units_per_meter = 100.0;
   constexpr double max_head_tracking_gain = 16.0;
   // World movement per head movement of the last view, before the scale settings
   inline std::atomic<float> last_head_tracking_gain = 0.f;

   // Offsets in "FSceneViewProjectionData" (the view origin is first) and "FMinimalViewInfo"
   struct Layout
   {
      bool double_precision = false;
      uint16_t view_rotation = 0;
      uint16_t projection = 0;
      uint16_t view_rect = 0;
      uint16_t constrained_view_rect = 0;
      uint16_t size = 0;
      uint16_t fov = 0; // Zero if the view info isn't available
      // The view origin and rotation are a single world to view matrix (at "view_rotation")
      bool combined_view_matrix = false;
   };
   constexpr Layout layout_ue4_legacy = {false, 0x00, 0x40, 0x80, 0x90, 0xA0, 0, true}; // Before 4.8
   constexpr Layout layout_ue4 = {false, 0x10, 0x50, 0x90, 0xA0, 0xB0, 0x18};
   constexpr Layout layout_ue5 = {true, 0x20, 0xA0, 0x120, 0x130, 0x140, 0x30};
   constexpr Layout layout_ue5_4 = {true, 0x20, 0xA0, 0x120, 0x148, 0x158, 0x30}; // "CameraToViewTarget" sits between the two rectangles

   inline const Layout* GetLayout(const EngineVersion& version)
   {
      if (version.value < 408) return nullptr;
      if (version.major == 4) return &layout_ue4;
      return version.value < 504 ? &layout_ue5 : &layout_ue5_4;
   }

   template <typename T>
   inline uint32_t EditProjectionData(const Layout& layout, const uint8_t* view_info, uint8_t* projection_data)
   {
      using Matrix = T[4][4];
      T* const origin = reinterpret_cast<T*>(projection_data);
      Matrix& rotation = *reinterpret_cast<Matrix*>(projection_data + layout.view_rotation);
      Matrix& projection = *reinterpret_cast<Matrix*>(projection_data + layout.projection);
      // Min XY, Max XY
      const int32_t* const view_rect = reinterpret_cast<const int32_t*>(projection_data + layout.view_rect);
      int32_t* const constrained_view_rect = reinterpret_cast<int32_t*>(projection_data + layout.constrained_view_rect);
      uint32_t flags = 0;

      constexpr int32_t max_view_size = 1 << 16;
      const int32_t view_width = view_rect[2] - view_rect[0];
      const int32_t view_height = view_rect[3] - view_rect[1];
      const bool valid_rects = view_rect[0] >= 0 && view_rect[1] >= 0 && view_rect[2] <= max_view_size && view_rect[3] <= max_view_size && view_width > 0 && view_height > 0 &&
         constrained_view_rect[0] >= view_rect[0] && constrained_view_rect[1] >= view_rect[1] && constrained_view_rect[2] <= view_rect[2] && constrained_view_rect[3] <= view_rect[3] &&
         constrained_view_rect[2] > constrained_view_rect[0] && constrained_view_rect[3] > constrained_view_rect[1];
      // Perspective projection (possibly off center)
      const bool valid_projection = std::isfinite(projection[0][0]) && std::isfinite(projection[1][1]) && projection[0][0] > T(0) && projection[1][1] > T(0) &&
         projection[0][1] == T(0) && projection[0][2] == T(0) && projection[0][3] == T(0) && projection[1][0] == T(0) && projection[1][2] == T(0) && projection[1][3] == T(0) &&
         projection[2][3] == T(1) && projection[3][3] == T(0);

      if (valid_rects && valid_projection)
      {
         flags |= EditFlags_ValidLayout;
         const double view_aspect_ratio = double(view_width) / double(view_height);
         if (std::memcmp(view_rect, constrained_view_rect, sizeof(int32_t) * 4) != 0)
         {
            flags |= EditFlags_BlackBars;
            if (settings.remove_black_bars.load(std::memory_order_relaxed))
            {
               const double constrained_aspect_ratio = double(constrained_view_rect[2] - constrained_view_rect[0]) / double(constrained_view_rect[3] - constrained_view_rect[1]);
               // Keep the whole constrained image in view, and extend it on the axis that had the bars
               if (view_aspect_ratio > constrained_aspect_ratio)
                  projection[0][0] = T(projection[0][0] * constrained_aspect_ratio / view_aspect_ratio);
               else
                  projection[1][1] = T(projection[1][1] * view_aspect_ratio / constrained_aspect_ratio);
               std::memcpy(constrained_view_rect, view_rect, sizeof(int32_t) * 4);
               flags |= EditFlags_BlackBarsRemoved;
            }
         }
         else if (settings.fix_fov_scaling.load(std::memory_order_relaxed) && std::abs(view_aspect_ratio / reference_aspect_ratio - 1.0) > 1e-3)
         {
            // The game's FOV is the horizontal one at the reference aspect ratio. The engine either keeps that horizontal FOV, which crops the image vertically on wider views,
            // or keeps the vertical one it has at the reference aspect ratio, which crops it horizontally on narrower ones (the meaning of its FOV axis constraints changed between versions, so the result is checked instead).
            // Without the view info, the horizontal one is assumed to have been kept, as it's the engine's default.
            double horizontal_scale = double(projection[0][0]);
            bool known_scaling = true;
            if (view_info && layout.fov != 0)
            {
               float fov; // Horizontal, in degrees
               std::memcpy(&fov, view_info + layout.fov, sizeof(fov));
               horizontal_scale = fov > 1.f && fov < 179.f ? 1.0 / std::tan(double(fov) * 3.14159265358979323846 / 360.0) : 0.0;
               const bool horizontal_fov_kept = std::abs(double(projection[0][0]) - horizontal_scale) <= horizontal_scale * 1e-3;
               const bool vertical_fov_kept = std::abs(double(projection[1][1]) - horizontal_scale * reference_aspect_ratio) <= horizontal_scale * reference_aspect_ratio * 1e-3;
               known_scaling = horizontal_scale > 0.0 && (horizontal_fov_kept || vertical_fov_kept);
            }
            if (known_scaling)
            {
               // Nothing of the reference image is ever cropped: wider views extend it horizontally, narrower ones vertically
               const bool wider = view_aspect_ratio > reference_aspect_ratio;
               const double fixed_horizontal_scale = wider ? horizontal_scale * reference_aspect_ratio / view_aspect_ratio : horizontal_scale;
               const double fixed_vertical_scale = wider ? horizontal_scale * reference_aspect_ratio : horizontal_scale * view_aspect_ratio;
               if (std::abs(double(projection[0][0]) - fixed_horizontal_scale) > fixed_horizontal_scale * 1e-3 || std::abs(double(projection[1][1]) - fixed_vertical_scale) > fixed_vertical_scale * 1e-3)
               {
                  projection[0][0] = T(fixed_horizontal_scale);
                  projection[1][1] = T(fixed_vertical_scale);
                  flags |= EditFlags_FovScaling;
               }
            }
         }
      }

      constexpr double degrees_to_radians = 3.14159265358979323846 / 180.0;
      double yaw = settings.yaw.load(std::memory_order_relaxed);
      double pitch = settings.pitch.load(std::memory_order_relaxed);
      const double roll = settings.roll.load(std::memory_order_relaxed);
      double offset[3] = {settings.right.load(std::memory_order_relaxed), settings.up.load(std::memory_order_relaxed), settings.forward.load(std::memory_order_relaxed)};
      if ((flags & EditFlags_ValidLayout) != 0 && HeadTracking::output.active.load(std::memory_order_relaxed))
      {
         // The screen shows the FOV of the game within a smaller angle of the player's own view, which shrinks the image, and the parallax of a view movement with it.
         // Scaling the head movement by the ratio between the two (as tangents) gives objects the parallax they'd have if they really were at their distance from the player.
         // The FOV is the one of the final projection, so the movement also shrinks as the game zooms in.
         const double view_width_fraction = double(constrained_view_rect[2] - constrained_view_rect[0]) / double(view_width);
         const double screen_half_width = 0.5 * HeadTracking::output.screen_width.load(std::memory_order_relaxed) * view_width_fraction;
         const double viewing_distance = HeadTracking::output.viewing_distance.load(std::memory_order_relaxed);
         const double gain = viewing_distance / (screen_half_width * double(projection[0][0]));
         if (std::isfinite(gain) && gain > 0.0)
         {
            const double world_units_per_millimeter = world_units_per_meter / 1000.0 * (std::min)(gain, max_head_tracking_gain);
            const double head_offset[3] = {
               HeadTracking::output.right.load(std::memory_order_relaxed) * world_units_per_millimeter * settings.head_scale_right.load(std::memory_order_relaxed),
               HeadTracking::output.up.load(std::memory_order_relaxed) * world_units_per_millimeter * settings.head_scale_up.load(std::memory_order_relaxed),
               HeadTracking::output.forward.load(std::memory_order_relaxed) * world_units_per_millimeter * settings.head_scale_forward.load(std::memory_order_relaxed)};
            const double max_offset = settings.head_max_offset.load(std::memory_order_relaxed);
            for (int i = 0; i < 3; ++i)
               offset[i] += max_offset > 0.0 ? max_offset * std::tanh(head_offset[i] / max_offset) : head_offset[i];
            last_head_tracking_gain.store(float(gain), std::memory_order_relaxed);
            flags |= EditFlags_HeadTracking;
         }
      }
      // Distance of the pivot from the moved view, along the game's view direction
      const double pivot_depth = double(settings.pivot_distance.load(std::memory_order_relaxed)) * world_units_per_meter - offset[2];
      const bool pivot = settings.pivot_distance.load(std::memory_order_relaxed) > 0.f && pivot_depth > 1.0 && (offset[0] != 0.0 || offset[1] != 0.0);
      if (pivot)
      {
         yaw += std::atan2(-offset[0], pivot_depth) / degrees_to_radians;
         pitch += std::atan2(-offset[1], std::hypot(offset[0], pivot_depth)) / degrees_to_radians;
      }
      if (yaw != 0.0 || pitch != 0.0 || roll != 0.0 || offset[0] != 0.0 || offset[1] != 0.0 || offset[2] != 0.0)
      {
         // World to view rotation (row vectors), with the view space being X right, Y up and Z forward
         bool valid_rotation = rotation[3][3] == T(1);
         for (int i = 0; i < 3 && valid_rotation; ++i)
         {
            const double length_squared = double(rotation[i][0]) * rotation[i][0] + double(rotation[i][1]) * rotation[i][1] + double(rotation[i][2]) * rotation[i][2];
            valid_rotation = rotation[i][3] == T(0) && std::abs(length_squared - 1.0) < 1e-3;
         }
         // In a combined matrix the last row is the world's origin in view space
         const T* const position = layout.combined_view_matrix ? rotation[3] : origin;
         if (valid_rotation && std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2]))
         {
            const double cy = std::cos(yaw * degrees_to_radians), sy = std::sin(yaw * degrees_to_radians);
            const double cp = std::cos(pitch * degrees_to_radians), sp = std::sin(pitch * degrees_to_radians);
            const double cr = std::cos(roll * degrees_to_radians), sr = std::sin(roll * degrees_to_radians);
            // Yaw, then pitch, then roll, each around the axes left by the previous one
            const double yaw_matrix[3][3] = {{cy, 0.0, sy}, {0.0, 1.0, 0.0}, {-sy, 0.0, cy}};
            const double pitch_matrix[3][3] = {{1.0, 0.0, 0.0}, {0.0, cp, sp}, {0.0, -sp, cp}};
            const double roll_matrix[3][3] = {{cr, sr, 0.0}, {-sr, cr, 0.0}, {0.0, 0.0, 1.0}};
            double yaw_pitch_matrix[3][3], offset_matrix[3][3];
            for (int i = 0; i < 3; ++i)
               for (int j = 0; j < 3; ++j)
                  yaw_pitch_matrix[i][j] = yaw_matrix[i][0] * pitch_matrix[0][j] + yaw_matrix[i][1] * pitch_matrix[1][j] + yaw_matrix[i][2] * pitch_matrix[2][j];
            for (int i = 0; i < 3; ++i)
               for (int j = 0; j < 3; ++j)
                  offset_matrix[i][j] = yaw_pitch_matrix[i][0] * roll_matrix[0][j] + yaw_pitch_matrix[i][1] * roll_matrix[1][j] + yaw_pitch_matrix[i][2] * roll_matrix[2][j];

            for (int i = 0; i < (layout.combined_view_matrix ? 4 : 3); ++i)
            {
               double row[3] = {double(rotation[i][0]), double(rotation[i][1]), double(rotation[i][2])};
               if (i == 3)
               {
                  // View space positions move the opposite way of the view
                  for (int j = 0; j < 3; ++j)
                     row[j] -= offset[j];
               }
               else if (!layout.combined_view_matrix)
               {
                  // The columns are the view axes in world space
                  origin[i] = T(double(origin[i]) + row[0] * offset[0] + row[1] * offset[1] + row[2] * offset[2]);
               }
               for (int j = 0; j < 3; ++j)
                  rotation[i][j] = T(row[0] * offset_matrix[0][j] + row[1] * offset_matrix[1][j] + row[2] * offset_matrix[2][j]);
            }
            flags |= EditFlags_ViewOffset | (pivot ? EditFlags_Pivot : 0);
         }
      }
      return flags;
   }

   struct Target
   {
      const uint8_t* function = nullptr;
      const uint8_t* call_site = nullptr;
      Status status = Status::NotFound; // Why "function" is null
   };

   namespace Detail
   {
      // Length of an instruction that loads the 1st (rcx), 3rd (r8) or 4th (r9) argument register from the stack or another register, or 0.
      inline size_t MatchArgumentLoad(const uint8_t* code, size_t size, uint32_t& argument_mask)
      {
         if (size < 3) return 0;
         const uint8_t rex = code[0], opcode = code[1], modrm = code[2];
         const uint8_t mod = modrm >> 6, reg = (modrm >> 3) & 7, rm = modrm & 7;
         // [rsp + disp] or [rbp + disp]
         size_t memory_length = 0;
         if (mod == 1) memory_length = rm == 4 ? 5 : (rm == 5 ? 4 : 0);
         else if (mod == 2) memory_length = rm == 4 ? 8 : (rm == 5 ? 7 : 0);
         if (rm == 4 && memory_length != 0 && (size < 4 || code[3] != 0x24)) memory_length = 0;

         size_t length = 0;
         if (rex == 0x48 && opcode == 0x8D && reg == 1) // lea rcx, [stack]
         {
            length = memory_length;
            argument_mask = 1 << 0;
         }
         else if (rex == 0x4C && (opcode == 0x8B || opcode == 0x8D) && reg <= 1 && mod != 3) // mov/lea r8/r9, [stack]
         {
            length = memory_length;
            argument_mask = 1 << (1 + reg);
         }
         else if ((rex == 0x4C || rex == 0x4D) && opcode == 0x8B && mod == 3 && reg <= 1) // mov r8/r9, reg
         {
            length = 3;
            argument_mask = 1 << (1 + reg);
         }
         else if ((rex == 0x49 || rex == 0x4D) && opcode == 0x89 && mod == 3 && rm <= 1) // mov r8/r9, reg
         {
            length = 3;
            argument_mask = 1 << (1 + rm);
         }
         return length <= size ? length : 0;
      }

      // Length of "movzx edx, byte ptr [reg + disp]" (the 2nd argument, a byte member of an object), or 0.
      inline size_t MatchByteArgumentLoad(const uint8_t* code, size_t size)
      {
         const size_t prefix = (size > 0 && code[0] == 0x41) ? 1 : 0;
         if (size < prefix + 4 || code[prefix] != 0x0F || code[prefix + 1] != 0xB6) return 0;
         const uint8_t modrm = code[prefix + 2];
         const uint8_t mod = modrm >> 6, reg = (modrm >> 3) & 7, rm = modrm & 7;
         if (reg != 2 || (mod != 1 && mod != 2)) return 0;
         size_t length = prefix + 3 + (mod == 1 ? 1 : 4);
         if (rm == 4)
         {
            if (code[prefix + 3] != 0x24) return 0;
            ++length;
         }
         return length <= size ? length : 0;
      }

      struct TargetSites
      {
         uint32_t count = 0;
         uint32_t count_after_branch = 0;
         const uint8_t* call_site = nullptr;
      };

      inline void FindCallSites(const EngineVersionDetail::Image& image, const uint8_t* code, size_t size, std::unordered_map<const uint8_t*, TargetSites>& targets)
      {
         constexpr size_t margin = 48; // Covers the longest instruction sequence read before and after the byte argument load
         if (size <= margin * 2) return;
         const uint8_t* const end = code + size - margin;
         for (const uint8_t* opcode = code + margin; opcode < end; ++opcode)
         {
            opcode = static_cast<const uint8_t*>(std::memchr(opcode, 0x0F, end - opcode));
            if (!opcode) break;
            if (opcode[1] != 0xB6) continue;

            for (const uint8_t* first = opcode[-1] == 0x41 ? opcode - 1 : opcode; first <= opcode; ++first)
            {
               const size_t length = MatchByteArgumentLoad(first, margin);
               if (length == 0) continue;

               // The other three arguments are loaded right before or after it, in any order, and then the function is called
               uint32_t loaded_mask = 0;
               int loaded_count = 0;
               const uint8_t* call = first + length;
               while (loaded_count < 3)
               {
                  uint32_t argument_mask = 0;
                  const size_t argument_length = MatchArgumentLoad(call, margin, argument_mask);
                  if (argument_length == 0 || (loaded_mask & argument_mask) != 0) break;
                  loaded_mask |= argument_mask;
                  call += argument_length;
                  ++loaded_count;
               }
               if (call[0] != 0xE8) continue;
               const uint8_t* begin = first;
               while (loaded_count < 3)
               {
                  bool found = false;
                  for (const size_t argument_length : {size_t(3), size_t(4), size_t(5), size_t(7), size_t(8)})
                  {
                     uint32_t argument_mask = 0;
                     if (size_t(begin - code) < argument_length || MatchArgumentLoad(begin - argument_length, argument_length, argument_mask) != argument_length || (loaded_mask & argument_mask) != 0) continue;
                     loaded_mask |= argument_mask;
                     begin -= argument_length;
                     ++loaded_count;
                     found = true;
                     break;
                  }
                  if (!found) break;
               }
               if (loaded_mask != 0b111 || begin - code < 6) continue;

               const uint8_t* const function = image.ResolveCall(call);
               if (!function || (reinterpret_cast<uintptr_t>(function) & 0xF) != 0) continue;

               // The call is the body of an "if" (it's skipped for stereo views)
               const bool after_branch = (begin[-6] == 0x0F && (begin[-5] == 0x84 || begin[-5] == 0x85)) || begin[-2] == 0x74 || begin[-2] == 0x75;
               auto& sites = targets[function];
               ++sites.count;
               if (after_branch)
               {
                  ++sites.count_after_branch;
                  sites.call_site = call;
               }
               break;
            }
         }
      }
   }

   inline Target FindTarget(HMODULE module)
   {
      using namespace EngineVersionDetail;
      Target result;
#if defined(_M_X64)
      const auto* base = reinterpret_cast<const uint8_t*>(module);
      if (!IsReadable(base, sizeof(IMAGE_DOS_HEADER))) return result;
      const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
      if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 1024 * 1024) return result;
      const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
      if (!IsReadable(nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
         nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt->FileHeader.NumberOfSections > 96) return result;
      const Image image{base, nt->OptionalHeader.SizeOfImage};
      const auto* sections = IMAGE_FIRST_SECTION(nt);
      if (!image.Contains(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections) ||
         !IsReadable(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections)) return result;

      std::unordered_map<const uint8_t*, Detail::TargetSites> targets;
      for (unsigned section_index = 0; section_index < nt->FileHeader.NumberOfSections; ++section_index)
      {
         const auto& section = sections[section_index];
         if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 || section.VirtualAddress >= image.size) continue;
         const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
         const auto* code = base + section.VirtualAddress;
         if (!IsReadable(code, size)) continue;
         Detail::FindCallSites(image, code, size, targets);
      }

      // Generic helpers that happen to be called with the same argument shape have many call sites, this function only has the player view one (and possibly the UMG viewport widget)
      for (const auto& [function, sites] : targets)
      {
         if (sites.count_after_branch == 0 || sites.count > 2) continue;
         if (result.function)
         {
            result = {};
            result.status = Status::Ambiguous;
            return result;
         }
         result.function = function;
         result.call_site = sites.call_site;
      }
#else
      (void)module;
#endif
      return result;
   }

   namespace Detail
   {
      // Start of the function that holds an address, from the exception table of the image (functions split in several ranges chain back to their first one), or null.
      inline const uint8_t* FindFunctionStart(const EngineVersionDetail::Image& image, const IMAGE_NT_HEADERS64* nt, const uint8_t* address)
      {
         using namespace EngineVersionDetail;
         const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
         const auto* const functions = reinterpret_cast<const RUNTIME_FUNCTION*>(image.base + directory.VirtualAddress);
         const size_t count = directory.Size / sizeof(RUNTIME_FUNCTION);
         if (count == 0 || !image.Contains(functions, directory.Size) || !IsReadable(functions, directory.Size) || address < image.base) return nullptr;
         const uint64_t offset = address - image.base;

         size_t first = 0, last = count;
         while (first < last)
         {
            const size_t middle = first + (last - first) / 2;
            if (functions[middle].EndAddress <= offset) first = middle + 1;
            else last = middle;
         }
         if (first == count || functions[first].BeginAddress > offset) return nullptr;

         RUNTIME_FUNCTION function = functions[first];
         for (int depth = 0; depth < 32; ++depth)
         {
            const uint8_t* const unwind_info = image.base + function.UnwindData;
            if (!image.Contains(unwind_info, 4) || !IsReadable(unwind_info, 4)) return nullptr;
            if (((unwind_info[0] >> 3) & UNW_FLAG_CHAININFO) == 0) return image.base + function.BeginAddress;
            // The parent range follows the unwind codes (an even number of two byte slots)
            const uint8_t* const parent = unwind_info + 4 + ((size_t(unwind_info[2]) + 1) & ~size_t(1)) * 2;
            if (!image.Contains(parent, sizeof(function)) || !IsReadable(parent, sizeof(function))) return nullptr;
            std::memcpy(&function, parent, sizeof(function));
         }
         return nullptr;
      }

      // The float that "mulss xmm, dword ptr [rip + disp32]" multiplies by, if that's what's at "code"
      inline bool MatchConstantMultiply(const EngineVersionDetail::Image& image, const uint8_t* code, uint32_t& constant, size_t& length)
      {
         if (code[0] != 0xF3) return false;
         const size_t rex = (code[1] & 0xF0) == 0x40 ? 1 : 0;
         if (code[1 + rex] != 0x0F || code[2 + rex] != 0x59 || (code[3 + rex] & 0xC7) != 0x05) return false;
         length = 8 + rex;
         int32_t displacement;
         std::memcpy(&displacement, code + 4 + rex, sizeof(displacement));
         const uint8_t* const address = code + length + displacement;
         if (!image.Contains(address, sizeof(constant)) || !EngineVersionDetail::IsReadable(address, sizeof(constant))) return false;
         std::memcpy(&constant, address, sizeof(constant));
         return true;
      }

      // Whether a function starts by returning if its second argument is null, and then if a pointer member of its first one is:
      // "test rdx, rdx", "je", "cmp qword ptr [reg + disp8], 0", "je"
      inline bool StartsWithTwoNullChecks(const EngineVersionDetail::Image& image, const uint8_t* function)
      {
         constexpr size_t prologue_size = 96, checks_size = 20;
         if (!image.Contains(function, prologue_size + checks_size) || !EngineVersionDetail::IsReadable(function, prologue_size + checks_size)) return false;
         for (size_t i = 0; i < prologue_size; ++i)
         {
            const uint8_t* code = function + i;
            if (code[0] != 0x48 || code[1] != 0x85 || code[2] != 0xD2) continue;
            if (code[3] == 0x74) code += 5;
            else if (code[3] == 0x0F && code[4] == 0x84) code += 9;
            else continue;
            if ((code[0] == 0x48 || code[0] == 0x49) && code[1] == 0x83 && (code[2] & 0xF8) == 0x78 && (code[2] & 7) != 4 && code[4] == 0x00 && (code[5] == 0x74 || (code[5] == 0x0F && code[6] == 0x84))) return true;
         }
         return false;
      }

      // Places that turn a FOV in degrees into half of it in radians: "FOV * PI / 360", either as two multiplies (by PI and by 1 / 360) or as one by their product
      inline void FindFovConversions(const EngineVersionDetail::Image& image, const uint8_t* code, size_t size, std::vector<const uint8_t*>& conversions)
      {
         constexpr uint32_t pi = 0x40490FDB, inverse_360 = 0x3B360B61, pi_over_360 = 0x3C0EFA35;
         constexpr size_t margin = 64, max_multiplies_distance = 40;
         if (size <= margin * 2) return;
         const uint8_t* const end = code + size - margin;
         for (const uint8_t* first = code + margin; first < end; ++first)
         {
            first = static_cast<const uint8_t*>(std::memchr(first, 0xF3, end - first));
            if (!first) break;
            uint32_t constant;
            size_t length;
            if (!MatchConstantMultiply(image, first, constant, length)) continue;
            if (constant == pi_over_360)
            {
               conversions.push_back(first);
               continue;
            }
            if (constant != pi) continue;
            for (const uint8_t* second = first + length; second <= first + max_multiplies_distance; ++second)
            {
               if (MatchConstantMultiply(image, second, constant, length) && constant == inverse_360)
               {
                  conversions.push_back(first);
                  break;
               }
            }
         }
      }

#if defined(_M_X64)
      inline void CollectFovConversions(const EngineVersionDetail::Image& image, const IMAGE_NT_HEADERS64* nt, std::vector<const uint8_t*>& conversions)
      {
         using namespace EngineVersionDetail;
         const auto* sections = IMAGE_FIRST_SECTION(nt);
         for (unsigned section_index = 0; section_index < nt->FileHeader.NumberOfSections; ++section_index)
         {
            const auto& section = sections[section_index];
            if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 || section.VirtualAddress >= image.size) continue;
            const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
            const auto* code = image.base + section.VirtualAddress;
            if (!IsReadable(code, size)) continue;
            FindFovConversions(image, code, size, conversions);
         }
      }
#endif
   }

   namespace Detail
   {
      // Calls to the given functions that pass a byte on the stack by pointer as the second argument: "mov byte ptr [rsp + disp8], reg" and "lea rdx, [rsp + disp8]" shortly before the call
      inline void FindByPointerCallSites(const uint8_t* code, size_t size, const std::unordered_map<const uint8_t*, uint32_t>& functions, std::unordered_map<const uint8_t*, const uint8_t*>& call_sites)
      {
         constexpr size_t margin = 48; // What is read before the call
         if (size <= margin + 5) return;
         const uint8_t* const end = code + size - 5;
         for (const uint8_t* call = code + margin; call < end; ++call)
         {
            call = static_cast<const uint8_t*>(std::memchr(call, 0xE8, end - call));
            if (!call) break;
            int32_t displacement;
            std::memcpy(&displacement, call + 1, sizeof(displacement));
            const uint8_t* const function = call + 5 + displacement;
            if (functions.find(function) == functions.end()) continue;

            for (const uint8_t* load = call - margin; load + 5 <= call; ++load)
            {
               if (load[0] != 0x48 || load[1] != 0x8D || load[2] != 0x54 || load[3] != 0x24) continue;
               const uint8_t stack_offset = load[4];
               bool stored = false;
               for (const uint8_t* store = call - margin; store + 4 <= call && !stored; ++store)
                  stored = store[0] == 0x88 && (store[1] & 0xC7) == 0x44 && store[2] == 0x24 && store[3] == stack_offset;
               if (stored)
               {
                  call_sites[function] = call;
                  break;
               }
            }
         }
      }
   }

   // Finds the function that builds the projection of player views as the one that converts the FOV to radians twice, once for the views constrained to an aspect ratio and once for the others.
   // Before 4.8 that's "ULocalPlayer::GetProjectionData()", which starts by returning if it got no viewport or has no player controller.
   // From 4.8 it's "FMinimalViewInfo::CalculateProjectionMatrixGivenView()", told apart by a call that passes it the axis constraint by pointer, as the UE4 versions that aren't found through the shape of the by value call do.
   inline Target FindTargetFromFovConversions(HMODULE module, bool before_4_8)
   {
      using namespace EngineVersionDetail;
      Target result;
#if defined(_M_X64)
      const auto* base = reinterpret_cast<const uint8_t*>(module);
      if (!IsReadable(base, sizeof(IMAGE_DOS_HEADER))) return result;
      const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
      if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 1024 * 1024) return result;
      const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
      if (!IsReadable(nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
         nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt->FileHeader.NumberOfSections > 96) return result;
      const Image image{base, nt->OptionalHeader.SizeOfImage};
      const auto* sections = IMAGE_FIRST_SECTION(nt);
      if (!image.Contains(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections) ||
         !IsReadable(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections)) return result;

      std::vector<const uint8_t*> conversions;
      Detail::CollectFovConversions(image, nt, conversions);

      std::unordered_map<const uint8_t*, uint32_t> functions;
      for (const uint8_t* conversion : conversions)
      {
         if (const uint8_t* function = Detail::FindFunctionStart(image, nt, conversion))
            ++functions[function];
      }
      std::unordered_map<const uint8_t*, const uint8_t*> call_sites;
      if (!before_4_8)
      {
         for (auto iterator = functions.begin(); iterator != functions.end();)
            iterator = iterator->second == 2 ? std::next(iterator) : functions.erase(iterator);
         for (unsigned section_index = 0; section_index < nt->FileHeader.NumberOfSections && !functions.empty(); ++section_index)
         {
            const auto& section = sections[section_index];
            if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 || section.VirtualAddress >= image.size) continue;
            const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
            const auto* code = base + section.VirtualAddress;
            if (!IsReadable(code, size)) continue;
            Detail::FindByPointerCallSites(code, size, functions, call_sites);
         }
      }
      for (const auto& [function, count] : functions)
      {
         if (count != 2) continue;
         const uint8_t* call_site = nullptr;
         if (before_4_8)
         {
            if (!Detail::StartsWithTwoNullChecks(image, function)) continue;
         }
         else
         {
            const auto found = call_sites.find(function);
            if (found == call_sites.end()) continue;
            call_site = found->second;
         }
         if (result.function)
         {
            result = {};
            result.status = Status::Ambiguous;
            return result;
         }
         result.function = function;
         result.call_site = call_site;
      }
#else
      (void)module;
#endif
      return result;
   }

   // Abzu: its cameras take a vertical FOV, and turn it into the horizontal one of the engine for the aspect ratio of the viewport, capped at 100 degrees:
   // "FOV = min(2 * atan(tan(VerticalFOV / 2) * AspectRatio), 100)".
   // That's Hor+ until the cap, and Vert- past it. The FOV fix above expects the horizontal FOV of the reference aspect ratio instead, so it'd extend the FOV twice.
   // The conversion is redone with the reference aspect ratio, so the view info keeps the FOV the game has at 16:9 (and its cap), and the FOV fix extends it.
   // Its other uses of the aspect ratio (e.g. the horizontal framing of the player) are left as they are.
   namespace Abzu
   {
      // Offsets in the camera settings (the second argument) and in "FMinimalViewInfo" (the third)
      constexpr size_t settings_vertical_fov = 0x18;
      constexpr size_t view_info_fov = 0x18;
      constexpr float max_fov = 100.f;

      // "movss xmm0, [rbx + 0x18]", "mulss xmm0, [rip + PI / 360]", "call tanf", "mulss xmm0, xmm7" (the aspect ratio), "call atanf", "mulss xmm0, [rip + 180 / PI]"
      inline bool MatchFovConversion(const EngineVersionDetail::Image& image, const uint8_t* code)
      {
         constexpr uint8_t load[] = {0xF3, 0x0F, 0x10, 0x43, uint8_t(settings_vertical_fov)};
         constexpr uint8_t multiply_aspect_ratio[] = {0xF3, 0x0F, 0x59, 0xC7};
         constexpr uint32_t pi_over_360 = 0x3C0EFA35;
         if (std::memcmp(code, load, sizeof(load)) != 0) return false;
         uint32_t constant;
         size_t length;
         if (!Detail::MatchConstantMultiply(image, code + 5, constant, length) || length != 8 || constant != pi_over_360) return false;
         return code[13] == 0xE8 && std::memcmp(code + 18, multiply_aspect_ratio, sizeof(multiply_aspect_ratio)) == 0 && code[22] == 0xE8 && code[27] == 0xF3 && code[28] == 0x0F && code[29] == 0x59 && code[30] == 0x05;
      }

      inline Target FindTarget(HMODULE module)
      {
         using namespace EngineVersionDetail;
         Target result;
#if defined(_M_X64)
         const auto* base = reinterpret_cast<const uint8_t*>(module);
         if (!IsReadable(base, sizeof(IMAGE_DOS_HEADER))) return result;
         const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
         if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 1024 * 1024) return result;
         const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
         if (!IsReadable(nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
            nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt->FileHeader.NumberOfSections > 96) return result;
         const Image image{base, nt->OptionalHeader.SizeOfImage};
         const auto* sections = IMAGE_FIRST_SECTION(nt);
         if (!image.Contains(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections) ||
            !IsReadable(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections)) return result;

         constexpr size_t match_size = 31;
         for (unsigned section_index = 0; section_index < nt->FileHeader.NumberOfSections; ++section_index)
         {
            const auto& section = sections[section_index];
            if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 || section.VirtualAddress >= image.size) continue;
            const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
            const auto* code = base + section.VirtualAddress;
            if (size <= match_size || !IsReadable(code, size)) continue;
            const uint8_t* const end = code + size - match_size;
            for (const uint8_t* match = code; match < end; ++match)
            {
               match = static_cast<const uint8_t*>(std::memchr(match, 0xF3, end - match));
               if (!match) break;
               if (!MatchFovConversion(image, match)) continue;
               const uint8_t* const function = Detail::FindFunctionStart(image, nt, match);
               if (!function || function == result.function) continue;
               if (result.function)
               {
                  result = {};
                  result.status = Status::Ambiguous;
                  return result;
               }
               result.function = function;
               result.call_site = match; // The conversion itself
            }
         }
#else
         (void)module;
#endif
         return result;
      }
   }

   struct State
   {
      std::atomic<Status> status = Status::Disabled;
      std::atomic<bool> install_attempted = false;
      const Layout* layout = nullptr;
      bool legacy = false; // Hooked on "ULocalPlayer::GetProjectionData()"
      uintptr_t function_offset = 0; // From the executable's base
      uintptr_t call_site_offset = 0;
      std::atomic<bool> arguments_checked = false;
      std::atomic<uint32_t> calls = 0;
      std::atomic<uint32_t> last_flags = 0;
      // Game specific hook, for games that pre-scale their FOV with the aspect ratio (see "Abzu")
      std::atomic<Status> game_fov_status = Status::Disabled;
      uintptr_t game_fov_function_offset = 0;
      std::atomic<uint32_t> game_fov_calls = 0;
#if UE_CAMERA_HOOK_SUPPORTED
      SafetyHookInline hook;
      SafetyHookInline game_fov_hook;
      std::vector<SafetyHookMid> ue3_hooks;
#endif
   };
   inline State state;

#if UE_CAMERA_HOOK_SUPPORTED
   // UE3 builds the matrix in ULocalPlayer::CalcSceneView and sometimes also in FastProject and FastDeProject.
   // Edit the unconstrained projection in all three so world and screen coordinates still agree.
   namespace UE3
   {
      inline bool Enabled()
      {
         return state.status.load(std::memory_order_relaxed) == Status::Hooked && settings.enabled.load(std::memory_order_relaxed);
      }

      // Offset of ACamera::ConstrainedAspectRatio from its bConstrainAspectRatio bitfield, as read by the constrained projection.
      inline int32_t camera_aspect_offset = 0;
      // Set by the aspect constraint hook when it extends a camera constrained to its own aspect ratio (e.g. cinematics).
      // The game would have built that projection from the camera's aspect ratio and a horizontal FOV, so it becomes the reference.
      // The projection hook in the same function consumes it, on the same thread.
      inline thread_local float constrained_aspect_ratio = 0.f;

      inline float ReferenceAspectRatio()
      {
         const float constrained = std::exchange(constrained_aspect_ratio, 0.f);
         return constrained > 0.f ? constrained : float(reference_aspect_ratio);
      }

      // MaintainXFOV gives (1, width / height), MaintainYFOV gives (height / width, 1).
      // With MaintainXFOV the game supplies a horizontal FOV at 16:9. Keep that view's vertical FOV at every aspect ratio.
      // MaintainYFOV (e.g. set in the ini) already keeps a vertical FOV, so leave it alone, unless the camera was constrained.
      inline void FixAxes(float& x, float& y, bool vertical_fov = false)
      {
         const bool constrained = constrained_aspect_ratio > 0.f;
         const float reference = ReferenceAspectRatio();
         if (!Enabled() || !settings.fix_fov_scaling.load(std::memory_order_relaxed)) return;
         if ((!constrained && x != 1.f) || !(x > 0.f && y > 0.f)) return;
         const float aspect = y / x;
         if (!std::isfinite(aspect) || aspect <= 0.f) return;
         // Get Even already converted the FOV to vertical assuming 16:9
         y = vertical_fov ? reference / float(reference_aspect_ratio) : reference;
         x = y / aspect;
         state.calls.fetch_add(1, std::memory_order_relaxed);
      }

      // Shadows of the Damned uses the older FPerspectiveMatrix(HalfFOV, Width, Height, MinZ).
      inline void FixHorizontalFov(SafetyHookContext& ctx)
      {
         const float reference = ReferenceAspectRatio();
         if (!Enabled() || !settings.fix_fov_scaling.load(std::memory_order_relaxed)) return;
         float& half_fov = ctx.xmm1.f32[0];
         const float width = ctx.xmm2.f32[0], height = ctx.xmm3.f32[0];
         if (!(half_fov > 0.f && half_fov < 1.5707963f && width > 0.f && height > 0.f)) return;
         const float aspect = width / height;
         if (!std::isfinite(aspect) || aspect <= 0.f) return;
         if (aspect != reference) half_fov = std::atan(std::tan(half_fov) * (aspect / reference));
         state.calls.fetch_add(1, std::memory_order_relaxed);
      }

      struct Site
      {
         const uint8_t* address;
         safetyhook::MidHookFn detour;
         const char* target = "projection";
      };

      // Start at the conversion of the camera FOV to half radians. Only accept the branch that
      // tests the same AspectRatioAxisConstraint byte for MajorAxisFOV (2) and MaintainXFOV (1).
      inline Site FindSite(const uint8_t* fov, uint32_t game_id)
      {
         using EngineVersionDetail::Matches;
         if (game_id == GAME_SHADOWS_OF_THE_DAMNED)
         {
            // Effective width includes the viewport's pixel aspect ratio. Hook after the arguments are ready.
            constexpr std::array pattern = {0xF3, 0x44, 0x0F, 0x59, 0x0D, -1, -1, -1, -1, 0xF3, 0x0F, 0x10, 0x05, -1, -1, -1, -1,
               0xF3, 0x0F, 0x11, 0x44, 0x24, 0x20, 0x0F, 0x28, 0xDE, 0x41, 0x0F, 0x28, 0xC9, 0x48, 0x8D, 0x8D, -1, -1, -1, -1, 0xE8};
            if (Matches(fov, 64, pattern)) return {fov + 30, FixHorizontalFov};
            return {};
         }

         for (const uint8_t* test = fov + 8; test < fov + 96; ++test)
         {
            if (test[0] != 2 || test[1] != 0x74 || test[2] < 9 || test[2] > 11) continue;
            const uint8_t* branch = test + test[2];
            if (branch[0] != 1 || branch[1] != 0x75 || branch[2] < 24 || branch[2] > 40) continue;
            const uint8_t* cmp = test + 3;
            if (std::memcmp(cmp, cmp - test[2], test[2] - 3) != 0) continue;
            if (*cmp == 0x41) ++cmp;
            if (cmp[0] != 0x80 || (cmp[1] & 0xF8) != 0xB8 || branch - cmp != ((cmp[1] & 7) == 4 ? 7 : 6)) continue;

            // Both arms divide the viewport dimensions, then join before building FPerspectiveMatrix.
            const uint8_t* jump = branch + 3 + branch[2] - 2;
            if (jump[0] != 0xEB || jump[1] < 20 || jump[1] > 40) continue;
            const uint8_t* join = jump + 2 + jump[1];
            if (game_id == GAME_GET_EVEN)
            {
               // Get Even optionally converts the FOV to vertical itself (atan(tan(HalfFOV) * 9 / 16)).
               constexpr std::array pattern = {0xF3, 0x0F, 0x5E, 0xF0, 0x85, 0xC9, 0x74, 0x3A, 0x41, 0x0F, 0x28, 0xC4, 0xE8};
               if (std::memcmp(jump - 4, "\xF3\x0F\x5E\xF8", 4) == 0 && Matches(join - 4, 64, pattern))
                  return {join, [](SafetyHookContext& ctx) { FixAxes(ctx.xmm6.f32[0], ctx.xmm7.f32[0], uint32_t(ctx.rcx) != 0); }};
               continue;
            }

            // X is in xmm3, Y is the result of the first division, passed as the fifth argument on the stack.
            if (std::memcmp(join, "\xF3\x0F\x10\x05", 4) != 0) continue;
            const std::string_view second_arm(reinterpret_cast<const char*>(jump + 2), jump[1]);
            const std::string_view arguments(reinterpret_cast<const char*>(join), 40);
            if (!second_arm.contains("\xF3\x0F\x5E\xD8")) continue;
            if (std::memcmp(jump - 4, "\xF3\x0F\x5E\xD0", 4) == 0 && arguments.contains("\xF3\x0F\x11\x54\x24\x20"))
               return {join, [](SafetyHookContext& ctx) { FixAxes(ctx.xmm3.f32[0], ctx.xmm2.f32[0]); }};
            if (std::memcmp(jump - 4, "\xF3\x0F\x5E\xC8", 4) == 0 && arguments.contains("\xF3\x0F\x11\x4C\x24\x20"))
               return {join, [](SafetyHookContext& ctx) { FixAxes(ctx.xmm3.f32[0], ctx.xmm1.f32[0]); }};
            if (std::memcmp(jump - 5, "\xF3\x44\x0F\x5E\xF8", 5) == 0 && arguments.contains("\xF3\x44\x0F\x11\x7C\x24\x20"))
               return {join, [](SafetyHookContext& ctx) { FixAxes(ctx.xmm3.f32[0], ctx.xmm15.f32[0]); }};
         }
         return {};
      }

      // The null camera check and the bConstrainAspectRatio test both branch to the
      // unconstrained projection. The other path starts with its own FOV conversion.
      struct Constraint
      {
         const uint8_t* branch = nullptr;
         uint8_t camera = 0; // Register holding the camera
         int32_t aspect_offset = 0; // From the bConstrainAspectRatio bitfield to ConstrainedAspectRatio, 0 if not found
      };

      inline Constraint FindConstraint(const std::vector<const uint8_t*>& conversions, const uint8_t* free_fov)
      {
         for (const uint8_t* fixed_fov : conversions)
         {
            if (fixed_fov >= free_fov || free_fov - fixed_fov > 512) continue;
            // FindFovConversions leaves at least 64 readable bytes on either side.
            for (const uint8_t* branch = fixed_fov - 6; branch >= fixed_fov - 22; --branch)
            {
               if (branch[-1] != 2 || branch[0] != 0x0F || branch[1] != 0x84) continue;
               const uint8_t* test = branch - 7; // test byte ptr [camera + disp32], 2
               if (test[-1] == 0xF6 && test[0] == 0x84 && test[1] == 0x24) --test; // SIB for r12
               if (test[0] != 0xF6 || (test[1] & 0xF8) != 0x80) continue;
               if (test[-1] == 0x41) --test;
               if (test[-6] != 0x0F || test[-5] != 0x84) continue;
               int32_t if_null, if_free;
               std::memcpy(&if_null, test - 4, sizeof(if_null));
               std::memcpy(&if_free, branch + 2, sizeof(if_free));
               if (if_free <= 0 || if_free > 512 || if_null != if_free + (branch + 6 - test)) continue;
               const auto distance = free_fov - (branch + 6) - if_free;
               if (distance < 0 || distance > 96) continue;

               Constraint constraint{branch};
               const uint8_t* instruction = test + (test[0] == 0x41 ? 1 : 0);
               const uint8_t rm = instruction[1] & 7;
               constraint.camera = rm | (test[0] == 0x41 ? 8 : 0);
               int32_t flags_offset;
               std::memcpy(&flags_offset, instruction + (rm == 4 ? 3 : 2), sizeof(flags_offset));
               // The constrained path reads the camera's aspect ratio as a float operand of movss/mulss/divss [camera + disp32]
               // (FPerspectiveMatrix(HalfFOV, ConstrainedAspectRatio, 1, MinZ)), shortly after the flags.
               const uint8_t* constrained = branch + 6;
               for (const uint8_t* operand = constrained + 3; operand + (rm == 4 ? 6 : 5) <= constrained + if_free; ++operand)
               {
                  if (operand[-2] != 0x0F || (operand[-1] != 0x10 && operand[-1] != 0x59 && operand[-1] != 0x5E)) continue;
                  if ((operand[0] & 0xC7) != (0x80 | rm) || (rm == 4 && operand[1] != 0x24)) continue;
                  const uint8_t* prefix = operand[-3] == 0xF3 ? operand - 3 : operand - 4;
                  if (prefix[0] != 0xF3 || (prefix + 1 != operand - 2 && (prefix[1] & 0xF1) != (0x40 | (test[0] == 0x41 ? 1 : 0)))) continue;
                  if (prefix + 1 == operand - 2 && test[0] == 0x41) continue;
                  int32_t offset;
                  std::memcpy(&offset, operand + (rm == 4 ? 2 : 1), sizeof(offset));
                  if (offset <= flags_offset || offset > flags_offset + 64) continue;
                  constraint.aspect_offset = offset - flags_offset;
                  break;
               }
               return constraint;
            }
         }
         return {};
      }

      inline constexpr std::array registers = {&SafetyHookContext::rax, &SafetyHookContext::rcx, &SafetyHookContext::rdx, &SafetyHookContext::rbx,
         &SafetyHookContext::rsp, &SafetyHookContext::rbp, &SafetyHookContext::rsi, &SafetyHookContext::rdi, &SafetyHookContext::r8, &SafetyHookContext::r9,
         &SafetyHookContext::r10, &SafetyHookContext::r11, &SafetyHookContext::r12, &SafetyHookContext::r13, &SafetyHookContext::r14, &SafetyHookContext::r15};

      // Hooked on the "je" after "test byte ptr [camera + bConstrainAspectRatio], 2".
      template <size_t Camera>
      inline void RemoveConstraint(SafetyHookContext& ctx)
      {
         constrained_aspect_ratio = 0.f;
         if (!Enabled() || !settings.remove_black_bars.load(std::memory_order_relaxed)) return;
         // ZF is clear if the camera is constrained. Keep its aspect ratio as the projection's reference.
         if (!(ctx.rflags & 0x40) && camera_aspect_offset != 0)
         {
            const float aspect = *reinterpret_cast<const float*>(ctx.*registers[Camera] + camera_aspect_offset);
            if (std::isfinite(aspect) && aspect > 0.25f && aspect < 8.f) constrained_aspect_ratio = aspect;
         }
         // Set ZF just for the conditional jump. Leave the camera and its other users alone.
         ctx.rflags |= 0x40;
      }

      inline constexpr auto remove_constraint = []<size_t... Camera>(std::index_sequence<Camera...>)
      {
         return std::array<safetyhook::MidHookFn, sizeof...(Camera)>{&RemoveConstraint<Camera>...};
      }(std::make_index_sequence<registers.size()>{});

      // Shadows of the Damned also clamps the render size to 16:10 through 16:9 even
      // though the swapchain is already full size. Both resize paths meet at the width store.
      inline const uint8_t* FindViewportSize(const EngineVersionDetail::Image& image, const IMAGE_NT_HEADERS64* nt)
      {
         const uint8_t* result = nullptr;
         const auto* sections = IMAGE_FIRST_SECTION(nt);
         for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i)
         {
            const auto& section = sections[i];
            if (!(section.Characteristics & IMAGE_SCN_MEM_EXECUTE) || section.VirtualAddress >= image.size) continue;
            const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
            const uint8_t* code = image.base + section.VirtualAddress;
            if (!EngineVersionDetail::IsReadable(code, size)) continue;
            const std::string_view bytes(reinterpret_cast<const char*>(code), size);
            // vdivss (width / height), vcomiss, save the requested width and height, jbe
            constexpr std::array clamp = {0xC5, 0xFA, 0x5E, 0xCB, 0xC5, 0xF8, 0x2F, 0xD1, 0x89, 0x91, -1, -1, -1, -1,
               0x44, 0x89, 0x81, -1, -1, -1, -1, 0x76, -1, 0xC5, 0xFA, 0x5E, 0xC2, 0xC4, 0xE1, 0xFA, 0x2C, 0xC0, 0x8B, 0xCA, 0x41, 0x89, 0x8A};
            for (size_t pos = 0; (pos = bytes.find("\xC5\xFA\x5E\xCB", pos)) != std::string_view::npos; ++pos)
            {
               if (!EngineVersionDetail::Matches(code + pos, size - pos, clamp)) continue;
               const size_t wide = pos + 23 + code[pos + 22];
               if (wide + 28 > size || bytes.substr(wide + 8, 7) != "\xC5\xF8\x2F\xC8\x41\x8B\xC0") continue;
               if (code[wide + 26] != 0xEB || wide + 28 + int8_t(code[wide + 27]) != pos + 34) continue;
               if (result) return nullptr;
               result = code + pos + 34;
            }
         }
         return result;
      }

      inline void UseFullViewport(SafetyHookContext& ctx)
      {
         if (!Enabled() || !settings.remove_black_bars.load(std::memory_order_relaxed)) return;
         ctx.rcx = uint32_t(ctx.rdx);
         ctx.rax = uint32_t(ctx.r8);
      }

      inline Status Install(HMODULE module, uint32_t game_id)
      {
         using namespace EngineVersionDetail;
         const auto* base = reinterpret_cast<const uint8_t*>(module);
         const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
         const Image image{base, nt->OptionalHeader.SizeOfImage};
         std::vector<const uint8_t*> conversions;
         Detail::CollectFovConversions(image, nt, conversions);
         std::vector<Site> sites;
         std::vector<Constraint> constraints;
         for (const auto* fov : conversions)
         {
            if (!image.Contains(fov, 256) || !IsReadable(fov, 256)) continue;
            const Site site = FindSite(fov, game_id);
            if (!site.address) continue;
            sites.push_back(site);
            if (const Constraint constraint = FindConstraint(conversions, fov); constraint.branch) constraints.push_back(constraint);
         }
         if (sites.empty() || (game_id == GAME_BULLETSTORM && sites.size() < 3)) return Status::NotFound;
         if (sites.size() != 1 && sites.size() != 3) return Status::Ambiguous;
         if ((game_id == GAME_GET_EVEN || game_id == GAME_SHADOWS_OF_THE_DAMNED) && sites.size() != 1) return Status::Ambiguous;

         // Keep projection and deprojection in sync, including when only some constraint tests were recognized.
         if (constraints.size() == sites.size())
         {
            // All views use the same camera class, so they should agree on where its aspect ratio is
            camera_aspect_offset = constraints[0].aspect_offset;
            for (const auto& constraint : constraints)
            {
               if (constraint.aspect_offset != camera_aspect_offset) camera_aspect_offset = 0;
               sites.push_back({constraint.branch, remove_constraint[constraint.camera], "aspect constraint"});
            }
            if (camera_aspect_offset == 0)
               reshade::log::message(reshade::log::level::warning, "UE Camera Hook: UE3 constrained camera aspect ratio not found, extended cameras will assume 16:9.");
         }
         else
            reshade::log::message(reshade::log::level::warning, "UE Camera Hook: UE3 camera aspect constraints not found for every view, leaving them unchanged.");

         if (game_id == GAME_SHADOWS_OF_THE_DAMNED)
         {
            if (const auto* viewport = FindViewportSize(image, nt))
               sites.push_back({viewport, UseFullViewport, "viewport size"});
            else
               reshade::log::message(reshade::log::level::warning, "UE Camera Hook: viewport size clamp not found or already patched.");
         }

         std::vector<SafetyHookMid> hooks;
         for (const auto& site : sites)
         {
            auto hook = SafetyHookMid::create(const_cast<uint8_t*>(site.address), site.detour);
            if (!hook) return Status::HookFailed;
            hooks.push_back(std::move(*hook));
         }
         state.ue3_hooks = std::move(hooks);
         for (const auto& site : sites)
         {
            reshade::log::message(reshade::log::level::info, std::format("UE Camera Hook: hooked UE3 {} at +0x{:X}.", site.target, site.address - base).c_str());
         }
         return Status::Hooked;
      }
   }

   // void FMinimalViewInfo::CalculateProjectionMatrixGivenView(FMinimalViewInfo& ViewInfo, TEnumAsByte<EAspectRatioAxisConstraint> AspectRatioAxisConstraint, FViewport* Viewport, FSceneViewProjectionData& InOutProjectionData)
   // Some engine versions pass the axis constraint by value and others by pointer, so it's forwarded as the whole register
   inline void Detour(uint8_t* view_info, uintptr_t aspect_ratio_axis_constraint, void* viewport, uint8_t* projection_data)
   {
      state.hook.call<void>(view_info, aspect_ratio_axis_constraint, viewport, projection_data);

      if (!settings.enabled.load(std::memory_order_relaxed) || state.status.load(std::memory_order_relaxed) != Status::Hooked) return;

      const Layout& layout = *state.layout;
      if (!state.arguments_checked.load(std::memory_order_relaxed))
      {
         if (!EngineVersionDetail::IsReadable(view_info, layout.fov + sizeof(float)) || !EngineVersionDetail::IsReadable(projection_data, layout.size))
         {
            state.status = Status::UnexpectedArguments;
            return;
         }
         state.arguments_checked = true;
      }

      const uint32_t flags = layout.double_precision ? EditProjectionData<double>(layout, view_info, projection_data) : EditProjectionData<float>(layout, view_info, projection_data);
      state.last_flags.store(flags, std::memory_order_relaxed);
      state.calls.fetch_add(1, std::memory_order_relaxed);
   }

   // bool ULocalPlayer::GetProjectionData(FViewport* Viewport, EStereoscopicPass StereoPass, FSceneViewProjectionData& ProjectionData)
   inline bool LegacyDetour(void* local_player, void* viewport, int stereo_pass, uint8_t* projection_data)
   {
      const bool result = state.hook.call<bool>(local_player, viewport, stereo_pass, projection_data);

      constexpr int full_stereo_pass = 0; // Not one of the two eyes
      if (!result || stereo_pass != full_stereo_pass || !settings.enabled.load(std::memory_order_relaxed) || state.status.load(std::memory_order_relaxed) != Status::Hooked) return result;

      const Layout& layout = *state.layout;
      if (!EngineVersionDetail::IsReadable(projection_data, layout.size)) return result;

      const uint32_t flags = EditProjectionData<float>(layout, nullptr, projection_data);
      state.last_flags.store(flags, std::memory_order_relaxed);
      state.calls.fetch_add(1, std::memory_order_relaxed);
      return result;
   }

   // Abzu's camera view function: (camera, camera settings, FMinimalViewInfo& out)
   inline void AbzuFovDetour(void* camera, const uint8_t* camera_settings, uint8_t* view_info)
   {
      state.game_fov_hook.call<void>(camera, camera_settings, view_info);

      // Without the FOV fix the game's own scaling is kept, as it's better than none
      if (!settings.enabled.load(std::memory_order_relaxed) || !settings.fix_fov_scaling.load(std::memory_order_relaxed) || state.status.load(std::memory_order_relaxed) != Status::Hooked) return;
      if (!camera_settings || !view_info) return;

      float vertical_fov;
      std::memcpy(&vertical_fov, camera_settings + Abzu::settings_vertical_fov, sizeof(vertical_fov));
      if (!std::isfinite(vertical_fov) || vertical_fov <= 0.f || vertical_fov >= 180.f) return;
      // The game's math (in single precision), with the reference aspect ratio in place of the viewport's
      constexpr float pi_over_360 = 3.14159265358979323846f / 360.f;
      constexpr float radians_to_degrees = 180.f / 3.14159265358979323846f;
      float fov = std::atan(std::tan(vertical_fov * pi_over_360) * float(reference_aspect_ratio)) * radians_to_degrees * 2.f;
      fov = (std::min)(fov, Abzu::max_fov);
      std::memcpy(view_info + Abzu::view_info_fov, &fov, sizeof(fov));
      state.game_fov_calls.fetch_add(1, std::memory_order_relaxed);
   }

   inline void InstallGameFovHook(HMODULE module, uint32_t game_id)
   {
      if (game_id != GAME_ABZU) return;
      const Target target = Abzu::FindTarget(module);
      if (!target.function)
      {
         state.game_fov_status = target.status;
         reshade::log::message(reshade::log::level::warning, target.status == Status::Ambiguous ? "UE Camera Hook: Abzu FOV conversion: more than one function matches." : "UE Camera Hook: Abzu FOV conversion not found.");
         return;
      }
      state.game_fov_function_offset = reinterpret_cast<uintptr_t>(target.function) - reinterpret_cast<uintptr_t>(module);
      auto hook = safetyhook::InlineHook::create(const_cast<uint8_t*>(target.function), reinterpret_cast<void*>(&AbzuFovDetour), safetyhook::InlineHook::StartDisabled);
      if (!hook)
      {
         state.game_fov_status = Status::HookFailed;
         reshade::log::message(reshade::log::level::error, "UE Camera Hook: failed to create the Abzu FOV hook.");
         return;
      }
      state.game_fov_hook = std::move(*hook);
      state.game_fov_status = Status::Hooked;
      if (!state.game_fov_hook.enable())
      {
         state.game_fov_status = Status::HookFailed;
         reshade::log::message(reshade::log::level::error, "UE Camera Hook: failed to enable the Abzu FOV hook.");
         return;
      }
      reshade::log::message(reshade::log::level::info, std::format("UE Camera Hook: hooked the Abzu FOV conversion at +0x{:X} (+0x{:X}).", state.game_fov_function_offset, reinterpret_cast<uintptr_t>(target.call_site) - reinterpret_cast<uintptr_t>(module)).c_str());
   }
#endif

   // Finds and hooks the function the first time the feature is enabled. The hook then stays for the rest of the process, and passes through while disabled.
   // Call it once the game is running (e.g. on present), not at load time.
   inline void Update(const EngineVersion& engine_version, uint32_t game_id = GAME_UNREAL_ENGINE_GENERIC)
   {
      const bool enabled = settings.enabled.load(std::memory_order_relaxed);
      HeadTracking::Update(engine_version.major != 3 && enabled && state.status.load(std::memory_order_relaxed) == Status::Hooked);
      if (!enabled || state.install_attempted.exchange(true)) return;

#if UE_CAMERA_HOOK_SUPPORTED
      const HMODULE module = GetModuleHandleW(nullptr);
      if (engine_version.major == 3)
      {
         const Status status = UE3::Install(module, game_id);
         state.status = status;
         if (status != Status::Hooked)
            reshade::log::message(reshade::log::level::warning, status == Status::HookFailed ? "UE Camera Hook: failed to hook UE3 projection." :
               (status == Status::Ambiguous ? "UE Camera Hook: ambiguous UE3 projections." : "UE Camera Hook: UE3 projection not found."));
         return;
      }
      state.layout = GetLayout(engine_version);
      Target target;
      if (state.layout)
      {
         target = FindTarget(module);
         if (!target.function && target.status == Status::NotFound && engine_version.major == 4)
            target = FindTargetFromFovConversions(module, false);
      }
      else
      {
         // Before 4.8, or of unknown version
         target = FindTargetFromFovConversions(module, true);
         if (target.function)
         {
            state.layout = &layout_ue4_legacy;
            state.legacy = true;
         }
         else if (target.status == Status::NotFound && !engine_version.IsKnown())
         {
            // Only UE4 passes the axis constraint by pointer
            target = FindTargetFromFovConversions(module, false);
            if (target.function) state.layout = &layout_ue4;
            else if (target.status == Status::NotFound) target.status = Status::UnsupportedEngine;
         }
      }
      if (!target.function)
      {
         state.status = target.status;
         reshade::log::message(reshade::log::level::warning, target.status == Status::Ambiguous ? "UE Camera Hook: more than one function matches." : (target.status == Status::UnsupportedEngine ? "UE Camera Hook: unknown engine version." : "UE Camera Hook: function not found."));
         return;
      }
      state.function_offset = reinterpret_cast<uintptr_t>(target.function) - reinterpret_cast<uintptr_t>(module);
      state.call_site_offset = reinterpret_cast<uintptr_t>(target.call_site) - reinterpret_cast<uintptr_t>(module);

      // Enabled only once stored, as the detour calls the original through it
      auto hook = safetyhook::InlineHook::create(const_cast<uint8_t*>(target.function), state.legacy ? reinterpret_cast<void*>(&LegacyDetour) : reinterpret_cast<void*>(&Detour), safetyhook::InlineHook::StartDisabled);
      if (!hook)
      {
         state.status = Status::HookFailed;
         reshade::log::message(reshade::log::level::error, "UE Camera Hook: failed to create the hook.");
         return;
      }
      state.hook = std::move(*hook);
      state.status = Status::Hooked;
      if (!state.hook.enable())
      {
         state.status = Status::HookFailed;
         reshade::log::message(reshade::log::level::error, "UE Camera Hook: failed to enable the hook.");
         return;
      }
      if (state.legacy)
         reshade::log::message(reshade::log::level::info, std::format("UE Camera Hook: hooked ULocalPlayer::GetProjectionData at +0x{:X}.", state.function_offset).c_str());
      else
         reshade::log::message(reshade::log::level::info, std::format("UE Camera Hook: hooked +0x{:X}, called from +0x{:X}.", state.function_offset, state.call_site_offset).c_str());

      // Only once the engine hook works, as the game's own FOV scaling is undone for the FOV fix to replace it
      InstallGameFovHook(module, game_id);
#else
      (void)engine_version;
      (void)game_id;
      state.status = Status::Unsupported;
#endif
   }

   inline void LoadConfigs(reshade::api::effect_runtime* runtime, const char* section)
   {
      bool enabled = settings.enabled, remove_black_bars = settings.remove_black_bars, fix_fov_scaling = settings.fix_fov_scaling;
      float pivot_distance = settings.pivot_distance;
      reshade::get_config_value(runtime, section, "CameraHookPivotDistance", pivot_distance);
      settings.pivot_distance = pivot_distance > 0.f ? pivot_distance : 0.f;
      float head_scale_right = settings.head_scale_right, head_scale_up = settings.head_scale_up, head_scale_forward = settings.head_scale_forward, head_max_offset = settings.head_max_offset;
      reshade::get_config_value(runtime, section, "CameraHookHeadScaleRight", head_scale_right);
      reshade::get_config_value(runtime, section, "CameraHookHeadScaleUp", head_scale_up);
      reshade::get_config_value(runtime, section, "CameraHookHeadScaleForward", head_scale_forward);
      reshade::get_config_value(runtime, section, "CameraHookHeadMaxOffset", head_max_offset);
      settings.head_scale_right = head_scale_right;
      settings.head_scale_up = head_scale_up;
      settings.head_scale_forward = head_scale_forward;
      settings.head_max_offset = head_max_offset > 0.f ? head_max_offset : 0.f;
      HeadTracking::LoadConfigs(runtime, section);
      reshade::get_config_value(runtime, section, "CameraHookEnabled", enabled);
      reshade::get_config_value(runtime, section, "CameraHookRemoveBlackBars", remove_black_bars);
      reshade::get_config_value(runtime, section, "CameraHookFixFovScaling", fix_fov_scaling);
      settings.enabled = enabled;
      settings.remove_black_bars = remove_black_bars;
      settings.fix_fov_scaling = fix_fov_scaling;
   }

   inline void DrawSettings(reshade::api::effect_runtime* runtime, const char* section, bool is_ue3)
   {
      if (!ImGui::TreeNode("Camera Hook (Experimental)")) return;

      const auto checkbox = [&](const char* label, std::atomic<bool>& value, const char* key, const char* tooltip)
      {
         bool local_value = value.load(std::memory_order_relaxed);
         if (ImGui::Checkbox(label, &local_value))
         {
            value = local_value;
            reshade::set_config_value(runtime, section, key, local_value);
         }
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", tooltip);
      };
      const auto slider = [](const char* label, std::atomic<float>& value, float range, const char* format)
      {
         float local_value = value.load(std::memory_order_relaxed);
         if (ImGui::SliderFloat(label, &local_value, -range, range, format))
            value = local_value;
      };

      checkbox("Enable Camera Hook", settings.enabled, "CameraHookEnabled",
         "Hooks the engine function that builds the projection of player views, to edit the final camera.\nThe function is searched and hooked the first time this is enabled; disabling it stops all the edits, the hook itself is only removed on restart.");

      const Status status = state.status.load(std::memory_order_relaxed);
      switch (status)
      {
      case Status::Disabled: ImGui::TextUnformatted("Status: not hooked"); break;
      case Status::Unsupported: ImGui::TextUnformatted("Status: not supported by this build"); break;
      case Status::UnsupportedEngine: ImGui::TextUnformatted("Status: engine version unknown, and no known function found"); break;
      case Status::NotFound: ImGui::TextUnformatted("Status: function not found"); break;
      case Status::Ambiguous: ImGui::TextUnformatted("Status: more than one function matches"); break;
      case Status::HookFailed: ImGui::TextUnformatted("Status: failed to hook"); break;
      case Status::UnexpectedArguments: ImGui::TextUnformatted("Status: unexpected arguments, edits stopped"); break;
      case Status::Hooked:
      {
         if (is_ue3)
         {
            ImGui::Text("Status: hooked UE3 projection, %u FOV updates", state.calls.load(std::memory_order_relaxed));
            break;
         }
         const uint32_t flags = state.last_flags.load(std::memory_order_relaxed);
         if (state.legacy)
            ImGui::Text("Status: hooked +0x%llX (pre 4.8 engine), %u calls", static_cast<unsigned long long>(state.function_offset), state.calls.load(std::memory_order_relaxed));
         else
            ImGui::Text("Status: hooked +0x%llX (called from +0x%llX), %u calls", static_cast<unsigned long long>(state.function_offset), static_cast<unsigned long long>(state.call_site_offset), state.calls.load(std::memory_order_relaxed));
         if (state.calls.load(std::memory_order_relaxed) != 0)
         {
            ImGui::Text("Last view: %s%s%s%s%s%s",
               (flags & EditFlags_ValidLayout) ? "valid" : "unrecognized (not edited)",
               (flags & EditFlags_BlackBarsRemoved) ? ", black bars removed" : ((flags & EditFlags_BlackBars) ? ", black bars" : ""),
               (flags & EditFlags_FovScaling) ? ", FOV scaling fixed" : "",
               (flags & EditFlags_ViewOffset) ? ", view offset" : "",
               (flags & EditFlags_Pivot) ? " around the pivot" : "",
               (flags & EditFlags_HeadTracking) ? ", head tracking" : "");
         }
         switch (state.game_fov_status.load(std::memory_order_relaxed))
         {
         case Status::Disabled: break;
         case Status::Hooked: ImGui::Text("Game FOV scaling: replaced at +0x%llX, %u calls", static_cast<unsigned long long>(state.game_fov_function_offset), state.game_fov_calls.load(std::memory_order_relaxed)); break;
         case Status::Ambiguous: ImGui::TextUnformatted("Game FOV scaling: more than one function matches, not replaced"); break;
         case Status::HookFailed: ImGui::TextUnformatted("Game FOV scaling: failed to hook, not replaced"); break;
         default: ImGui::TextUnformatted("Game FOV scaling: not found, not replaced"); break;
         }
         break;
      }
      }

      ImGui::BeginDisabled(!settings.enabled.load(std::memory_order_relaxed));

      checkbox("Remove Black Bars", settings.remove_black_bars, "CameraHookRemoveBlackBars",
         is_ue3 ? "Extends fixed-aspect cameras to the whole viewport. In Shadows of the Damned, change resolution or restart after toggling this to resize the viewport." :
         "Extends the views that are constrained to the camera's aspect ratio (pillarboxed or letterboxed) to the whole screen.\nBlack bars drawn by the UI or by materials aren't affected.");
      if (is_ue3)
      {
         checkbox("Fix FOV Scaling", settings.fix_fov_scaling, "CameraHookFixFovScaling",
            "Treats the game's FOV as horizontal at 16:9 and keeps the corresponding vertical FOV at every aspect ratio.\nGames set to AspectRatio_MaintainYFOV already do that, so they are left unchanged.");
         ImGui::EndDisabled();
         ImGui::TreePop();
         return;
      }

      checkbox("Fix FOV Scaling", settings.fix_fov_scaling, "CameraHookFixFovScaling",
         "Makes screens that aren't 16:9 always show more of the scene, never less: wider ones keep the vertical FOV of 16:9 (Hor+), narrower ones its horizontal FOV.\nIf off, the game decides. On engines before 4.8 it can't tell if a game already extends the FOV on wider screens: turn it off there if the FOV ends up too wide.");

      ImGui::SeparatorText("View Offset");
      slider("Yaw", settings.yaw, 90.f, "%.1f deg");
      slider("Pitch", settings.pitch, 90.f, "%.1f deg");
      slider("Roll", settings.roll, 90.f, "%.1f deg");
      slider("Right", settings.right, 100.f, "%.1f");
      slider("Up", settings.up, 100.f, "%.1f");
      slider("Forward", settings.forward, 100.f, "%.1f");
      float pivot_distance = settings.pivot_distance.load(std::memory_order_relaxed);
      if (ImGui::SliderFloat("Pivot Distance", &pivot_distance, 0.f, 50.f, pivot_distance > 0.f ? "%.2f m" : "Off", ImGuiSliderFlags_Logarithmic))
      {
         settings.pivot_distance = pivot_distance;
         reshade::set_config_value(runtime, section, "CameraHookPivotDistance", pivot_distance);
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("%s", "Turns the moved view to keep the point at this distance in front of the game's camera in the center of the screen, so moving right also looks slightly left.\nAt zero the view is only moved.");
      if (ImGui::SmallButton("Reset View Offset"))
      {
         settings.yaw = 0.f;
         settings.pitch = 0.f;
         settings.roll = 0.f;
         settings.right = 0.f;
         settings.up = 0.f;
         settings.forward = 0.f;
      }

      if (HeadTracking::supported)
      {
         ImGui::SeparatorText("Head Tracking");
         HeadTracking::DrawSettings(runtime, section);
         ImGui::BeginDisabled(!HeadTracking::settings.enabled.load(std::memory_order_relaxed));
         if ((state.last_flags.load(std::memory_order_relaxed) & EditFlags_HeadTracking) != 0)
            ImGui::Text("View movement: %.2fx the head's, before the scales", last_head_tracking_gain.load(std::memory_order_relaxed));
         const auto head_slider = [&](const char* label, std::atomic<float>& value, float min, float max, const char* format, const char* key, const char* tooltip)
         {
            float local_value = value.load(std::memory_order_relaxed);
            if (ImGui::SliderFloat(label, &local_value, min, max, format))
            {
               value = local_value;
               reshade::set_config_value(runtime, section, key, local_value);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
               ImGui::SetTooltip("%s", tooltip);
         };
         const char* const head_scale_tooltip = "How much the view follows the head on this axis. At 1 the movement is matched to the size of the screen and to the FOV of the game, so it's reduced as the game zooms in.\nNegative values invert it.";
         head_slider("Head Scale Right", settings.head_scale_right, -4.f, 4.f, "%.2f", "CameraHookHeadScaleRight", head_scale_tooltip);
         head_slider("Head Scale Up", settings.head_scale_up, -4.f, 4.f, "%.2f", "CameraHookHeadScaleUp", head_scale_tooltip);
         head_slider("Head Scale Forward", settings.head_scale_forward, -4.f, 4.f, "%.2f", "CameraHookHeadScaleForward", head_scale_tooltip);
         head_slider("Head Max Offset", settings.head_max_offset, 0.f, 200.f, "%.0f", "CameraHookHeadMaxOffset", "The furthest the head can move the view on each axis, in world units (centimeters in most games). The movement slows down as it approaches it. Zero removes the limit.");
         ImGui::EndDisabled();
      }

      ImGui::EndDisabled();
      ImGui::TreePop();
   }
}
