#pragma once

// CPU side object identity for the motion vectors: the game's model renderers ("darkMDRendererLocal" for the objects, "darkMMRendererLocal" for the
// world models) upload an array of entries once per upload, each holding the engine's object id and the index of the draw command it fills. The
// command index of a given object differs frame to frame, so this snapshots the entries at the upload and maps the previous frame's command index
// of the same object to the current one ("GetRemap()"). It touches no D3D object. "motion_history.h" uploads the remap, the object pixel shaders'
// vertex shaders read it (see "PLAN_ss2-motion-vectors.md", "Design").
//
// The renderers' vtables are found through RTTI and the shared upload helper through a signature, both in the game's main module, so a game update
// that moves or reshapes them disables the hook (with a warning in the log) instead of crashing.

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <algorithm>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "pe_scan.h" // Section finder, signature scan and SEH copy (shared with sprite_history.h). "core.hpp" (reshade, safetyhook) comes first.

namespace SS2ObjectIdentity
{
   // Published at every present, so the MCP reads a finished frame's numbers
   inline uint32_t g_hook_installed = 0;
   inline uint32_t g_uploads_last_frame[2] = {};
   inline uint32_t g_objects_last_frame[2] = {};
   inline uint32_t g_matched_last_frame = 0;
   inline uint32_t g_no_history_last_frame = 0;
   inline uint32_t g_dupes_last_frame = 0;
   inline uint32_t g_invalid_last_frame = 0;
   inline uint32_t g_unknown_this_last_frame = 0;

   // Set by "SS2MotionVectors::RegisterEvents()": whether the motion vectors are needed (null = always). While they aren't, the upload hook does nothing
   // (the original helper still runs) and the snapshots are dropped at present, so the first frame after an activation has no history to match against.
   inline bool (*g_is_active)() = nullptr;

#if ENABLE_SAFETYHOOK

   namespace Detail
   {
      constexpr int kMD = 0;
      constexpr int kMM = 1;
      constexpr size_t kEntrySize[2] = {0x80, 0x78};
      constexpr uint32_t kMaxEntries = 65536;
      constexpr uint32_t kMaxCommands = 1u << 22;

      // (object id, model index, occurrence) of an entry in one upload
      using Key = std::tuple<int32_t, int32_t, uint32_t>;
      using Snapshot = std::vector<std::pair<Key, int32_t>>; // Sorted by key -> command index (keys are unique within an upload)

      struct RendererState
      {
         const void* vtable = nullptr;
         std::vector<Snapshot> current;                 // Per upload ordinal of this frame
         std::vector<Snapshot> previous;                // Per upload ordinal of the last frame that had uploads
         std::vector<std::vector<int32_t>> remaps;      // Per upload ordinal of this frame
         uint32_t uploads = 0, objects = 0;             // This frame's accumulators
      };

      struct Header
      {
         bool vtable_md, vtable_mm;
         const uint8_t* entries;
         uint32_t cap, count, cmd_count;
      };

      inline std::mutex mutex;
      inline RendererState renderers[2];
      inline uint32_t matched = 0, no_history = 0, dupes = 0, invalid = 0, unknown_this = 0; // This frame's accumulators
#if DEVELOPMENT
      inline uint32_t frame = 0; // Only for the periodic log
#endif
      inline std::vector<uint8_t> copy_buffer; // The entries of the biggest upload so far (grown on demand)
      inline std::unordered_map<uint64_t, uint32_t> occurrences; // (object, model) -> entries seen so far in the upload being snapshot (scratch, under "mutex")
      inline safetyhook::MidHook hook;
      inline std::atomic<bool> skipped_this_frame = false; // An upload was left unsnapshotted this frame (not needed): the frame's ordinals are incomplete

      // The reads below touch the game's memory, so they are in functions of their own with no C++ objects (required by __try)
      inline bool SafeReadHeader(const uint8_t* self, const void* md_vtable, const void* mm_vtable, Header& out)
      {
         __try
         {
            const void* vtable = *reinterpret_cast<const void* const*>(self);
            out.vtable_md = (vtable == md_vtable);
            out.vtable_mm = (vtable == mm_vtable);
            out.entries = *reinterpret_cast<const uint8_t* const*>(self + 0x98);
            out.cap = *reinterpret_cast<const uint32_t*>(self + 0xA0);
            out.count = *reinterpret_cast<const uint32_t*>(self + 0xA4);
            out.cmd_count = *reinterpret_cast<const uint32_t*>(self + 0x5C);
            return true;
         }
         __except (EXCEPTION_EXECUTE_HANDLER)
         {
            return false;
         }
      }

