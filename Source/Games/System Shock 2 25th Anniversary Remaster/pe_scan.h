#pragma once

// Helpers for finding code in a loaded PE image (the game's main module): find a section by name, scan a byte pattern with wildcards inside a range, and
// copy memory of the game with SEH protection. Header only, no state, no D3D or ReShade dependency.
//
// A pattern is written as hex bytes separated by spaces, "??" (or "?") is a wildcard: "48 89 5C 24 ?? 57". The scan looks for the first non wildcard byte with
// memchr and only compares the rest at those positions, and a read fault inside the range (a decommitted page) ends the scan instead of crashing.
// The functions with "__try" use no C++ objects with destructors (a requirement of SEH), they take raw pointers.

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace SS2PEScan
{
   struct Section
   {
      const uint8_t* begin = nullptr;
      size_t size = 0;
   };

   // A parsed pattern: "mask[i]" is 0xFF for a byte that must match, 0 for a wildcard
   struct Pattern
   {
      std::vector<uint8_t> bytes;
      std::vector<uint8_t> mask;
      size_t anchor = 0; // Index of the first non wildcard byte (the one memchr looks for)

      bool Empty() const { return bytes.empty(); }
   };

   // memcpy that returns false instead of faulting when the source (or the destination) is not readable (writable)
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

   // Reads "count" elements of "element_size" bytes spaced "stride" apart, packed into "destination" (count * element_size bytes)
   inline bool SafeCopyStrided(void* destination, const void* source, size_t count, size_t element_size, size_t stride)
   {
      __try
      {
         uint8_t* out = static_cast<uint8_t*>(destination);
         const uint8_t* in = static_cast<const uint8_t*>(source);
         for (size_t i = 0; i < count; i++)
         {
            memcpy(out, in, element_size);
            out += element_size;
            in += stride;
         }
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

   namespace Detail
   {
      // The PE walk, on raw pointers only (SEH). The headers are validated before anything is dereferenced through them.
      inline bool FindSectionRaw(const uint8_t* base, const char* name, const uint8_t** out_begin, size_t* out_size)
      {
         __try
         {
            const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x10000)
               return false;
            const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
               return false;
            const IMAGE_SECTION_HEADER* sections = IMAGE_FIRST_SECTION(nt);
            for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++)
            {
               if (strncmp(reinterpret_cast<const char*>(sections[i].Name), name, 8) == 0)
               {
                  *out_begin = base + sections[i].VirtualAddress;
                  *out_size = sections[i].Misc.VirtualSize != 0 ? sections[i].Misc.VirtualSize : sections[i].SizeOfRawData;
                  return true;
               }
            }
            return false;
         }
         __except (EXCEPTION_EXECUTE_HANDLER)
         {
            return false;
         }
      }

      // Counts the matches of bytes/mask (length bytes) in [begin, begin + size), the first one in "first" (null if none). A read fault ends the scan (the matches so far are kept).
      inline size_t ScanRaw(const uint8_t* begin, size_t size, const uint8_t* bytes, const uint8_t* mask, size_t length, size_t anchor, size_t max_hits, const uint8_t** first)
      {
         size_t hits = 0;
         *first = nullptr;
         if (length == 0 || anchor >= length || size < length)
            return 0;
         __try
         {
            const uint8_t anchor_byte = bytes[anchor];
            const uint8_t* const last_start = begin + (size - length); // The last position a match can start at
            const uint8_t* search = begin + anchor;
            const uint8_t* const search_end = last_start + anchor + 1; // One past the last anchor position
            while (search < search_end && hits < max_hits)
            {
               const uint8_t* found = static_cast<const uint8_t*>(memchr(search, anchor_byte, static_cast<size_t>(search_end - search)));
               if (found == nullptr)
                  break;
               const uint8_t* candidate = found - anchor;
               size_t j = 0;
               while (j < length && (mask[j] == 0 || candidate[j] == bytes[j]))
                  j++;
               if (j == length && hits++ == 0)
                  *first = candidate;
               search = found + 1;
            }
         }
         __except (EXCEPTION_EXECUTE_HANDLER)
         {
         }
         return hits;
      }
   } // namespace Detail

   // The section "name" (up to 8 characters, e.g. ".text") of a loaded module (the module's base address, e.g. "GetModuleHandleW(nullptr)"). False if the headers are not a x64 PE or the section is missing.
   inline bool FindSection(const void* module_base, const char* name, Section& out)
   {
      out = Section{};
      if (module_base == nullptr || name == nullptr)
         return false;
      const uint8_t* begin = nullptr;
      size_t size = 0;
      if (!Detail::FindSectionRaw(static_cast<const uint8_t*>(module_base), name, &begin, &size))
         return false;
      out.begin = begin;
      out.size = size;
      return true;
   }

   // "48 89 ?? 5C": hex bytes, "??" or "?" is a wildcard. False (empty pattern) if the text is malformed or has no fixed byte.
   inline bool ParsePattern(const char* signature, Pattern& out)
   {
      out = Pattern{};
      if (signature == nullptr)
         return false;
      const auto hex = [](char c) -> int
      {
         if (c >= '0' && c <= '9')
            return c - '0';
         if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
         if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;
         return -1;
      };
      for (const char* c = signature; *c != '\0';)
      {
         if (*c == ' ')
         {
            c++;
            continue;
         }
         if (*c == '?')
         {
            out.bytes.push_back(0);
            out.mask.push_back(0);
            c += (c[1] == '?') ? 2 : 1;
            continue;
         }
         const int high = hex(c[0]);
         const int low = c[0] != '\0' ? hex(c[1]) : -1;
         if (high < 0 || low < 0)
         {
            out = Pattern{};
            return false;
         }
         out.bytes.push_back(static_cast<uint8_t>(high * 16 + low));
         out.mask.push_back(0xFF);
         c += 2;
      }
      bool anchored = false;
      for (size_t i = 0; i < out.mask.size(); i++)
      {
         if (out.mask[i] != 0)
         {
            out.anchor = i;
            anchored = true;
            break;
         }
      }
      if (!anchored)
      {
         out = Pattern{};
         return false;
      }
      return true;
   }

   // The number of matches of the pattern in the range (stopping at "max_hits"), the first one in "first" (null if none)
   inline size_t Scan(const uint8_t* begin, size_t size, const Pattern& pattern, const uint8_t*& first, size_t max_hits = SIZE_MAX)
   {
      first = nullptr;
      if (begin == nullptr || pattern.Empty())
         return 0;
      return Detail::ScanRaw(begin, size, pattern.bytes.data(), pattern.mask.data(), pattern.bytes.size(), pattern.anchor, max_hits, &first);
   }

   inline size_t Scan(const Section& range, const Pattern& pattern, const uint8_t*& first, size_t max_hits = SIZE_MAX)
   {
      return Scan(range.begin, range.size, pattern, first, max_hits);
   }

   // Parses and scans in one go (0 hits for a malformed signature)
   inline size_t Scan(const Section& range, const char* signature, const uint8_t*& first, size_t max_hits = SIZE_MAX)
   {
      first = nullptr;
      Pattern pattern;
      if (!ParsePattern(signature, pattern))
         return 0;
      return Scan(range, pattern, first, max_hits);
   }
} // namespace SS2PEScan
