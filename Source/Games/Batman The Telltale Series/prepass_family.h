#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

#include "dxbc.h"

// The depth + normals prepass family (Season 1 and 2, ~90 pixel shaders, some with an alpha test). Each rebuilds the NDC of its pixel from SV_Position and writes the pixel's
// offset from the view ray (per object motion) to o0.zw:
//    mul  rA.xy, vPos.xyxx, cb0[10].xyxx                         (cb0[10].xy = 1 / output size)
//    mad  rA.xy, rA.xyxx, l(2, -2, 0, 0), l(-1, 1, 0, 0)
//    div  rB.zw, vN.xxxy, vN.zzzz ...
// "Classify()" finds that pair in a shader's bytecode (no hash list), so unknown variants are covered too.
namespace BatmanPrepassFamily
{
   constexpr uint32_t kInvSizeConstantBuffer = 0;
   constexpr uint32_t kInvSizeConstantRow = 10;

   // True if the DXBC container's program has "mul r.xy, SV_Position, cb0[10]" immediately followed by "mad r.xy, r, l(2,-2,..), l(-1,1,..)".
   // Stateless: safe to call from any thread.
   inline bool Classify(const uint8_t* code, size_t size)
   {
      std::vector<DXBC::Chunk> chunks;
      if (!DXBC::ReadChunks(code, size, &chunks))
         return false;
      const DXBC::Chunk* program = DXBC::FindChunk(&chunks, DXBC::FourCC("SHEX"), DXBC::FourCC("SHDR"));
      if (!program)
         return false;
      std::vector<uint32_t> tokens;
      std::vector<DXBC::Instruction> instructions;
      size_t first_body = 0;
      if (!DXBC::ReadProgram(*program, &tokens, &instructions, &first_body))
         return false;
      if (tokens.empty() || (DECODE_D3D10_SB_TOKENIZED_PROGRAM_TYPE(tokens[0]) != D3D10_SB_PIXEL_SHADER))
         return false;

      // The input register of SV_Position: "dcl_input_ps_siv linear noperspective vN.xy, position" (opcode, operand, register, system value name)
      int64_t position_register = -1;
      for (size_t i = 0; i < first_body; i++)
      {
         const DXBC::Instruction& instruction = instructions[i];
         if (instruction.opcode == D3D10_SB_OPCODE_DCL_INPUT_PS_SIV && instruction.length >= 4 && DECODE_D3D10_SB_OPERAND_TYPE(tokens[instruction.begin + 1]) == D3D10_SB_OPERAND_TYPE_INPUT &&
             tokens[instruction.begin + 3] == D3D10_SB_NAME_POSITION)
         {
            position_register = tokens[instruction.begin + 2];
            break;
         }
      }
      if (position_register < 0)
         return false;

      for (size_t i = first_body; i + 1 < instructions.size(); i++)
      {
         const DXBC::Instruction& mul = instructions[i];
         const DXBC::Instruction& mad = instructions[i + 1];
         // mul: opcode, temp dest (2 tokens), then an input (2 tokens) and a constant buffer row (3 tokens), in either order. mad: opcode, temp dest, temp source (2 each), 2 immediates (5 each)
         if (mul.opcode != D3D10_SB_OPCODE_MUL || mul.length != 8 || mad.opcode != D3D10_SB_OPCODE_MAD || mad.length != 15)
            continue;
         bool has_position = false, has_constants = false;
         DXBC::WalkOperands(tokens, mul, [&](size_t token_position, size_t first_index_position)
            {
               const uint32_t op_token = tokens[token_position];
               const D3D10_SB_OPERAND_TYPE type = DECODE_D3D10_SB_OPERAND_TYPE(op_token);
               const uint32_t dim = DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(op_token);
               if (type == D3D10_SB_OPERAND_TYPE_INPUT && dim == D3D10_SB_OPERAND_INDEX_1D && first_index_position != DXBC::NO_INDEX && DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, op_token) == D3D10_SB_OPERAND_INDEX_IMMEDIATE32)
                  has_position |= int64_t(tokens[first_index_position]) == position_register;
               else if (type == D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER && dim == D3D10_SB_OPERAND_INDEX_2D && first_index_position != DXBC::NO_INDEX && first_index_position + 1 < tokens.size() && DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, op_token) == D3D10_SB_OPERAND_INDEX_IMMEDIATE32 && DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(1, op_token) == D3D10_SB_OPERAND_INDEX_IMMEDIATE32)
                  has_constants |= tokens[first_index_position] == kInvSizeConstantBuffer && tokens[first_index_position + 1] == kInvSizeConstantRow;
               return true; });
         if (!has_position || !has_constants)
            continue;
         const size_t end = mad.begin + mad.length;
         const auto is_immediate = [&](size_t position)
         { return DECODE_D3D10_SB_OPERAND_TYPE(tokens[position]) == D3D10_SB_OPERAND_TYPE_IMMEDIATE32 && DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(tokens[position]) == D3D10_SB_OPERAND_4_COMPONENT; };
         const auto bits = [](float value)
         { uint32_t result; std::memcpy(&result, &value, 4); return result; };
         if (is_immediate(end - 10) && is_immediate(end - 5) && tokens[end - 9] == bits(2.f) && tokens[end - 8] == bits(-2.f) && tokens[end - 4] == bits(-1.f) && tokens[end - 3] == bits(1.f))
            return true;
      }
      return false;
   }
} // namespace BatmanPrepassFamily