      inline void Log(reshade::log::level level, const std::string& text)
      {
         reshade::log::message(level, ("[SS2 Object Identity] " + text).c_str());
      }

      // The hooked helper's entry: rcx is the renderer
      inline void OnUpload(safetyhook::Context& ctx)
      {
         if (g_is_active && !g_is_active())
         {
            skipped_this_frame = true;
            return;
         }
         const uint8_t* const self = reinterpret_cast<const uint8_t*>(ctx.rcx);
         Header header = {};
         const std::lock_guard lock(mutex);
         if (self == nullptr || !SafeReadHeader(self, renderers[kMD].vtable, renderers[kMM].vtable, header))
         {
            ++unknown_this;
            return;
         }
         const int r = header.vtable_md ? kMD : (header.vtable_mm ? kMM : -1);
         if (r < 0)
         {
            ++unknown_this;
            return;
         }
         if (header.count > header.cap || header.count > kMaxEntries || header.entries == nullptr || header.cmd_count > kMaxCommands)
         {
            ++invalid;
            return;
         }
         const size_t entry_size = kEntrySize[r];
         if (copy_buffer.size() < header.count * entry_size)
            copy_buffer.resize(header.count * entry_size);
         if (header.count > 0 && !SS2PEScan::SafeCopy(copy_buffer.data(), header.entries, header.count * entry_size))
         {
            ++invalid;
            return;
         }

         RendererState& renderer = renderers[r];
         const uint32_t ordinal = renderer.uploads++;
         if (renderer.current.size() <= ordinal)
         {
            renderer.current.resize(ordinal + 1);
            renderer.remaps.resize(ordinal + 1);
         }
         Snapshot& snapshot = renderer.current[ordinal];
         snapshot.clear();
         std::vector<int32_t>& remap = renderer.remaps[ordinal];
         remap.assign(header.cmd_count, -1);
         const Snapshot* previous = (ordinal < renderer.previous.size() ? &renderer.previous[ordinal] : nullptr);

         snapshot.reserve(header.count);
         occurrences.clear();
         for (uint32_t i = 0; i < header.count; i++)
         {
            const uint8_t* entry = copy_buffer.data() + i * entry_size;
            int32_t model, object, command;
            memcpy(&model, entry + 0, 4);
            memcpy(&object, entry + 4, 4);
            memcpy(&command, entry + 8, 4);
            const uint32_t occurrence = occurrences[(uint64_t(uint32_t(object)) << 32) | uint32_t(model)]++;
            if (occurrence > 0)
               ++dupes;
            const Key key{object, model, occurrence};
            if (command >= 0 && static_cast<uint32_t>(command) < header.cmd_count)
            {
               snapshot.emplace_back(key, command);
            }
            else
            {
               ++no_history; // Not a valid command index: counted as an object without history, so that objects == matched + no history
               continue;
            }

            if (previous != nullptr)
            {
               const auto it = std::lower_bound(previous->begin(), previous->end(), key, [](const std::pair<Key, int32_t>& item, const Key& k) { return item.first < k; });
               if (it != previous->end() && it->first == key)
               {
                  remap[command] = it->second;
                  ++matched;
                  continue;
               }
            }
            ++no_history;
         }
         std::sort(snapshot.begin(), snapshot.end(), [](const std::pair<Key, int32_t>& a, const std::pair<Key, int32_t>& b) { return a.first < b.first; });
         renderer.objects += header.count;
      }

