#pragma once

#include <algorithm>
#if DEVELOPMENT
#include <atomic>
#endif
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "dxbc.h"

// The Telltale game clamps every lit material to 4.0 with "min o0.xyz, rN, l(4.0, 4.0, 4.0, 0.0)" at the end of its pixel shaders, which flattens
// bright lights in HDR. "Lift" rewrites that clamp to kCap in the shader's bytecode when the game creates the shader (no per-frame cost).
// kCap is the largest finite half float: the scene targets are R16G16B16A16_FLOAT, so the clamp no longer limits anything, it only keeps
// out-of-range values from becoming infinity there. Highlights are compressed to the display peak by the display composition alone.
namespace TelltaleLightCap
{
   constexpr float kVanillaCap = 4.f;
   constexpr float kCap = 65504.f;
#if DEVELOPMENT
   // Shaders patched so far (incremented with std::atomic_ref by the game's bytecode hook, exposed to the MCP in development builds)
   inline uint32_t g_patched_shaders = 0;
#endif

   // Rewrites the matching "min" clamps in the SHEX/SHDR program tokens ("program", "size" bytes) in place. Returns the number of edits
   // (0 leaves "program" untouched). "program" is the SHEX/SHDR chunk data INCLUDING its version and length tokens (what
   // "DXBC::SplitInstructions" takes: tokens[1] == size in tokens). Stateless, so it is safe to call from any thread.
   inline uint32_t Lift(uint8_t* program, size_t size)
   {
      if (size % sizeof(uint32_t) != 0 || size < 8)
         return 0;
      std::vector<uint32_t> tokens(size / sizeof(uint32_t));
      std::memcpy(tokens.data(), program, size);
      std::vector<DXBC::Instruction> instructions;
      if (!DXBC::SplitInstructions(tokens, &instructions))
         return 0;

      constexpr uint32_t vanilla_cap_bits[4] = {std::bit_cast<uint32_t>(kVanillaCap), std::bit_cast<uint32_t>(kVanillaCap), std::bit_cast<uint32_t>(kVanillaCap), 0u};
      constexpr uint32_t cap_bits = std::bit_cast<uint32_t>(kCap);
      constexpr uint32_t color_mask = D3D10_SB_OPERAND_4_COMPONENT_MASK_X | D3D10_SB_OPERAND_4_COMPONENT_MASK_Y | D3D10_SB_OPERAND_4_COMPONENT_MASK_Z;

      uint32_t edits = 0;
      for (const DXBC::Instruction& instruction : instructions)
      {
         if (instruction.opcode != D3D10_SB_OPCODE_MIN || DECODE_IS_D3D10_SB_OPCODE_EXTENDED(tokens[instruction.begin]))
            continue;
         const size_t end = instruction.begin + instruction.length;

         // The operands (destination, then two sources) are walked one by one. "DXBC::WalkOperands" can't be used here: it doesn't visit
         // IMMEDIATE32 operands, so the immediate clamp would never be seen.
         size_t positions[3] = {0, 0, 0};
         size_t i = instruction.begin + 1;
         bool walked = true;
         for (size_t k = 0; k < 3 && walked; k++)
         {
            positions[k] = i;
            i = DXBC::WalkOperand(tokens, i, end, [](size_t, size_t)
               { return true; });
            walked = (i != 0);
         }
         if (!walked || i != end)
            continue;

         // Destination: o0 with write mask xyz
         const uint32_t destination = tokens[positions[0]];
         if (DECODE_IS_D3D10_SB_OPERAND_EXTENDED(destination) || DECODE_D3D10_SB_OPERAND_TYPE(destination) != D3D10_SB_OPERAND_TYPE_OUTPUT)
            continue;
         if (DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(destination) != D3D10_SB_OPERAND_4_COMPONENT || DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(destination) != D3D10_SB_OPERAND_INDEX_1D || DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, destination) != D3D10_SB_OPERAND_INDEX_IMMEDIATE32 || tokens[positions[0] + 1] != 0)
            continue;
         if (DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(destination) != D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE || DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(destination) != color_mask)
            continue;

         // One source is the 4-component immediate (4.0, 4.0, 4.0, 0.0), bit exact. An IMMEDIATE32 operand ends with its 4 values.
         for (size_t source = 1; source <= 2; source++)
         {
            const size_t position = positions[source];
            const size_t operand_end = (source == 1 ? positions[2] : end);
            const uint32_t token = tokens[position];
            if (DECODE_D3D10_SB_OPERAND_TYPE(token) != D3D10_SB_OPERAND_TYPE_IMMEDIATE32 || DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(token) != D3D10_SB_OPERAND_4_COMPONENT)
               continue;
            const size_t values = operand_end - 4;
            if (std::equal(vanilla_cap_bits, vanilla_cap_bits + 4, tokens.begin() + values))
            {
               tokens[values] = cap_bits;
               tokens[values + 1] = cap_bits;
               tokens[values + 2] = cap_bits;
               edits++;
               break;
            }
         }
      }

      if (edits != 0)
      {
         std::memcpy(program, tokens.data(), size);
      }
      return edits;
   }
} // namespace TelltaleLightCap
