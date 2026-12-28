#pragma once

// Motion vectors, stage a: the vertex shader constants of every scene draw, captured per frame and matched to the same draw of the last frame.
// Nothing rendered changes: the constant buffers are only copied (the game's writes are redirected into our staging memory and copied on to the real buffer at its Unmap).
// Built in every build type: "main.cpp" registers its handlers in all builds (only the "mv.*" counters need DEVELOPMENT).

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ConstantCapture
{
   // The bloom prefilter pixel shader: the scene draws are the ones before it in the frame
   constexpr uint32_t kBloomPrefilterPixelShader = 0x82CC606A;
   // Constant buffers kept per draw (the vertex shader's slots 0..3)
   constexpr UINT kVertexSlots = 4;
   // A shadow not written for this many frames is dropped
   constexpr uint32_t kShadowPruneFrames = 300;

   // The "mv.*" counters (MCP): the last finished frame's values
   inline uint32_t g_cb_shadows_last_frame = 0;               // buffers with shadow data (sampled at present)
   inline uint32_t g_records_last_frame = 0;                  // scene draws recorded
   inline uint32_t g_prev_found_last_frame = 0;               // draws with a record at the same occurrence index last frame
   inline uint32_t g_no_shadow_last_frame[kVertexSlots] = {}; // per slot: bound dynamic constant buffers without shadow data
   inline uint32_t g_cb_static_bound_last_frame = 0;          // bound non-dynamic constant buffers without shadow data
   inline uint32_t g_map_write_only_last_frame = 0;           // constant buffer maps with write_only (NO_OVERWRITE)
   inline uint32_t g_map_discard_last_frame = 0;              // constant buffer maps with write_discard

   // This frame's accumulators
   inline uint32_t g_records_frame = 0;
   inline uint32_t g_prev_found_frame = 0;
   inline uint32_t g_no_shadow_frame[kVertexSlots] = {};
   inline uint32_t g_cb_static_bound_frame = 0;
   inline uint32_t g_map_write_only_frame = 0;
   inline uint32_t g_map_discard_frame = 0;
   // Set by the bloom prefilter draw: the draws after it are not scene draws
   inline bool g_bloom_prefilter_seen = false;
   inline std::atomic<uint32_t> g_frame = 0;

   // A constant buffer's CPU copy. "bytes" is its last known contents (ByteWidth long); "staging" is the memory the game writes
   // while it is mapped (a pointer into it is handed to the game, the real mapped pointer is never read).
   struct Shadow
   {
      std::vector<uint8_t> bytes;
      std::vector<uint8_t> staging;
      void* mapped = nullptr;     // the real mapped pointer while the game has the buffer mapped
      uint64_t mapped_offset = 0; // the mapped range: "staging" is its copy, at "bytes[mapped_offset...]"
      size_t mapped_length = 0;
      bool valid = false; // "bytes" hold an upload (or a complete map cycle) since the entry was created
      uint32_t last_written = 0;
      uint32_t last_used = 0; // last frame a recorded draw bound it
   };
   inline std::mutex g_shadows_mutex;
   inline std::unordered_map<uint64_t, Shadow> g_shadows; // by raw ID3D11Buffer*

   // One bound vertex shader constant buffer slot of a draw. The rows are a range of the arena of the frame the record belongs to
   // ("g_rows" for this frame's records, "g_previous_rows" for last frame's), empty without shadow data
   struct Slot
   {
      uint64_t buffer = 0; // raw ID3D11Buffer*, 0 if the slot is empty
      uint32_t first_constant = 0;
      uint32_t num_constants = 0;
      uint32_t rows_offset = 0; // the copy of the bound range, in the arena
      uint32_t rows_size = 0;   // its size in bytes (0 if none)
   };
   struct Record
   {
      std::array<Slot, kVertexSlots> slots;
      uint64_t vertex_buffer = 0; // raw ID3D11Buffer* of the draw (the key is a hash of it)
      uint64_t index_buffer = 0;  // raw ID3D11Buffer*, 0 if none
   };
   inline std::mutex g_records_mutex;
   inline std::unordered_map<uint64_t, std::vector<Record>> g_records;          // this frame, by key, in order of appearance
   inline std::unordered_map<uint64_t, std::vector<Record>> g_previous_records; // last frame
   // The byte arenas of the records' rows: this frame's and last frame's. The current one is cleared (capacity kept) once per frame, in "OnPresent()"
   inline std::vector<uint8_t> g_rows;
   inline std::vector<uint8_t> g_previous_rows;

   // Destroyed resources, queued by "OnDestroyResource()". Each list is drained by the first lock of its container after the queueing:
   // DrainDestroyedShadows() under g_shadows_mutex, DrainDestroyedRecords() under g_records_mutex.
   inline std::mutex g_destroyed_mutex;
   inline std::vector<uint64_t> g_destroyed_shadows;
   inline std::vector<uint64_t> g_destroyed_records;
   inline std::atomic<bool> g_destroyed_shadows_pending = false;
   inline std::atomic<bool> g_destroyed_records_pending = false;

   // The "destroy_resource" event: a destroyed buffer's address can come back for another buffer. Takes only g_destroyed_mutex and makes no
   // D3D call, so it is safe on any thread, including one that holds g_shadows_mutex or g_records_mutex.
   inline void OnDestroyResource(reshade::api::device* device, reshade::api::resource resource)
   {
      if (!device || device->get_api() != reshade::api::device_api::d3d11 || resource.handle == 0)
         return;
      {
         const std::lock_guard lock(g_destroyed_mutex);
         g_destroyed_shadows.push_back(resource.handle);
         g_destroyed_records.push_back(resource.handle);
      }
      g_destroyed_shadows_pending = true;
      g_destroyed_records_pending = true;
   }

   // Releases all captured state when the D3D11 device is destroyed.
   inline void OnDestroyDevice()
   {
      {
         const std::lock_guard lock(g_shadows_mutex);
         g_shadows.clear();
         g_map_write_only_frame = 0;
         g_map_discard_frame = 0;
      }
      {
         const std::lock_guard lock(g_records_mutex);
         g_records.clear();
         g_previous_records.clear();
         g_rows.clear();
         g_previous_rows.clear();
         g_records_frame = 0;
         g_prev_found_frame = 0;
         g_cb_static_bound_frame = 0;
         for (UINT i = 0; i < kVertexSlots; i++)
            g_no_shadow_frame[i] = 0;
      }
      {
         const std::lock_guard lock(g_destroyed_mutex);
         g_destroyed_shadows.clear();
         g_destroyed_records.clear();
      }
      g_destroyed_shadows_pending = false;
      g_destroyed_records_pending = false;
      g_bloom_prefilter_seen = false;
   }

   // Caller holds g_shadows_mutex. Drops the shadows of destroyed buffers (a mapped one is kept: the game still writes into its staging memory).
   inline void DrainDestroyedShadows()
   {
      if (!g_destroyed_shadows_pending.exchange(false))
         return;
      std::vector<uint64_t> destroyed;
      {
         const std::lock_guard lock(g_destroyed_mutex);
         destroyed.swap(g_destroyed_shadows);
      }
      for (const uint64_t handle : destroyed)
      {
         const auto it = g_shadows.find(handle);
         if (it != g_shadows.end() && !it->second.mapped)
            g_shadows.erase(it);
      }
   }

   // Caller holds g_records_mutex. Drops every key (this frame and last frame) with a record that uses a destroyed buffer as its vertex or
   // index buffer. The whole key goes, not single records: removing one would shift the occurrence indices that the previous frame is matched by.
   inline void DrainDestroyedRecords()
   {
      if (!g_destroyed_records_pending.exchange(false))
         return;
      std::vector<uint64_t> destroyed;
      {
         const std::lock_guard lock(g_destroyed_mutex);
         destroyed.swap(g_destroyed_records);
      }
      const std::unordered_set<uint64_t> gone(destroyed.begin(), destroyed.end());
      auto uses_gone = [&gone](const std::vector<Record>& records)
      {
         for (const Record& record : records)
         {
            if (gone.count(record.vertex_buffer) != 0 || gone.count(record.index_buffer) != 0)
               return true;
         }
         return false;
      };
      for (auto* container : {&g_records, &g_previous_records})
      {
         for (auto it = container->begin(); it != container->end();)
         {
            if (!uses_gone(it->second))
            {
               ++it;
               continue;
            }
            it = container->erase(it);
         }
      }
   }

   // The buffer behind a resource handle if it is a constant buffer (nullptr otherwise)
   inline ID3D11Buffer* AsConstantBuffer(uint64_t handle, uint32_t& byte_width)
   {
      if (handle == 0)
         return nullptr;
      ID3D11Resource* const resource = reinterpret_cast<ID3D11Resource*>(uintptr_t(handle));
      D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
      resource->GetType(&dimension);
      if (dimension != D3D11_RESOURCE_DIMENSION_BUFFER)
         return nullptr;
      ID3D11Buffer* const buffer = reinterpret_cast<ID3D11Buffer*>(resource);
      D3D11_BUFFER_DESC desc = {};
      buffer->GetDesc(&desc);
      if ((desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) == 0)
         return nullptr;
      byte_width = desc.ByteWidth;
      return buffer;
   }

   // The "map_buffer_region" event, before the game's Map returns: a write_discard or write_only (NO_OVERWRITE) map of a constant buffer is
   // redirected to a staging copy of the mapped range, seeded from the shadow (so the bytes the game leaves alone keep their value). The
   // real mapped pointer is only written at Unmap, never read. Discard maps are whole rewrites (offset 0); write_only maps can be ranges.
   // A write_only map on a buffer with no valid shadow is left unredirected so untouched bytes in the real buffer are never overwritten.
   inline void OnMapBufferRegion(reshade::api::device* device, reshade::api::resource resource, uint64_t offset, uint64_t size, reshade::api::map_access access, void** data)
   {
      if (!device || device->get_api() != reshade::api::device_api::d3d11 || !data || !*data)
         return;
      const bool discard = access == reshade::api::map_access::write_discard;
      const bool write_only = access == reshade::api::map_access::write_only;
      if (!discard && !write_only)
         return;
      if (discard && offset != 0)
         return;
      uint32_t byte_width = 0;
      if (!AsConstantBuffer(resource.handle, byte_width) || offset >= byte_width)
         return;
      const std::lock_guard lock(g_shadows_mutex);
      DrainDestroyedShadows();
      Shadow& shadow = g_shadows[resource.handle];
      if (shadow.bytes.size() != byte_width)
      {
         // A destroyed buffer's address can come back for another size: start over
         shadow.bytes.assign(byte_width, 0);
         shadow.valid = false;
      }
      if (shadow.mapped)
         return; // Not expected (a buffer can't be mapped twice): leave the game's pointer alone
      if (discard)
         g_map_discard_frame++;
      else
      {
         g_map_write_only_frame++;
         if (!shadow.valid)
            return; // Contents unknown: redirecting to zeroed staging would clobber untouched bytes at Unmap
      }
      // Discard maps are whole rewrites; write_only maps cover "size" bytes from "offset" (0 or the rest of the buffer if unknown)
      const uint64_t remaining = uint64_t(byte_width) - offset;
      const uint64_t length = discard || size == 0 ? (discard ? byte_width : remaining) : (std::min)(size, remaining);
      shadow.mapped_offset = offset;
      shadow.mapped_length = size_t(length);
      shadow.staging.assign(shadow.bytes.begin() + size_t(offset), shadow.bytes.begin() + size_t(offset + length));
      shadow.mapped = *data;
      *data = shadow.staging.data();
   }

   // The "unmap_buffer_region" event, before the game's Unmap: the staging copy goes to the real mapping and to the shadow.
   inline void OnUnmapBufferRegion(reshade::api::device* device, reshade::api::resource resource)
   {
      if (!device || device->get_api() != reshade::api::device_api::d3d11)
         return;
      const std::lock_guard lock(g_shadows_mutex);
      DrainDestroyedShadows();
      const auto it = g_shadows.find(resource.handle);
      if (it == g_shadows.end() || !it->second.mapped)
         return;
      Shadow& shadow = it->second;
      std::memcpy(std::exchange(shadow.mapped, nullptr), shadow.staging.data(), shadow.mapped_length);
      std::memcpy(shadow.bytes.data() + shadow.mapped_offset, shadow.staging.data(), shadow.mapped_length);
      if (shadow.mapped_offset == 0 && shadow.mapped_length == shadow.bytes.size())
         shadow.valid = true; // A whole rewrite: the shadow is the game's view of the buffer
      shadow.last_written = g_frame.load(std::memory_order_relaxed);
   }

   // The "update_buffer_region" event (before an UpdateSubresource runs): the shadow takes the written range.
   // A partial update of a buffer with no known contents leaves it invalid.
   inline bool OnUpdateBufferRegion(reshade::api::device* device, const void* data, reshade::api::resource resource, uint64_t offset, uint64_t size)
   {
      if (!device || device->get_api() != reshade::api::device_api::d3d11 || !data)
         return false;
      uint32_t byte_width = 0;
      if (!AsConstantBuffer(resource.handle, byte_width))
         return false;
      const std::lock_guard lock(g_shadows_mutex);
      DrainDestroyedShadows();
      Shadow& shadow = g_shadows[resource.handle];
      if (shadow.bytes.size() != byte_width)
      {
         shadow.bytes.assign(byte_width, 0);
         shadow.valid = false;
      }
      if (shadow.mapped || offset >= byte_width)
         return false;
      const uint64_t copy_size = (std::min)(size, uint64_t(byte_width) - offset);
      std::memcpy(shadow.bytes.data() + offset, data, size_t(copy_size));
      shadow.valid = shadow.valid || (offset == 0 && copy_size == byte_width);
      shadow.last_written = g_frame.load(std::memory_order_relaxed);
      return false; // Not canceled: the update still runs
   }

   inline uint64_t HashCombine(uint64_t seed, uint64_t value)
   {
      return seed ^ (value + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2));
   }

   // Called for every draw and dispatch ("OnDrawOrDispatch()"), before anything else there. Sets "g_bloom_prefilter_seen" when the bloom prefilter draws.
   inline void OnDrawOrDispatch(const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes)
   {
      if (original_shader_hashes.Contains(kBloomPrefilterPixelShader, reshade::api::shader_stage::pixel))
         g_bloom_prefilter_seen = true;
   }

   // The previous frame's rows of a draw (see "RecordDraw()"): per vertex slot, the range of "bytes" that holds them
   struct PreviousConstants
   {
      struct Slot
      {
         uint32_t offset = 0, size = 0; // in "bytes"
         bool has_previous = false;     // the draw's record of the last frame has rows for the slot
         bool same_as_current = false;  // and they are the same bytes as this draw's current rows of the slot
      };
      Slot slots[kVertexSlots];
      std::vector<uint8_t> bytes;
   };

   // Records a scene draw (its vertex shader hash, vertex and index buffers, and the vertex constant buffers bound at the call), and fills "out" with the
   // previous frame's rows of the same draw: the record at the same key (vertex shader, vertex and index buffers with their offsets) and occurrence index.
   // "out" is copied under g_records_mutex: nothing in it refers to the internal storage. Only the caller's thread records draws (see "motion_vectors.h").
   inline void RecordDraw(ID3D11DeviceContext1* context_1, uint32_t vertex_shader_hash, PreviousConstants& out)
   {
      // Bound state, queried (each returned reference is released below)
      ID3D11Buffer* cb_buffers[kVertexSlots] = {};
      UINT cb_first_constant[kVertexSlots] = {};
      UINT cb_num_constants[kVertexSlots] = {};
      context_1->VSGetConstantBuffers1(0, kVertexSlots, cb_buffers, cb_first_constant, cb_num_constants);
      ID3D11Buffer* vertex_buffer = nullptr;
      UINT vertex_stride = 0;
      UINT vertex_offset = 0;
      context_1->IAGetVertexBuffers(0, 1, &vertex_buffer, &vertex_stride, &vertex_offset);
      ID3D11Buffer* index_buffer = nullptr;
      DXGI_FORMAT index_format = DXGI_FORMAT_UNKNOWN;
      UINT index_offset = 0;
      context_1->IAGetIndexBuffer(&index_buffer, &index_format, &index_offset);

      // Draw args are not passed to this callback: the key is the shaders and the vertex and index buffers with their offsets, and
      // draws that share it are told apart by their order in the frame.
      uint64_t key = HashCombine(uint64_t(vertex_shader_hash), uint64_t(uintptr_t(vertex_buffer)));
      key = HashCombine(key, vertex_offset);
      key = HashCombine(key, uint64_t(uintptr_t(index_buffer)));
      key = HashCombine(key, index_offset);

      // Which constant buffer slots the vertex shader declares (Luma's reflection, read-only): only those count as "no shadow"
      // Only feeds the "mv.*" counters. Release builds don't keep Core's shader cache (all false there: the counters stay 0).
      bool declared[kVertexSlots] = {};
#if DEVELOPMENT
      {
         const std::shared_lock lock(s_mutex_shader_objects);
         const auto shader_it = shader_cache.find(vertex_shader_hash);
         if (shader_it != shader_cache.end() && shader_it->second)
         {
            for (UINT i = 0; i < kVertexSlots; i++)
               declared[i] = shader_it->second->cbs[i];
         }
      }
#endif

      // The rows of the bound ranges are copied to this thread's scratch first (the arenas are only written under g_records_mutex)
      thread_local std::vector<uint8_t> rows;
      rows.clear();
      Record record;
      record.vertex_buffer = uint64_t(uintptr_t(vertex_buffer));
      record.index_buffer = uint64_t(uintptr_t(index_buffer));
      size_t row_begin[kVertexSlots] = {}; // in "rows"
      size_t row_size[kVertexSlots] = {};
      bool slot_no_shadow[kVertexSlots] = {}; // dynamic constant buffers the shader declares, bound without shadow data
      uint32_t static_bound = 0;              // non-dynamic ones (DEFAULT/IMMUTABLE) bound without shadow data
      {
         const std::lock_guard lock(g_shadows_mutex);
         DrainDestroyedShadows();
         for (UINT i = 0; i < kVertexSlots; i++)
         {
            Slot& slot = record.slots[i];
            slot.buffer = uint64_t(uintptr_t(cb_buffers[i]));
            slot.first_constant = cb_first_constant[i];
            slot.num_constants = cb_num_constants[i];
            if (!cb_buffers[i])
               continue;
            const auto shadow_it = g_shadows.find(slot.buffer);
            if (shadow_it != g_shadows.end())
               shadow_it->second.last_used = g_frame.load(std::memory_order_relaxed);
            if (shadow_it == g_shadows.end() || !shadow_it->second.valid)
            {
               if (declared[i])
               {
                  D3D11_BUFFER_DESC desc = {};
                  cb_buffers[i]->GetDesc(&desc);
                  if (desc.Usage == D3D11_USAGE_DYNAMIC)
                     slot_no_shadow[i] = true;
                  else
                     static_bound++;
               }
               continue;
            }
            const std::vector<uint8_t>& bytes = shadow_it->second.bytes;
            const size_t begin = (std::min)(size_t(cb_first_constant[i]) * 16, bytes.size());
            const size_t end = (std::min)(begin + size_t(cb_num_constants[i]) * 16, bytes.size());
            row_begin[i] = rows.size();
            row_size[i] = end - begin;
            if (row_size[i] != 0)
               rows.insert(rows.end(), bytes.data() + begin, bytes.data() + end);
         }
      }

      for (UINT i = 0; i < kVertexSlots; i++)
      {
         if (cb_buffers[i])
            cb_buffers[i]->Release();
      }
      if (vertex_buffer)
         vertex_buffer->Release();
      if (index_buffer)
         index_buffer->Release();

      {
         const std::lock_guard lock(g_records_mutex);
         DrainDestroyedRecords();
         std::vector<Record>& same_key = g_records[key];
         const size_t occurrence = same_key.size();
         const auto previous_it = g_previous_records.find(key);
         const bool has_previous_record = previous_it != g_previous_records.end() && previous_it->second.size() > occurrence;
         if (has_previous_record)
            g_prev_found_frame++;

         // The previous frame's rows of this draw, copied out (and whether they are the current ones)
         out.bytes.clear();
         for (UINT i = 0; i < kVertexSlots; i++)
         {
            out.slots[i] = PreviousConstants::Slot{};
            if (!has_previous_record)
               continue;
            const Slot& previous_slot = previous_it->second[occurrence].slots[i];
            if (previous_slot.rows_size == 0)
               continue;
            const uint8_t* previous_rows = g_previous_rows.data() + previous_slot.rows_offset;
            PreviousConstants::Slot& out_slot = out.slots[i];
            out_slot.has_previous = true;
            out_slot.offset = uint32_t(out.bytes.size());
            out_slot.size = previous_slot.rows_size;
            out.bytes.insert(out.bytes.end(), previous_rows, previous_rows + previous_slot.rows_size);
            out_slot.same_as_current = row_size[i] == previous_slot.rows_size && std::memcmp(rows.data() + row_begin[i], previous_rows, row_size[i]) == 0;
         }

         // This draw's record: its rows go to this frame's arena
         for (UINT i = 0; i < kVertexSlots; i++)
         {
            Slot& slot = record.slots[i];
            slot.rows_offset = uint32_t(g_rows.size());
            slot.rows_size = uint32_t(row_size[i]);
            if (row_size[i] != 0)
               g_rows.insert(g_rows.end(), rows.data() + row_begin[i], rows.data() + row_begin[i] + row_size[i]);
         }
         same_key.push_back(std::move(record));
         g_records_frame++;
         for (UINT i = 0; i < kVertexSlots; i++)
         {
            if (slot_no_shadow[i])
               g_no_shadow_frame[i]++;
         }
         g_cb_static_bound_frame += static_bound;
      }
   }

   // The camera view projection of this frame: cb0 rows 0-3 of the scene draws as their vertex shader reads them (clip = x * row0 + y * row1 +
   // z * row2 + row3), "current" from this frame's records and "previous" from the same draw's record of the last frame. The draws don't say which
   // rows are their camera (group B draws use rows 12-15), so the 64 bytes most draws with a previous record have are taken (the camera is shared
   // by most of them). False if no draw has rows with a previous record.
   inline bool GetCameraViewProjections(float current[16], float previous[16])
   {
      constexpr size_t kBlockBytes = 64;
      using Block = std::array<uint8_t, kBlockBytes>;
      // Current block -> the number of draws with it, and the previous block of the first of them
      std::map<Block, std::pair<uint32_t, Block>> blocks;
      {
         const std::lock_guard lock(g_records_mutex);
         DrainDestroyedRecords();
         for (const auto& [key, records] : g_records)
         {
            const auto previous_it = g_previous_records.find(key);
            if (previous_it == g_previous_records.end())
               continue;
            for (size_t i = 0; i < records.size() && i < previous_it->second.size(); i++)
            {
               const Slot& slot = records[i].slots[0];
               const Slot& previous_slot = previous_it->second[i].slots[0];
               if (slot.rows_size < kBlockBytes || previous_slot.rows_size < kBlockBytes)
                  continue;
               Block block = {};
               std::memcpy(block.data(), g_rows.data() + slot.rows_offset, kBlockBytes);
               auto& entry = blocks[block];
               if (entry.first++ == 0)
                  std::memcpy(entry.second.data(), g_previous_rows.data() + previous_slot.rows_offset, kBlockBytes);
            }
         }
      }
      const Block* best_current = nullptr;
      const Block* best_previous = nullptr;
      uint32_t best_count = 0;
      for (const auto& [block, entry] : blocks)
      {
         if (entry.first > best_count)
         {
            best_count = entry.first;
            best_current = &block;
            best_previous = &entry.second;
         }
      }
      if (!best_current)
         return false;
      std::memcpy(current, best_current->data(), kBlockBytes);
      std::memcpy(previous, best_previous->data(), kBlockBytes);
      return true;
   }

   // Once per frame ("OnPresent()"): this frame's records become the previous ones, shadows not written for a while are dropped.
   inline void OnPresent()
   {
      const uint32_t frame = g_frame.load(std::memory_order_relaxed);
      {
         const std::lock_guard lock(g_shadows_mutex);
         DrainDestroyedShadows();
         uint32_t shadows_with_data = 0;
         for (auto it = g_shadows.begin(); it != g_shadows.end();)
         {
            if (it->second.valid)
               shadows_with_data++;
            const uint32_t last_active = (std::max)(it->second.last_written, it->second.last_used);
            if (!it->second.mapped && frame - last_active > kShadowPruneFrames)
               it = g_shadows.erase(it);
            else
               ++it;
         }
         g_cb_shadows_last_frame = shadows_with_data;
         g_map_write_only_last_frame = g_map_write_only_frame;
         g_map_write_only_frame = 0;
         g_map_discard_last_frame = g_map_discard_frame;
         g_map_discard_frame = 0;
      }
      {
         const std::lock_guard lock(g_records_mutex);
         DrainDestroyedRecords();
         // This frame's records and rows become the previous ones. The map and arena they replace are reused for the new frame.
         std::swap(g_previous_records, g_records);
         std::swap(g_previous_rows, g_rows);
         g_rows.clear();
         // Entries not used in the last frame are dropped; the others keep their vectors' capacity
         for (auto it = g_records.begin(); it != g_records.end();)
         {
            if (it->second.empty())
            {
               it = g_records.erase(it);
               continue;
            }
            it->second.clear();
            ++it;
         }
         g_cb_static_bound_last_frame = g_cb_static_bound_frame;
         g_cb_static_bound_frame = 0;
         for (UINT i = 0; i < kVertexSlots; i++)
         {
            g_no_shadow_last_frame[i] = g_no_shadow_frame[i];
            g_no_shadow_frame[i] = 0;
         }
         g_records_last_frame = g_records_frame;
         g_records_frame = 0;
         g_prev_found_last_frame = g_prev_found_frame;
         g_prev_found_frame = 0;
      }

      g_bloom_prefilter_seen = false;
      g_frame.fetch_add(1, std::memory_order_relaxed);
   }
} // namespace ConstantCapture
