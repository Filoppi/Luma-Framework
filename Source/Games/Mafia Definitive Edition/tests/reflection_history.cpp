#include "../reflection_history.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>

// From an x64 MSVC developer prompt, at the repository root:
// cl /nologo /std:c++20 /EHsc /W4 /Fe:tmp\reflection-history-test.exe /Fo:tmp\reflection-history-test.obj "Source\Games\Mafia Definitive Edition\tests\reflection_history.cpp"
// Pass the original Dump/0xE967D545.cs_5_0.cso as argv[1], or run from its parent directory.
// argv[2] optionally selects the raw instruction output (no program/size header).
// Rewrap this output with the existing DXBC checksum script for native CreateComputeShader validation.

static void Check(bool passed, const char* name)
{
   if (!passed)
   {
      std::fprintf(stderr, "FAIL: %s\n", name);
      std::exit(1);
   }
}

static uint32_t ReadDword(const std::vector<std::byte>& bytes, size_t offset)
{
   Check(offset <= bytes.size() && bytes.size() - offset >= sizeof(uint32_t), "DXBC DWORD bounds");
   uint32_t value;
   std::memcpy(&value, bytes.data() + offset, sizeof(value));
   return value;
}

int main(int argc, char** argv)
{
   Check(argc <= 3, "usage: reflection-history-test.exe [original.cso [patched-bytecode.bin]]");
   std::ifstream file(argc >= 2 ? argv[1] : "Dump/0xE967D545.cs_5_0.cso", std::ios::binary | std::ios::ate);
   Check(file.is_open(), "open original reflection Dump (or pass its path)");
   const auto file_size = file.tellg();
   Check(file_size >= 32, "DXBC header present");
   std::vector<std::byte> container(static_cast<size_t>(file_size));
   file.seekg(0);
   Check(static_cast<bool>(file.read(reinterpret_cast<char*>(container.data()), static_cast<std::streamsize>(container.size()))), "read original Dump");
   Check(std::memcmp(container.data(), "DXBC", 4) == 0 && ReadDword(container, 24) == container.size(), "DXBC container size");
   const uint32_t chunk_count = ReadDword(container, 28);
   Check(chunk_count <= (container.size() - 32) / 4, "DXBC chunk table bounds");

   size_t chunk = 0;
   for (uint32_t i = 0; i < chunk_count; ++i)
   {
      const size_t offset = ReadDword(container, 32 + size_t(i) * 4);
      const uint32_t length = ReadDword(container, offset + 4);
      Check(offset + 8 <= container.size() && length <= container.size() - offset - 8, "DXBC chunk bounds");
      if (std::memcmp(container.data() + offset, "SHEX", 4) != 0 && std::memcmp(container.data() + offset, "SHDR", 4) != 0) continue;
      Check(chunk == 0 && length >= 8 && length % 4 == 0, "unique SHEX/SHDR chunk");
      Check(ReadDword(container, offset + 12) == length / 4, "program size includes its two header DWORDs");
      chunk = offset;
   }
   Check(chunk != 0, "find SHEX/SHDR instructions");
   const size_t code_offset = chunk + 16;
   const size_t original_size = ReadDword(container, chunk + 4) - 8;
   const auto* code = container.data() + code_offset;
   const std::vector<std::byte> original(code, code + original_size);

   constexpr uint32_t before[] = {0x08000033, 0x00100042, 1, 0x0010002a, 1, 0x0020800a, 0, 1};
   constexpr uint32_t after[] = {0x07000033, 0x00100042, 1, 0x0010002a, 1, 0x00004001, 0x3f800000};
   const auto* pattern = reinterpret_cast<const std::byte*>(before);
   const auto found = std::search(original.begin(), original.end(), pattern, pattern + sizeof(before));
   Check(found != original.end(), "real Dump contains the expected cap instruction");
   const size_t match = static_cast<size_t>(found - original.begin());
   size_t size = original_size;
   auto patched = MafiaDE::PatchReflectionHistoryCap(code, size);
   Check(patched != nullptr && size + 4 == original_size, "replace unique cap and shrink by one DWORD");
   Check(std::memcmp(patched.get(), original.data(), match) == 0, "all preceding qualification/spatial gates unchanged");
   Check(std::memcmp(patched.get() + match, after, sizeof(after)) == 0, "exact min r1.z, r1.z, l(1.0) instruction");
   Check(std::memcmp(patched.get() + match + sizeof(after), original.data() + match + sizeof(before), original_size - match - sizeof(before)) == 0, "all following bytes including .96875 cap unchanged");
   Check(std::memcmp(code, original.data(), original_size) == 0, "input remains unchanged");

   size_t rejected_size = size;
   Check(!MafiaDE::PatchReflectionHistoryCap(patched.get(), rejected_size) && rejected_size == size, "no match returns nullptr without changing size");
   uint32_t duplicate[16];
   std::memcpy(duplicate, before, sizeof(before));
   std::memcpy(duplicate + 8, before, sizeof(before));
   rejected_size = sizeof(duplicate);
   Check(!MafiaDE::PatchReflectionHistoryCap(reinterpret_cast<const std::byte*>(duplicate), rejected_size) && rejected_size == sizeof(duplicate), "multiple exact matches return nullptr without changing size");

   const char* output_path = argc == 3 ? argv[2] : "tmp/reflection-history-bytecode.bin";
   std::ofstream output(output_path, std::ios::binary);
   Check(output.is_open(), "open patched bytecode output");
   output.write(reinterpret_cast<const char*>(patched.get()), static_cast<std::streamsize>(size));
   output.close();
   Check(static_cast<bool>(output), "write patched bytecode output");
   std::printf("PASS: exact reflection cap replacement, no/multiple match rejection; %zu -> %zu bytes, saved to %s\n", original_size, size, output_path);
}
