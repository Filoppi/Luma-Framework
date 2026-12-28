#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dxbc.h"

// Motion vectors for a game that renders none, by patching whole DXBC containers (their signatures change).
// Vertex shaders run twice: the second run reads the previous frame's per-draw constants (and resources) from other slots, and only
// its SV_Position is kept, as an extra output. The first run's SV_Position is also copied to an extra output (outputs can't be read
// back), then jittered. Pixel shaders write the UV space delta from the current to the previous position to an extra target.
// The slots and registers are described by a "Layout" (see "MotionVectorPatches.h").
namespace MotionVectorPatch
{
   using namespace DXBC;

   constexpr char SEMANTIC_NAME[] = "LUMAMV";

   // A game input: its semantic name and index
   struct InputSemantic
   {
      std::string_view name;
      uint32_t index;
   };

   struct Layout
   {
      static constexpr uint32_t NO_ROW = UINT32_MAX;

      // The per-draw buffer every projecting vertex shader declares: the jitter buffer's declaration goes after it. A shader without it
      // is refused.
      uint32_t object_slot;
      // Per-draw constant buffers, and the slots of the previous frame's copies the second run reads
      std::span<const std::pair<uint32_t, uint32_t>> previous_slots;
      // The jitter buffer. c0.xy: the upscaler's projection jitter in NDC, added to SV_Position after its unjittered copy, so motion
      // vectors never contain it.
      uint32_t jitter_slot = 9;
      // The second run reads t0 to t<resource_slots - 1> at t<previous_resources_slot> on
      uint32_t resource_slots = 16;
      uint32_t previous_resources_slot = 64;
      // Past every register the game uses, within the shader model's limit (32 on SM5, 16 vertex outputs on SM4)
      uint32_t current_position_register;
      uint32_t previous_position_register;
      // Past the game's targets
      uint32_t target_slot;
      // If set, the first "object_slot" row of the view projection: vertex shaders that never read it are refused (they don't draw the
      // scene's camera view)
      uint32_t view_projection_row = NO_ROW;
      // If set, the second run's resource reads go to the copies at "previous_resources_slot" (declared there). Otherwise the previous
      // frame's resources are the current ones, so they are read from the same registers.
      bool remap_resources = true;
      // If set, the second run reads a previous position input: an added input "previous_position_semantic" (index 0) at the first free
      // input register, declared like the POSITION input, replaces every read of the POSITION input in the second run. The first run is
      // unchanged. The input layout must then provide that semantic too. A shader that doesn't read POSITION gets none (nothing to redirect).
      bool previous_position_input = false;
      std::string_view previous_position_semantic = "LUMAPREVPOS";
      // The game inputs the second run may redirect to the added one, in order: the first the shader reads is redirected (the others stay)
      std::span<const InputSemantic> previous_position_candidates = {};

      constexpr uint32_t PreviousSlot(uint32_t slot) const
      {
         for (const auto& [current, previous] : previous_slots)
         {
            if (current == slot)
               return previous;
         }
         return slot;
      }
   };

   // D3D9 games through dgVoodoo: the slots and registers come from its translation, not the game
   namespace DgVoodoo
   {
      // dgVoodoo mirrors every D3D9 vertex shader constant into vc4 (c<N> at cb4[N + 20]); the second run reads the previous
      // frame's copy at b10. vc3 holds dgVoodoo's own per-device constants, the same in both runs.
      constexpr uint32_t OBJECT_SLOT = 4;
      constexpr uint32_t OBJECT_ROW_OFFSET = 20;
      constexpr std::pair<uint32_t, uint32_t> PREVIOUS_SLOTS[] = {{OBJECT_SLOT, 10}};
      constexpr uint32_t JITTER_SLOT = 9;
      // The second run reads t0-t15 at t64-t79
      constexpr uint32_t RESOURCE_SLOTS = 16;
      constexpr uint32_t PREVIOUS_RESOURCES_SLOT = 64;
      // Past every register the translated shaders use (vertex outputs end at o12), within SM4's 16 vertex outputs
      // (D3D10_VS_OUTPUT_REGISTER_COUNT), which dgVoodoo 2.81.3 emits
      constexpr uint32_t CURRENT_POSITION_REGISTER = 14;
      constexpr uint32_t PREVIOUS_POSITION_REGISTER = 15;
      // Past D3D9's 4 simultaneous targets, within SM4's 8
      constexpr uint32_t TARGET_SLOT = 4;

