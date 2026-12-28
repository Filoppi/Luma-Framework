#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>
#include <Windows.h>
#include "../../../Core/utils/system.h"

namespace UE
{
   enum class EngineVersionSource : uint8_t
   {
      Unknown,
      FileVersionResource,
      ProductVersionResource,
      RuntimeAccessor,
      UE3Signature,
      BuildBranch,
      GameOverride,
      RuntimeGlobals,
   };

   struct EngineVersion
   {
      uint16_t major = 0;
      uint16_t minor = 0;
      uint16_t patch = 0;
      uint16_t value = 0; // major * 100 + minor, e.g. 427 or 508; 300 identifies UE3 with an unknown build; zero means unknown.
      uint32_t changelist = 0; // Available from the runtime accessor, not the PE resource.
      EngineVersionSource source = EngineVersionSource::Unknown;

      constexpr bool IsKnown() const { return value != 0; }
   };

   inline const char* EngineVersionSourceName(EngineVersionSource source)
   {
      switch (source)
      {
      case EngineVersionSource::FileVersionResource: return "file version resource";
      case EngineVersionSource::ProductVersionResource: return "product version resource";
      case EngineVersionSource::RuntimeAccessor: return "FEngineVersion::Current accessor";
      case EngineVersionSource::UE3Signature: return "UE3 executable string";
      case EngineVersionSource::BuildBranch: return "embedded build branch";
      case EngineVersionSource::RuntimeGlobals: return "FEngineVersion globals";
      case EngineVersionSource::GameOverride: return "game override";
      default: return "unknown";
      }
   }

   namespace EngineVersionDetail
   {
      inline EngineVersion MakeVersion(uint16_t major, uint16_t minor, uint16_t patch, EngineVersionSource source, uint32_t changelist = 0)
      {
         if (!((major == 4 && minor <= 27) || (major == 5 && minor < 100))) return {};
         return {major, minor, patch, uint16_t(major * 100 + minor), changelist & 0x7FFFFFFFu, source};
      }

      inline EngineVersion FromResource(uint64_t version, EngineVersionSource source)
      {
         return MakeVersion(uint16_t(version >> 48), uint16_t(version >> 32), uint16_t(version >> 16), source);
      }