      // The vtable of a class through its RTTI (x64 MSVC): type descriptor name -> complete object locator -> the vtable's slot -1
      inline const uint8_t* FindVTable(const uint8_t* base, const IMAGE_SECTION_HEADER* sections, WORD section_count, const SS2PEScan::Section& rdata, const char* mangled_name)
      {
         const size_t name_length = strlen(mangled_name);
         const uint8_t* type_descriptor = nullptr;
         // The type descriptor usually sits in .data, search every section that holds data (all but code)
         for (WORD s = 0; s < section_count && type_descriptor == nullptr; s++)
         {
            if (sections[s].Characteristics & IMAGE_SCN_CNT_CODE)
               continue;
            const uint8_t* begin = base + sections[s].VirtualAddress;
            const size_t size = sections[s].Misc.VirtualSize;
            for (size_t i = 0x10; i + name_length + 1 <= size; i++)
            {
               if (begin[i] == static_cast<uint8_t>(mangled_name[0]) && memcmp(begin + i, mangled_name, name_length + 1) == 0)
               {
                  type_descriptor = begin + i - 0x10;
                  break;
               }
            }
         }
         if (type_descriptor == nullptr)
            return nullptr;
         const uint32_t td_rva = static_cast<uint32_t>(type_descriptor - base);

         const uint8_t* locator = nullptr;
         for (size_t i = 0; i + 24 <= rdata.size; i += 4)
         {
            const uint32_t* p = reinterpret_cast<const uint32_t*>(rdata.begin + i);
            const uint32_t self_rva = static_cast<uint32_t>(rdata.begin + i - base);
            if (p[0] == 1 && p[1] == 0 && p[3] == td_rva && p[5] == self_rva)
            {
               locator = rdata.begin + i;
               break;
            }
         }
         if (locator == nullptr)
            return nullptr;
         const uint64_t locator_address = reinterpret_cast<uint64_t>(locator);
         for (size_t i = 0; i + 16 <= rdata.size; i += 8)
         {
            if (*reinterpret_cast<const uint64_t*>(rdata.begin + i) == locator_address)
               return rdata.begin + i + 8;
         }
         return nullptr;
      }

      // Warning only: does the renderer's slot 5 jump to / call the helper in its first bytes?
      inline bool SlotReachesHelper(const uint8_t* vtable, const uint8_t* base, size_t image_size, const uint8_t* helper)
      {
         const uint8_t* function = reinterpret_cast<const uint8_t* const*>(vtable)[5];
         if (function < base || function + 0x60 > base + image_size)
            return false;
         for (size_t i = 0; i + 5 <= 0x60; i++)
         {
            if (function[i] == 0xE8 || function[i] == 0xE9)
            {
               int32_t displacement;
               memcpy(&displacement, function + i + 1, 4);
               if (function + i + 5 + displacement == helper)
                  return true;
            }
         }
         return false;
      }
   } // namespace Detail