      constexpr Layout MakeLayout(uint32_t view_projection_row = Layout::NO_ROW)
      {
         return {
            .object_slot = OBJECT_SLOT,
            .previous_slots = PREVIOUS_SLOTS,
            .jitter_slot = JITTER_SLOT,
            .resource_slots = RESOURCE_SLOTS,
            .previous_resources_slot = PREVIOUS_RESOURCES_SLOT,
            .current_position_register = CURRENT_POSITION_REGISTER,
            .previous_position_register = PREVIOUS_POSITION_REGISTER,
            .target_slot = TARGET_SLOT,
            .view_projection_row = view_projection_row,
         };
      }
   } // namespace DgVoodoo

   // Batman: The Telltale Series (native DX11, SM5). Its per-draw constants of the previous frame are the second run's copies at cb10-cb13
   // (cb0-cb3 are the current ones), its resources are read from the same registers, and the second run reads a previous copy of the
   // position input: TEXCOORD7 if the shader reads it, else POSITION, else none.
   // Register scan of "Dump" (96 VS, 481 PS): VS outputs o0-o7 (max 7), VS inputs v0-v6, PS inputs v0-v8 (max 8), PS targets o0-o3 (max 3).
   // The position registers are past all of them (9 and 10); the target is past the targets (o4). VS constant buffers are cb0-cb5, so
   // the jitter (cb9) and the previous copies (cb10-cb13) are free.
   namespace Batman
   {
      constexpr std::pair<uint32_t, uint32_t> PREVIOUS_SLOTS[] = {{0, 10}, {1, 11}, {2, 12}, {3, 13}};
      // Skinned draws take their position from TEXCOORD7 (compute-skinned buffer), the others from POSITION (unskinned, or unused)
      constexpr InputSemantic PREVIOUS_POSITION_CANDIDATES[] = {{"TEXCOORD", 7}, {"POSITION", 0}};

      constexpr Layout MakeLayout()
      {
         return {
            .object_slot = 0,
            .previous_slots = PREVIOUS_SLOTS,
            .jitter_slot = 9,
            .current_position_register = 9,
            .previous_position_register = 10,
            .target_slot = 4,
            .view_projection_row = Layout::NO_ROW,
            .remap_resources = false,
            .previous_position_input = true,
            .previous_position_candidates = PREVIOUS_POSITION_CANDIDATES,
         };
      }
   } // namespace Batman

   // What the second run of a patched vertex shader reads instead of a game input: the runtime feeds "added" (the previous frame's copy of
   // "source" data, e.g. the same vertex buffer) with an input layout element of that semantic, mask like the source's
   struct PreviousInputRedirect
   {
      bool redirected = false;
      std::string_view source_semantic;
      uint32_t source_index = 0;
      std::string_view added_semantic;
      uint32_t added_index = 0;
   };