      inline bool IsReadable(const void* address, size_t size)
      {
         uintptr_t begin = reinterpret_cast<uintptr_t>(address);
         if (begin == 0 || size == 0 || size > (std::numeric_limits<uintptr_t>::max)() - begin) return false;
         const uintptr_t end = begin + size;
         while (begin < end)
         {
            MEMORY_BASIC_INFORMATION region{};
            if (!VirtualQuery(reinterpret_cast<const void*>(begin), &region, sizeof(region)) || region.State != MEM_COMMIT ||
               (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return false;
            const DWORD access = region.Protect & 0xFF;
            if (access != PAGE_READONLY && access != PAGE_READWRITE && access != PAGE_WRITECOPY &&
               access != PAGE_EXECUTE_READ && access != PAGE_EXECUTE_READWRITE && access != PAGE_EXECUTE_WRITECOPY) return false;
            const uintptr_t region_end = reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize;
            if (region_end <= begin) return false;
            begin = (std::min)(end, region_end);
         }
         return true;
      }

      inline bool IsExecutable(const void* address)
      {
         MEMORY_BASIC_INFORMATION region{};
         if (!VirtualQuery(address, &region, sizeof(region)) || region.State != MEM_COMMIT ||
            (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) return false;
         const DWORD access = region.Protect & 0xFF;
         return access == PAGE_EXECUTE_READ || access == PAGE_EXECUTE_READWRITE || access == PAGE_EXECUTE_WRITECOPY;
      }

      struct Image
      {
         const uint8_t* base = nullptr;
         size_t size = 0;

         bool Contains(const void* address, size_t length) const
         {
            const uintptr_t first = reinterpret_cast<uintptr_t>(base);
            const uintptr_t pointer = reinterpret_cast<uintptr_t>(address);
            return pointer >= first && pointer - first <= size && length <= size - (pointer - first);
         }

         const uint8_t* ResolveCall(const uint8_t* call) const
         {
            if (!Contains(call, 5) || !IsReadable(call, 5) || call[0] != 0xE8) return nullptr;
            int32_t displacement;
            std::memcpy(&displacement, call + 1, sizeof(displacement));
            const auto* target = reinterpret_cast<const uint8_t*>(reinterpret_cast<intptr_t>(call) + 5 + displacement);
            // Follow bounded relative jump thunks, without accepting import-table or data targets.
            for (int jump = 0; jump < 4; ++jump)
            {
               if (!Contains(target, 5) || !IsReadable(target, 5) || !IsExecutable(target)) return nullptr;
               if (target[0] != 0xE9) return target;
               std::memcpy(&displacement, target + 1, sizeof(displacement));
               target = reinterpret_cast<const uint8_t*>(reinterpret_cast<intptr_t>(target) + 5 + displacement);
            }
            return nullptr;
         }
      };

      template<size_t N>
      inline bool Matches(const uint8_t* bytes, size_t size, const std::array<int, N>& pattern)
      {
         if (size < N) return false;
         for (size_t i = 0; i < N; ++i)
            if (pattern[i] >= 0 && bytes[i] != pattern[i]) return false;
         return true;
      }

      inline bool IsChangelistGetter(const Image& image, const uint8_t* function)
      {
         // FEngineVersionBase::GetChangelist(): load [this + 8], mask the licensee bit, return.
         // This second callee distinguishes the version call sites from generic call/mov/call sequences.
         constexpr std::array<uint8_t, 9> and_eax = {0x8B, 0x41, 0x08, 0x25, 0xFF, 0xFF, 0xFF, 0x7F, 0xC3};
         constexpr std::array<uint8_t, 10> and_eax_long = {0x8B, 0x41, 0x08, 0x81, 0xE0, 0xFF, 0xFF, 0xFF, 0x7F, 0xC3};
         constexpr std::array<uint8_t, 8> btr_eax = {0x8B, 0x41, 0x08, 0x0F, 0xBA, 0xF0, 0x1F, 0xC3};
         return (image.Contains(function, and_eax.size()) && IsReadable(function, and_eax.size()) && std::memcmp(function, and_eax.data(), and_eax.size()) == 0) ||
            (image.Contains(function, and_eax_long.size()) && IsReadable(function, and_eax_long.size()) && std::memcmp(function, and_eax_long.data(), and_eax_long.size()) == 0) ||
            (image.Contains(function, btr_eax.size()) && IsReadable(function, btr_eax.size()) && std::memcmp(function, btr_eax.data(), btr_eax.size()) == 0);
      }

      struct VersionPrefix
      {
         uint16_t major, minor, patch;
         uint32_t changelist;
      };
      static_assert(offsetof(VersionPrefix, changelist) == 8);
      static_assert(sizeof(VersionPrefix) == 12);

      inline EngineVersion ReferencedVersion(const Image& image, const uint8_t* function)
      {
         // Confirm that the accessor references an already initialized version
         // object (direct global or the lazy singleton's stored pointer).
         for (size_t offset = 0; offset + 7 <= 96; ++offset)
         {
            const auto* instruction = function + offset;
            if (!image.Contains(instruction, 7) || !IsReadable(instruction, 7)) break;
            if (instruction[0] != 0x48 || (instruction[1] != 0x8D && instruction[1] != 0x8B) ||
               (instruction[2] & 0xC7) != 0x05) continue;
            int32_t displacement;
            std::memcpy(&displacement, instruction + 3, sizeof(displacement));
            const auto* data = reinterpret_cast<const uint8_t*>(reinterpret_cast<intptr_t>(instruction) + 7 + displacement);
            if (!image.Contains(data, sizeof(VersionPrefix)) || !IsReadable(data, sizeof(VersionPrefix)) || IsExecutable(data)) continue;
            if (instruction[1] == 0x8B)
            {
               const uint8_t* pointer;
               std::memcpy(&pointer, data, sizeof(pointer));
               if (!image.Contains(pointer, sizeof(VersionPrefix)) || !IsReadable(pointer, sizeof(VersionPrefix)) || IsExecutable(pointer)) continue;
               data = pointer;
            }
            VersionPrefix prefix;
            std::memcpy(&prefix, data, sizeof(prefix));
            auto version = MakeVersion(prefix.major, prefix.minor, prefix.patch, EngineVersionSource::RuntimeAccessor, prefix.changelist);
            if (version.IsKnown()) return version;
         }
         return {};
      }

      inline EngineVersion InvokeAccessor(const uint8_t* function)
      {
#if defined(_M_X64)
         // Current() returns a const reference (an address in the Win64 ABI).
         // Read only its stable numeric prefix; never copy, free or call into FString.
         using Accessor = const VersionPrefix* (*)();
         __try
         {
            const VersionPrefix* version = reinterpret_cast<Accessor>(const_cast<uint8_t*>(function))();
            if (!IsReadable(version, sizeof(VersionPrefix))) return {};
            VersionPrefix prefix;
            std::memcpy(&prefix, version, sizeof(prefix));
            return MakeVersion(prefix.major, prefix.minor, prefix.patch, EngineVersionSource::RuntimeAccessor, prefix.changelist);
         }
         __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION || GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ||
            GetExceptionCode() == EXCEPTION_ILLEGAL_INSTRUCTION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
         {
            return {};
         }
#else
         (void)function;
         return {};
#endif
      }

      inline EngineVersion ParseBuildBranch(const uint8_t* suffix, size_t size, size_t char_size, uint16_t major)
      {
         size_t cursor = 0;
         const auto character = [&]() -> uint32_t
         {
            if (cursor >= size / char_size) return UINT32_MAX;
            const auto* p = suffix + cursor * char_size;
            return char_size == 1 ? p[0] : uint32_t(p[0]) | (uint32_t(p[1]) << 8);
         };
         const auto number = [&](uint32_t limit, uint32_t& result)
         {
            const size_t start = cursor;
            for (uint32_t c = character(); c >= '0' && c <= '9'; c = character())
            {
               result = result * 10 + c - '0';
               if (result > limit) return false;
               ++cursor;
            }
            return cursor != start;
         };
         uint32_t minor = 0, patch = 0;
         if (!number(major == 4 ? 27 : 99, minor)) return {};
         if (character() == '.')
         {
            ++cursor;
            if (!number(UINT16_MAX, patch)) return {};
         }
         const auto end = character();
         if (end != 0 && end != '-' && end != '+') return {};
         return MakeVersion(major, uint16_t(minor), uint16_t(patch), EngineVersionSource::BuildBranch);
      }

      inline EngineVersion FindBuildBranch(HMODULE module)
      {
         const auto* base = reinterpret_cast<const uint8_t*>(module);
         if (!IsReadable(base, sizeof(IMAGE_DOS_HEADER))) return {};
         const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
         if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 1024 * 1024) return {};
         const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
         if (!IsReadable(nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.NumberOfSections > 96) return {};
         const Image image{base, nt->OptionalHeader.SizeOfImage};
         const auto* sections = IMAGE_FIRST_SECTION(nt);
         if (!image.Contains(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections) ||
            !IsReadable(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections)) return {};

         EngineVersion result;
         bool ambiguous = false;
         for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i)
         {
            const auto& section = sections[i];
            if (!(section.Characteristics & IMAGE_SCN_MEM_READ) || (section.Characteristics & IMAGE_SCN_MEM_EXECUTE) || section.VirtualAddress >= image.size) continue;
            const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
            const auto* begin = base + section.VirtualAddress;
            if (!IsReadable(begin, size)) continue;
            const auto* end = begin + size;
            const auto scan = [&](const auto& prefix, uint16_t major)
            {
               const auto* bytes = reinterpret_cast<const uint8_t*>(prefix);
               constexpr size_t char_size = sizeof(prefix[0]);
               constexpr size_t length = sizeof(prefix) - char_size;
               for (auto* p = begin; (p = std::search(p, end, bytes, bytes + length)) != end; ++p)
               {
                  const auto candidate = ParseBuildBranch(p + length, size_t(end - p) - length, char_size, major);
                  if (!candidate.IsKnown()) continue;
                  if (result.IsKnown() && result.value != candidate.value) ambiguous = true;
                  if (!result.IsKnown() || candidate.patch > result.patch) result = candidate;
               }
            };
            scan("++depot+UE4-Releases+4.", 4);
            scan(L"++depot+UE4-Releases+4.", 4);
            scan("++UE4+Release-4.", 4);
            scan(L"++UE4+Release-4.", 4);
            scan("++UE5+Release-5.", 5);
            scan(L"++UE5+Release-5.", 5);
         }
         return ambiguous ? EngineVersion{} : result;
      }

      inline EngineVersion FindUE3Version(HMODULE module)
      {
         const auto* base = reinterpret_cast<const uint8_t*>(module);
         if (!IsReadable(base, sizeof(IMAGE_DOS_HEADER))) return {};
         const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
         if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 1024 * 1024) return {};
         const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
         if (!IsReadable(nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.NumberOfSections > 96) return {};
         const Image image{base, nt->OptionalHeader.SizeOfImage};
         const auto* sections = IMAGE_FIRST_SECTION(nt);
         if (!image.Contains(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections) ||
            !IsReadable(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections)) return {};

         constexpr char ascii[] = "PPVolume_UberPostProcessEffect";
         constexpr wchar_t wide[] = L"PPVolume_UberPostProcessEffect";
         const auto* ascii_bytes = reinterpret_cast<const uint8_t*>(ascii);
         const auto* wide_bytes = reinterpret_cast<const uint8_t*>(wide);
         for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i)
         {
            const auto& section = sections[i];
            if (!(section.Characteristics & IMAGE_SCN_MEM_READ) || section.VirtualAddress >= image.size) continue;
            const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
            const auto* begin = base + section.VirtualAddress;
            if (!IsReadable(begin, size)) continue;
            const auto* end = begin + size;
            if (std::search(begin, end, ascii_bytes, ascii_bytes + sizeof(ascii) - sizeof(char)) != end ||
               std::search(begin, end, wide_bytes, wide_bytes + sizeof(wide) - sizeof(wchar_t)) != end)
               return {3, 0, 0, 300, 0, EngineVersionSource::UE3Signature};
         }
         return {};
      }

#if defined(_M_X64)
      // Older UE4 builds have GEngineVersion and GCompatibleWithEngineVersion instead of Current().
      // Look for the two globals next to each other. They share the same major, minor and branch,
      // even when the developer's branch name doesn't include the engine version.
      inline EngineVersion FindGlobalVersion(const Image& image, const IMAGE_SECTION_HEADER* sections, unsigned count)
      {
         struct GlobalVersion
         {
            VersionPrefix version;
            const wchar_t* branch;
            int32_t length, capacity;
         };
         static_assert(offsetof(GlobalVersion, branch) == 16 && sizeof(GlobalVersion) == 32);

         EngineVersion result;
         for (unsigned i = 0; i < count; ++i)
         {
            const auto& section = sections[i];
            if (!(section.Characteristics & IMAGE_SCN_MEM_WRITE) || (section.Characteristics & IMAGE_SCN_MEM_EXECUTE) || section.VirtualAddress >= image.size) continue;
            const auto* data = image.base + section.VirtualAddress;
            const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
            if (!IsReadable(data, size)) continue;

            for (size_t offset = 0; offset + 2 * sizeof(GlobalVersion) <= size; offset += alignof(GlobalVersion))
            {
               if (data[offset] != 4 && data[offset] != 5) continue;
               GlobalVersion a, b;
               std::memcpy(&a, data + offset, sizeof(a));
               std::memcpy(&b, data + offset + sizeof(a), sizeof(b));
               if (a.version.major != b.version.major || a.version.minor != b.version.minor) continue;
               if (a.length < 4 || a.length > 256 || a.length != b.length || a.capacity < a.length || b.capacity < b.length) continue;

               const bool newer_patch = a.version.patch > b.version.patch;
               const bool newer_build = a.version.patch == b.version.patch && a.version.changelist >= b.version.changelist;
               const auto& current = (newer_patch || newer_build) ? a.version : b.version;
               const auto candidate = MakeVersion(current.major, current.minor, current.patch, EngineVersionSource::RuntimeGlobals, current.changelist);
               if (!candidate.IsKnown()) continue;

               // The FString buffers are outside the image. Copy them safely before checking the branch.
               wchar_t first[256], second[256];
               const size_t bytes = a.length * sizeof(wchar_t);
               if (!ReadProcessMemory(GetCurrentProcess(), a.branch, first, bytes, nullptr) ||
                   !ReadProcessMemory(GetCurrentProcess(), b.branch, second, bytes, nullptr)) continue;
               if (first[0] != L'+' || first[1] != L'+' || first[a.length - 1] != 0) continue;
               if (std::find(first, first + a.length - 1, L'\0') != first + a.length - 1 || std::memcmp(first, second, bytes) != 0) continue;
               if (result.IsKnown() && result.value != candidate.value) return {};
               result = candidate;
            }
         }
         return result;
      }
#endif

      inline EngineVersion FindRuntimeVersion(HMODULE module)
      {
#if defined(_M_X64)
         const auto* base = reinterpret_cast<const uint8_t*>(module);
         if (!IsReadable(base, sizeof(IMAGE_DOS_HEADER))) return {};
         const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
         if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 1024 * 1024) return {};
         const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
         if (!IsReadable(nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
            nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt->FileHeader.NumberOfSections > 96) return {};
         const Image image{base, nt->OptionalHeader.SizeOfImage};
         const auto* sections = IMAGE_FIRST_SECTION(nt);
         if (!image.Contains(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections) ||
            !IsReadable(sections, sizeof(*sections) * nt->FileHeader.NumberOfSections)) return {};

         // Call-site patterns from the UE4/UE5 example, strengthened by validating the second callee.
         // From Lyall.
         constexpr auto ue4 = std::to_array<int>({0xE8,-1,-1,-1,-1,0x48,0x8B,0xC8,0xE8,-1,-1,-1,-1,0x44,0x8B,0xC8,-1,0x89,-1,-1,-1});
         constexpr auto ue5 = std::to_array<int>({0xE8,-1,-1,-1,-1,0x48,0x8B,0xC8,0xE8,-1,-1,-1,-1,-1,0x8B,-1,0x48,0x8D,-1,-1,-1,-1,-1,0x44,-1,-1});
         std::vector<const uint8_t*> candidates;
         for (unsigned section_index = 0; section_index < nt->FileHeader.NumberOfSections; ++section_index)
         {
            const auto& section = sections[section_index];
            if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 || section.VirtualAddress >= image.size) continue;
            const size_t size = (std::min)(size_t(section.Misc.VirtualSize), image.size - section.VirtualAddress);
            const auto* code = base + section.VirtualAddress;
            if (size < ue4.size() || !IsReadable(code, size)) continue;
            for (size_t offset = 0; offset <= size - ue4.size(); ++offset)
            {
               const auto* call = code + offset;
               if (call[0] != 0xE8 || (!Matches(call, size - offset, ue4) && !Matches(call, size - offset, ue5))) continue;
               const auto* accessor = image.ResolveCall(call);
               const auto* changelist_getter = image.ResolveCall(call + 8);
               if (!accessor || !changelist_getter || !IsChangelistGetter(image, changelist_getter)) continue;
               if (!ReferencedVersion(image, accessor).IsKnown()) continue;
               if (std::find(candidates.begin(), candidates.end(), accessor) != candidates.end()) continue;
               if (candidates.size() >= 16) return {}; // Ambiguous/unexpected code shape.
               candidates.push_back(accessor);
            }
         }

         EngineVersion result;
         for (const auto* accessor : candidates)
         {
            const EngineVersion candidate = InvokeAccessor(accessor);
            if (!candidate.IsKnown()) continue;
            if (candidate.value != ReferencedVersion(image, accessor).value) continue;
            if (result.IsKnown() && result.value != candidate.value) return {};
            // Current/CompatibleWith may share a call-site shape. Their major/minor agree;
            // prefer the newer patch/changelist for the full diagnostic version.
            if (!result.IsKnown() || candidate.patch > result.patch || (candidate.patch == result.patch && candidate.changelist > result.changelist))
               result = candidate;
         }
         if (!result.IsKnown()) return FindGlobalVersion(image, sections, nt->FileHeader.NumberOfSections);
         return result;
#else
         (void)module;
         return {};
#endif
      }
   }

   inline EngineVersion DetectEngineVersion()
   {
      const HMODULE module = GetModuleHandleW(nullptr); // The actual running game, not its launcher.

      uint64_t file_version = 0, product_version = 0;
      if (System::GetDLLVersion(System::GetModulePath(module), file_version, product_version))
      {
         auto version = EngineVersionDetail::FromResource(file_version, EngineVersionSource::FileVersionResource);
         if (version.IsKnown()) return version;
         version = EngineVersionDetail::FromResource(product_version, EngineVersionSource::ProductVersionResource);
         if (version.IsKnown()) return version;
      }

      // Newer UE4+ versions have a function to get the version of UE
      const auto version = EngineVersionDetail::FindRuntimeVersion(module);
      if (version.IsKnown()) return version;

      // Current() may not have initialized its lazy version object when the mod boots.
      const auto branch_version = EngineVersionDetail::FindBuildBranch(module);
      if (branch_version.IsKnown()) return branch_version;

      // Fallback on searching for UE3 patterns if it's not 4 or 5
      return EngineVersionDetail::FindUE3Version(module);
   }
}