   // Once, from "OnInit()" (all builds). Any failure leaves the hook off.
   inline void Install()
   {
      static bool attempted = false;
      if (attempted)
         return;
      attempted = true;

      const uint8_t* const base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
      if (base == nullptr)
      {
         Detail::Log(reshade::log::level::warning, "no main module, hook off");
         return;
      }
      const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
      const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
      if (dos->e_magic != IMAGE_DOS_SIGNATURE || nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
      {
         Detail::Log(reshade::log::level::warning, "main module is not a x64 PE, hook off");
         return;
      }
      const IMAGE_SECTION_HEADER* sections = IMAGE_FIRST_SECTION(nt);
      const WORD section_count = nt->FileHeader.NumberOfSections;
      const size_t image_size = nt->OptionalHeader.SizeOfImage;
      SS2PEScan::Section text, rdata;
      if (!SS2PEScan::FindSection(base, ".text", text) || !SS2PEScan::FindSection(base, ".rdata", rdata))
      {
         Detail::Log(reshade::log::level::warning, ".text / .rdata not found, hook off");
         return;
      }

      const uint8_t* const md_vtable = Detail::FindVTable(base, sections, section_count, rdata, ".?AVdarkMDRendererLocal@@");
      const uint8_t* const mm_vtable = Detail::FindVTable(base, sections, section_count, rdata, ".?AVdarkMMRendererLocal@@");
      if (md_vtable == nullptr || mm_vtable == nullptr)
      {
         Detail::Log(reshade::log::level::warning, std::format("renderer vtables not found (MD {}, MM {}), hook off", md_vtable != nullptr, mm_vtable != nullptr));
         return;
      }
      Detail::Log(reshade::log::level::info, std::format("vtables: MD RVA 0x{:X}, MM RVA 0x{:X}", static_cast<uint32_t>(md_vtable - base), static_cast<uint32_t>(mm_vtable - base)));

      const uint8_t* helper = nullptr;
      const size_t hits = SS2PEScan::Scan(text, "48 89 5C 24 18 48 89 6C 24 20 56 48 83 EC 30 48 8B D9 48 83 C1 18 E8 ?? ?? ?? ?? 8B 43 58 48 8B", helper, 2);
      if (hits != 1)
      {
         Detail::Log(reshade::log::level::warning, std::format("upload helper signature has {} hits (expected 1), hook off", hits));
         return;
      }
      Detail::Log(reshade::log::level::info, std::format("upload helper RVA 0x{:X}", static_cast<uint32_t>(helper - base)));

      const bool md_slot = Detail::SlotReachesHelper(md_vtable, base, image_size, helper);
      const bool mm_slot = Detail::SlotReachesHelper(mm_vtable, base, image_size, helper);
      if (!md_slot || !mm_slot)
         Detail::Log(reshade::log::level::warning, std::format("cross-check: vtable slot 5 reaches the helper for MD {}, MM {} (continuing)", md_slot, mm_slot));

      Detail::renderers[Detail::kMD].vtable = md_vtable;
      Detail::renderers[Detail::kMM].vtable = mm_vtable;

      auto hook = safetyhook::MidHook::create(const_cast<uint8_t*>(helper), &Detail::OnUpload);
      if (!hook)
      {
         Detail::Log(reshade::log::level::warning, "creating the mid hook failed, hook off");
         return;
      }
      Detail::hook = std::move(*hook);
      g_hook_installed = 1;
      Detail::Log(reshade::log::level::info, "hook installed");
   }

   // Called from "OnPresent()": this frame's snapshots become the previous ones, the counters are published
   inline void OnFramePresented()
   {
      if (g_hook_installed == 0)
         return;
      const std::lock_guard lock(Detail::mutex);
      // A frame with skipped uploads (or one the vectors aren't needed in) leaves no history: the next active frame must not pair with older snapshots
      const bool incomplete = Detail::skipped_this_frame.exchange(false) || (g_is_active && !g_is_active());
      for (int r = 0; r < 2; r++)
      {
         Detail::RendererState& renderer = Detail::renderers[r];
         g_uploads_last_frame[r] = renderer.uploads;
         g_objects_last_frame[r] = renderer.objects;
         if (incomplete)
            renderer.previous.clear();
         else if (renderer.uploads > 0) // No upload this frame keeps the last known history
         {
            renderer.current.resize(renderer.uploads);
            renderer.previous = std::move(renderer.current);
         }
         renderer.current.clear();
         renderer.remaps.clear();
         renderer.uploads = 0;
         renderer.objects = 0;
      }
      g_matched_last_frame = Detail::matched;
      g_no_history_last_frame = Detail::no_history;
      g_dupes_last_frame = Detail::dupes;
      g_invalid_last_frame = Detail::invalid;
      g_unknown_this_last_frame = Detail::unknown_this;
#if DEVELOPMENT
      if (++Detail::frame % 300 == 0)
      {
         Detail::Log(reshade::log::level::info, std::format("uploads MD {} MM {}, objects MD {} MM {}, matched {}, no history {}, dupes {}, invalid {}, unknown this {}",
                                                            g_uploads_last_frame[0], g_uploads_last_frame[1], g_objects_last_frame[0], g_objects_last_frame[1], g_matched_last_frame,
                                                            g_no_history_last_frame, g_dupes_last_frame, g_invalid_last_frame, g_unknown_this_last_frame));
      }
#endif
      Detail::matched = Detail::no_history = Detail::dupes = Detail::invalid = Detail::unknown_this = 0;
   }

   // This frame's previous-to-current command index map of an upload (renderer 0 = MD, 1 = MM). Entries are -1 without a match.
   inline bool GetRemap(int renderer, uint32_t ordinal, std::vector<int32_t>& out)
   {
      if (renderer < 0 || renderer > 1)
         return false;
      const std::lock_guard lock(Detail::mutex);
      const auto& remaps = Detail::renderers[renderer].remaps;
      if (ordinal >= remaps.size() || remaps[ordinal].empty())
         return false;
      out = remaps[ordinal];
      return true;
   }

#else // Without SafetyHook nothing is hooked

   inline void Install() {}
   inline void OnFramePresented() {}
   inline bool GetRemap(int, uint32_t, std::vector<int32_t>&) { return false; }

#endif
} // namespace SS2ObjectIdentity