   // The vertex shader with the second run, or empty if unpatchable (the draw then keeps the original shaders)
   inline std::vector<uint8_t> PatchVertexShader(const uint8_t* code, size_t size, const Layout& layout, std::string* error, PreviousInputRedirect* redirect_out = nullptr)
   {
      std::vector<Chunk> chunks;
      if (!ReadChunks(code, size, &chunks))
         return (*error = "container", std::vector<uint8_t>());
      Chunk* const program = FindChunk(&chunks, FourCC("SHEX"), FourCC("SHDR"));
      Chunk* const output_signature = FindChunk(&chunks, FourCC("OSGN"));
      std::vector<SignatureElement> outputs;
      if (!program || !output_signature || !ReadSignature(output_signature->data, &outputs))
         return (*error = "chunks", std::vector<uint8_t>());
      Chunk* const input_signature = FindChunk(&chunks, FourCC("ISGN"));
      std::vector<SignatureElement> inputs;
      if (layout.previous_position_input && (!input_signature || !ReadSignature(input_signature->data, &inputs)))
         return (*error = "input chunks", std::vector<uint8_t>());
      const auto position = std::ranges::find_if(outputs, [](const SignatureElement& element)
         { return element.system_value == 1; }); // D3D_NAME_POSITION
      if (position == outputs.end() || std::ranges::any_of(outputs, [&](const SignatureElement& element)
                                          { return element.reg >= layout.current_position_register; }))
         return (*error = "outputs", std::vector<uint8_t>());
      const uint32_t position_register = position->reg;

      std::vector<uint32_t> tokens;
      std::vector<Instruction> instructions;
      size_t first_body;
      if (!ReadProgram(*program, &tokens, &instructions, &first_body))
         return (*error = "lengths", std::vector<uint8_t>());
      if (first_body >= instructions.size() || instructions.back().opcode != D3D10_SB_OPCODE_RET || std::count_if(instructions.begin() + first_body, instructions.end(), [](const Instruction& instruction)
                                                                                                       { return instruction.opcode == D3D10_SB_OPCODE_RET; }) != 1)
         return (*error = "returns", std::vector<uint8_t>());

      // Added declarations: each per-draw constant buffer again at its previous frame slot (same size and indexing), each resource
      // again at the second run's slots, the jitter buffer, the two outputs, one temp
      const auto is_resource_declaration = [](D3D10_SB_OPCODE_TYPE opcode)
      { return opcode == D3D10_SB_OPCODE_DCL_RESOURCE || opcode == D3D11_SB_OPCODE_DCL_RESOURCE_RAW || opcode == D3D11_SB_OPCODE_DCL_RESOURCE_STRUCTURED; };
      size_t object_index = first_body;
      for (size_t i = 0; i < first_body; i++)
      {
         const Instruction& instruction = instructions[i];
         if (instruction.opcode == D3D10_SB_OPCODE_DCL_INDEX_RANGE || instruction.opcode == D3D11_SB_OPCODE_DCL_FUNCTION_BODY)
            return (*error = "declarations", std::vector<uint8_t>());
         // A 1D immediate register: operand token, then the slot
         if (layout.remap_resources && is_resource_declaration(instruction.opcode) && (instruction.length < 3 || DECODE_D3D10_SB_OPERAND_TYPE(tokens[instruction.begin + 1]) != D3D10_SB_OPERAND_TYPE_RESOURCE || DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(tokens[instruction.begin + 1]) != D3D10_SB_OPERAND_INDEX_1D || tokens[instruction.begin + 2] >= layout.resource_slots))
            return (*error = "resources", std::vector<uint8_t>());
         if (instruction.opcode == D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER && instruction.length == 4)
         {
            const uint32_t slot = tokens[instruction.begin + 2];
            if (slot == layout.jitter_slot || std::ranges::any_of(layout.previous_slots, [&](const auto& slots)
                                                 { return slots.second == slot; }))
               return (*error = "slot taken", std::vector<uint8_t>());
            if (slot == layout.object_slot)
            {
               object_index = i;
            }
         }
      }
      if (object_index == first_body)
         return (*error = "no object constants", std::vector<uint8_t>());
      const size_t last_output = FindLastDeclaration(instructions, first_body, {D3D10_SB_OPCODE_DCL_OUTPUT, D3D10_SB_OPCODE_DCL_OUTPUT_SIV, D3D10_SB_OPCODE_DCL_OUTPUT_SGV});

      // The previous input: the first of the layout's candidates the shader reads (its declaration, with the same mask, is copied after
      // itself at the first free input register). The second run reads that copy instead of the candidate.
      SignatureElement previous_input{};
      size_t source_declaration = first_body;
      uint32_t source_input_register = 0, previous_input_register = 0;
      PreviousInputRedirect found;
      if (layout.previous_position_input)
      {
         for (size_t i = 0; i < first_body; i++)
         {
            const Instruction& instruction = instructions[i];
            if (instruction.length >= 3 && DECODE_D3D10_SB_OPERAND_TYPE(tokens[instruction.begin + 1]) == D3D10_SB_OPERAND_TYPE_INPUT && DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(tokens[instruction.begin + 1]) == D3D10_SB_OPERAND_INDEX_1D &&
                (instruction.opcode == D3D10_SB_OPCODE_DCL_INPUT || instruction.opcode == D3D10_SB_OPCODE_DCL_INPUT_SGV || instruction.opcode == D3D10_SB_OPCODE_DCL_INPUT_SIV))
               previous_input_register = (std::max)(previous_input_register, tokens[instruction.begin + 2] + 1);
         }
         for (const SignatureElement& element : inputs)
            previous_input_register = (std::max)(previous_input_register, element.reg + 1);
         for (const InputSemantic& candidate : layout.previous_position_candidates)
         {
            const auto element = std::ranges::find_if(inputs, [&](const SignatureElement& input)
               { return input.name == candidate.name && input.semantic_index == candidate.index && input.system_value == 0; });
            if (element == inputs.end())
               continue;
            size_t declaration = first_body;
            for (size_t i = 0; i < first_body; i++)
            {
               const Instruction& instruction = instructions[i];
               if (instruction.opcode == D3D10_SB_OPCODE_DCL_INPUT && instruction.length == 3 && DECODE_D3D10_SB_OPERAND_TYPE(tokens[instruction.begin + 1]) == D3D10_SB_OPERAND_TYPE_INPUT && DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(tokens[instruction.begin + 1]) == D3D10_SB_OPERAND_INDEX_1D && tokens[instruction.begin + 2] == element->reg)
                  declaration = i;
            }
            if (declaration == first_body)
               continue; // Not read by the shader
            source_declaration = declaration;
            source_input_register = element->reg;
            previous_input = *element;
            previous_input.name = std::string(layout.previous_position_semantic);
            previous_input.semantic_index = 0;
            found = {.redirected = true, .source_semantic = candidate.name, .source_index = candidate.index, .added_semantic = layout.previous_position_semantic, .added_index = 0};
            break;
         }
         if (found.redirected && previous_input_register >= 32)
            return (*error = "input registers", std::vector<uint8_t>());
         previous_input.reg = previous_input_register;
      }
      // A shader reading none of the candidates has nothing to redirect: it keeps its second run's reads, and gets no added input
      const bool redirect = found.redirected;
      if (redirect_out)
         *redirect_out = found;

      uint32_t scratch;
      std::vector<uint32_t> declarations = CopyDeclarations(tokens, instructions, first_body, 1, &scratch, [&](size_t i)
         {
            const Instruction& instruction = instructions[i];
            std::vector<uint32_t> added;
            if (i == source_declaration)
            {
               added.assign(tokens.begin() + instruction.begin, tokens.begin() + instruction.begin + instruction.length);
               added[2] = previous_input_register;
            }
            if (layout.remap_resources && is_resource_declaration(instruction.opcode))
            {
               added.assign(tokens.begin() + instruction.begin, tokens.begin() + instruction.begin + instruction.length);
               added[2] += layout.previous_resources_slot;
            }
            else if (instruction.opcode == D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER && instruction.length == 4)
            {
               if (layout.PreviousSlot(tokens[instruction.begin + 2]) != tokens[instruction.begin + 2])
               {
                  added.assign(tokens.begin() + instruction.begin, tokens.begin() + instruction.begin + instruction.length);
                  added[2] = layout.PreviousSlot(added[2]);
               }
               if (i == object_index)
               {
                  // The jitter: one register, immediate indexing
                  const size_t jitter_offset = added.size();
                  added.insert(added.end(), tokens.begin() + instruction.begin, tokens.begin() + instruction.begin + instruction.length);
                  added[jitter_offset] &= ~D3D10_SB_CONSTANT_BUFFER_ACCESS_PATTERN_MASK;
                  added[jitter_offset + 2] = layout.jitter_slot;
                  added[jitter_offset + 3] = 1;
               }
            }
            if (i == last_output)
            {
               for (const uint32_t reg : {layout.current_position_register, layout.previous_position_register})
                  added.insert(added.end(), {ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_DCL_OUTPUT) | ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(3), Destination(D3D10_SB_OPERAND_TYPE_OUTPUT, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL), reg});
            }
            return added; });

      // The two runs. Outputs are only ever destinations in vertex shaders.
      std::vector<uint32_t> body;
      bool projects = layout.view_projection_row == Layout::NO_ROW;
      for (int run = 0; run < 2; run++)
      {
         const bool previous = run == 1;
         for (size_t i = first_body; i < instructions.size(); i++)
         {
            const Instruction& instruction = instructions[i];
            if (!previous && i + 1 == instructions.size())
               break; // The first run's ret
            if (instruction.opcode == D3D10_SB_OPCODE_LABEL || instruction.opcode == D3D10_SB_OPCODE_CALL || instruction.opcode == D3D10_SB_OPCODE_CALLC || instruction.opcode == D3D11_SB_OPCODE_INTERFACE_CALL || instruction.opcode == D3D10_SB_OPCODE_RETC || instruction.opcode == D3D10_SB_OPCODE_CUSTOMDATA)
               return (*error = "control flow", std::vector<uint8_t>());
            const size_t offset = body.size();
            body.insert(body.end(), tokens.begin() + instruction.begin, tokens.begin() + instruction.begin + instruction.length);
            bool supported = true;
            const bool walked = WalkOperands(tokens, instruction, [&](size_t token_position, size_t index_position)
               {
                  uint32_t& token = body[offset + token_position - instruction.begin];
                  const D3D10_SB_OPERAND_TYPE type = DECODE_D3D10_SB_OPERAND_TYPE(token);
                  if (type == D3D10_SB_OPERAND_TYPE_OUTPUT)
                  {
                     if (index_position == NO_INDEX || DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, token) != D3D10_SB_OPERAND_INDEX_IMMEDIATE32)
                        return supported = false;
                     uint32_t& index = body[offset + index_position - instruction.begin];
                     // SV_Position goes to the scratch temp in the first run (copied to its output and ours after), to ours in
                     // the second. The second run's other outputs go to the scratch temp, dead.
                     if (previous && index == position_register)
                     {
                        index = layout.previous_position_register;
                     }
                     else if (!previous && index != position_register)
                     {
                        return true;
                     }
                     else
                     {
                        token = (token & ~D3D10_SB_OPERAND_TYPE_MASK) | ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_TEMP);
                        index = scratch;
                     }
                  }
                  else if (previous && redirect && type == D3D10_SB_OPERAND_TYPE_INPUT && index_position != NO_INDEX && DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, token) == D3D10_SB_OPERAND_INDEX_IMMEDIATE32 && tokens[index_position] == source_input_register)
                  {
                     // The second run reads the previous position input instead of POSITION
                     body[offset + index_position - instruction.begin] = previous_input_register;
                  }
                  else if (previous && type == D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER && index_position != NO_INDEX)
                  {
                     uint32_t& index = body[offset + index_position - instruction.begin];
                     index = layout.PreviousSlot(index);
                  }
                  else if (type == D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER && DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(token) == D3D10_SB_OPERAND_INDEX_2D && index_position != NO_INDEX && tokens[index_position] == layout.object_slot && DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(1, token) == D3D10_SB_OPERAND_INDEX_IMMEDIATE32)
                  {
                     const uint32_t row = tokens[index_position + 1];
                     projects |= row >= layout.view_projection_row && row < layout.view_projection_row + 4;
                  }
                  else if (previous && layout.remap_resources && type == D3D10_SB_OPERAND_TYPE_RESOURCE)
                  {
                     if (index_position == NO_INDEX || DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, token) != D3D10_SB_OPERAND_INDEX_IMMEDIATE32)
                        return supported = false;
                     body[offset + index_position - instruction.begin] += layout.previous_resources_slot;
                  }
                  return true; });
            if (!walked || !supported)
               return (*error = "operands", std::vector<uint8_t>());
         }
         if (!previous)
         {
            // Our unjittered current position output, then SV_Position with xy += jitter * w
            constexpr uint32_t mov = ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_MOV) | ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(5);
            constexpr uint32_t jitter_operand = ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) | ENCODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE(0, 1, 0, 0) | ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER) | ENCODE_D3D10_SB_OPERAND_INDEX_DIMENSION(D3D10_SB_OPERAND_INDEX_2D) | ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, D3D10_SB_OPERAND_INDEX_IMMEDIATE32) | ENCODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(1, D3D10_SB_OPERAND_INDEX_IMMEDIATE32);
            body.insert(body.end(), {
                                       mov,
                                       Destination(D3D10_SB_OPERAND_TYPE_OUTPUT, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL),
                                       layout.current_position_register,
                                       Source(D3D10_SB_OPERAND_TYPE_TEMP, 0, 1, 2, 3),
                                       scratch,
                                       ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_MAD) | ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(10),
                                       Destination(D3D10_SB_OPERAND_TYPE_TEMP, MASK_XY),
                                       scratch,
                                       jitter_operand,
                                       layout.jitter_slot,
                                       0,
                                       Source(D3D10_SB_OPERAND_TYPE_TEMP, 3, 3, 3, 3),
                                       scratch,
                                       Source(D3D10_SB_OPERAND_TYPE_TEMP, 0, 1, 0, 0),
                                       scratch,
                                       mov,
                                       Destination(D3D10_SB_OPERAND_TYPE_OUTPUT, D3D10_SB_OPERAND_4_COMPONENT_MASK_ALL),
                                       position_register,
                                       Source(D3D10_SB_OPERAND_TYPE_TEMP, 0, 1, 2, 3),
                                       scratch,
                                    });
         }
      }

      if (!projects)
         return (*error = "screen space (view projection unused)", std::vector<uint8_t>());
      declarations.insert(declarations.end(), body.begin(), body.end());
      WriteProgram(&declarations, program);

      SignatureElement element = {.name = SEMANTIC_NAME, .semantic_index = 0, .system_value = 0, .component_type = 3 /* float */, .reg = layout.current_position_register, .mask = 0xF, .rw_mask = 0};
      outputs.push_back(element);
      element.semantic_index = 1;
      element.reg = layout.previous_position_register;
      outputs.push_back(element);
      output_signature->data = WriteSignature(outputs);
      if (redirect)
      {
         inputs.push_back(previous_input);
         input_signature->data = WriteSignature(inputs);
      }
      return WriteChunks(chunks);
   }

   // A pixel shader's color target: known by name, its system value is left undefined in the signature
   inline bool IsTarget(const SignatureElement& element)
   {
      return _stricmp(element.name.c_str(), "SV_Target") == 0;
   }

   // A pixel shader's container, signatures and program, checked for the pixel shader patches: game targets below the layout's
   // "target_slot", inputs below the added ones, one final ret. "targets_only" also refuses other outputs (depth writers such as
   // dgVoodoo's depth restores, as a target declared after oDepth).
   struct PixelShader
   {
      std::vector<Chunk> chunks;
      Chunk* program = nullptr;
      Chunk* input_signature = nullptr;
      Chunk* output_signature = nullptr;
      std::vector<SignatureElement> inputs, outputs;
      SignatureElement target;
      std::vector<uint32_t> tokens;
      std::vector<Instruction> instructions;
      size_t first_body = 0;
   };

   inline bool ReadPixelShader(const uint8_t* code, size_t size, const Layout& layout, PixelShader* shader, std::string* error, bool targets_only)
   {
      if (!ReadChunks(code, size, &shader->chunks))
         return (*error = "container", false);
      shader->program = FindChunk(&shader->chunks, FourCC("SHEX"), FourCC("SHDR"));
      shader->input_signature = FindChunk(&shader->chunks, FourCC("ISGN"));
      shader->output_signature = FindChunk(&shader->chunks, FourCC("OSGN"));
      if (!shader->program || !shader->input_signature || !shader->output_signature || !ReadSignature(shader->input_signature->data, &shader->inputs) || !ReadSignature(shader->output_signature->data, &shader->outputs))
         return (*error = "chunks", false);
      const auto target = std::ranges::find_if(shader->outputs, IsTarget);
      if (target == shader->outputs.end() || std::ranges::any_of(shader->outputs, [&](const SignatureElement& element)
                                                { return (IsTarget(element) ? element.reg >= layout.target_slot : targets_only); }) ||
          std::ranges::any_of(shader->inputs, [&](const SignatureElement& element)
             { return element.reg >= layout.current_position_register; }))
         return (*error = "signatures", false);
      shader->target = *target;

      if (!ReadProgram(*shader->program, &shader->tokens, &shader->instructions, &shader->first_body))
         return (*error = "lengths", false);
      const auto& instructions = shader->instructions;
      if (shader->first_body >= instructions.size() || instructions.back().opcode != D3D10_SB_OPCODE_RET || std::ranges::any_of(instructions.begin() + shader->first_body, instructions.end() - 1, [](const Instruction& instruction)
                                                                                                               { return instruction.opcode == D3D10_SB_OPCODE_RET || instruction.opcode == D3D10_SB_OPCODE_RETC; }))
         return (*error = "returns", false);
      return true;
   }

   // The pixel shader motion vector pieces "PatchPixelShader" adds: the two position inputs (declared after the last input, or before
   // the first output), the delta written to "target_slot".xy and their signature entries.

   // The declaration the position inputs go after, "first_body" (refused) without an output declaration, or one that comes first
   inline size_t FindMotionVectorInputsPosition(const std::vector<Instruction>& instructions, size_t first_body)
   {
      const size_t first_output = size_t(std::ranges::find_if(instructions.begin(), instructions.begin() + first_body, [](const Instruction& instruction)
                                            { return instruction.opcode == D3D10_SB_OPCODE_DCL_OUTPUT; }) -
                                         instructions.begin());
      if (first_output == first_body || first_output == 0)
         return first_body;
      const size_t last_input = FindLastDeclaration(instructions, first_body, {D3D10_SB_OPCODE_DCL_INPUT_PS, D3D10_SB_OPCODE_DCL_INPUT_PS_SGV, D3D10_SB_OPCODE_DCL_INPUT_PS_SIV});
      return (last_input != first_body ? last_input : (first_output - 1));
   }

   inline void AppendMotionVectorInputDeclarations(std::vector<uint32_t>* tokens, const Layout& layout)
   {
      for (const uint32_t reg : {layout.current_position_register, layout.previous_position_register})
         tokens->insert(tokens->end(), {ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_DCL_INPUT_PS) | ENCODE_D3D10_SB_INPUT_INTERPOLATION_MODE(D3D10_SB_INTERPOLATION_LINEAR) | ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(3), Destination(D3D10_SB_OPERAND_TYPE_INPUT, MASK_XYW), reg});
   }

   // In UV space, into "target_slot".xy: (previous.xy / previous.w - current.xy / current.w) * (0.5, -0.5), through two temps
   inline void AppendMotionVector(std::vector<uint32_t>* tokens, const Layout& layout, uint32_t current, uint32_t previous)
   {
      constexpr uint32_t div = ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_DIV) | ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(7);
      tokens->insert(tokens->end(), {
                                       div,
                                       Destination(D3D10_SB_OPERAND_TYPE_TEMP, MASK_XY),
                                       current,
                                       Source(D3D10_SB_OPERAND_TYPE_INPUT, 0, 1, 0, 0),
                                       layout.current_position_register,
                                       Source(D3D10_SB_OPERAND_TYPE_INPUT, 3, 3, 3, 3),
                                       layout.current_position_register,
                                       div,
                                       Destination(D3D10_SB_OPERAND_TYPE_TEMP, MASK_XY),
                                       previous,
                                       Source(D3D10_SB_OPERAND_TYPE_INPUT, 0, 1, 0, 0),
                                       layout.previous_position_register,
                                       Source(D3D10_SB_OPERAND_TYPE_INPUT, 3, 3, 3, 3),
                                       layout.previous_position_register,
                                       ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_ADD) | ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(8),
                                       Destination(D3D10_SB_OPERAND_TYPE_TEMP, MASK_XY),
                                       current,
                                       Source(D3D10_SB_OPERAND_TYPE_TEMP, 0, 1, 0, 0),
                                       previous,
                                       Source(D3D10_SB_OPERAND_TYPE_TEMP, 0, 1, 0, 0) | ENCODE_D3D10_SB_OPERAND_EXTENDED(true),
                                       ENCODE_D3D10_SB_EXTENDED_OPERAND_MODIFIER(D3D10_SB_OPERAND_MODIFIER_NEG),
                                       current,
                                       ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_MUL) | ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(10),
                                       Destination(D3D10_SB_OPERAND_TYPE_OUTPUT, MASK_XY),
                                       layout.target_slot,
                                       Source(D3D10_SB_OPERAND_TYPE_TEMP, 0, 1, 0, 0),
                                       current,
                                       ENCODE_D3D10_SB_OPERAND_NUM_COMPONENTS(D3D10_SB_OPERAND_4_COMPONENT) | ENCODE_D3D10_SB_OPERAND_TYPE(D3D10_SB_OPERAND_TYPE_IMMEDIATE32),
                                       std::bit_cast<uint32_t>(0.5f),
                                       std::bit_cast<uint32_t>(-0.5f),
                                       0,
                                       0,
                                    });
   }

   // Signature masks are plain component bits (x = 1), unlike the operand token masks
   inline void AddMotionVectorInputSignature(PixelShader* shader, const Layout& layout)
   {
      shader->inputs.push_back({.name = SEMANTIC_NAME, .semantic_index = 0, .system_value = 0, .component_type = 3, .reg = layout.current_position_register, .mask = 0xF, .rw_mask = 0xB});
      shader->inputs.push_back({.name = SEMANTIC_NAME, .semantic_index = 1, .system_value = 0, .component_type = 3, .reg = layout.previous_position_register, .mask = 0xF, .rw_mask = 0xB});
      shader->input_signature->data = WriteSignature(shader->inputs);
   }

   // The pixel shader with the motion vector target, or empty if unpatchable
   inline std::vector<uint8_t> PatchPixelShader(const uint8_t* code, size_t size, const Layout& layout, std::string* error)
   {
      PixelShader shader;
      if (!ReadPixelShader(code, size, layout, &shader, error, /* targets_only */ false))
         return std::vector<uint8_t>();
      const auto& tokens = shader.tokens;
      const auto& instructions = shader.instructions;
      const size_t first_body = shader.first_body;

      const size_t last_input = FindMotionVectorInputsPosition(instructions, first_body);
      if (last_input == first_body)
         return (*error = "no outputs", std::vector<uint8_t>());
      // After the last color target (a depth output, oDepth, stays after it)
      size_t last_output = first_body;
      for (size_t i = 0; i < first_body; i++)
      {
         if (instructions[i].opcode == D3D10_SB_OPCODE_DCL_OUTPUT && DECODE_D3D10_SB_OPERAND_TYPE(tokens[instructions[i].begin + 1]) == D3D10_SB_OPERAND_TYPE_OUTPUT)
         {
            last_output = i;
         }
      }
      uint32_t temp;
      std::vector<uint32_t> declarations = CopyDeclarations(tokens, instructions, first_body, 2, &temp, [&](size_t i)
         {
            std::vector<uint32_t> added;
            if (i == last_input)
            {
               AppendMotionVectorInputDeclarations(&added, layout);
            }
            if (i == last_output)
            {
               added.insert(added.end(), {ENCODE_D3D10_SB_OPCODE_TYPE(D3D10_SB_OPCODE_DCL_OUTPUT) | ENCODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(3), Destination(D3D10_SB_OPERAND_TYPE_OUTPUT, MASK_XY), layout.target_slot});
            }
            return added; });

      // Before the final ret
      const size_t last = instructions.back().begin;
      declarations.insert(declarations.end(), tokens.begin() + instructions[first_body].begin, tokens.begin() + last);
      AppendMotionVector(&declarations, layout, temp, temp + 1);
      declarations.insert(declarations.end(), tokens.begin() + last, tokens.end());
      WriteProgram(&declarations, shader.program);

      AddMotionVectorInputSignature(&shader, layout);
      SignatureElement output = shader.target;
      output.semantic_index = layout.target_slot;
      output.reg = layout.target_slot;
      output.component_type = D3D_REGISTER_COMPONENT_FLOAT32; // Whatever the game's target holds
      output.mask = 0x3;
      output.rw_mask = 0;
      shader.outputs.insert(std::ranges::find_if(shader.outputs.rbegin(), shader.outputs.rend(), IsTarget).base(), output);
      shader.output_signature->data = WriteSignature(shader.outputs);
      return WriteChunks(shader.chunks);
   }
} // namespace MotionVectorPatch
