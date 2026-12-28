#pragma once

// Texture filtering: the "16x Anisotropic Filtering" setting, and the render scale's texture mip bias, applied by the mod to the pixel shader samplers of the game's draws
// (Core's sampler upgrade is off, see "main.cpp"). Windows / D3D11 headers come from "core.hpp", which must be included first.
//
// An eligible sampler (original desc: filter ANISOTROPIC / MIN_MAG_MIP_LINEAR / MIN_MAG_LINEAR_MIP_POINT, AddressU and AddressV WRAP or MIRROR) is replaced, at the draw, by a variant made by the mod:
// filter ANISOTROPIC with MaxAnisotropy 16 when the setting is on, and MipLODBias = original + bias. CLAMP / BORDER samplers (screen and environment lookups) and comparison samplers are never touched.
// The variants stay bound after the draw (the next draw maps whatever is bound back to its original, so nothing compounds); they are cached by (original, AF, quantised bias).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "motion_vectors.h" // CreatingOwnObjects

namespace BatmanTexFilter
{
   // The "AnisotropicFiltering16x" setting (0 / 1, serialized as an integer)
   constexpr uint32_t default_anisotropic_16x = 1;
   inline uint32_t g_anisotropic_16x = default_anisotropic_16x;

   // The mip bias of the current render scale (set in "OnPresent()", 0 when the render scale is off), applied to the draws before the upscaler only.
   // Quantised in 1/64 steps.
   inline constexpr float kBiasStep = 1.f / 64.f;
   inline float g_mip_bias = 0.f;
   inline float QuantiseBias(float bias)
   {
      return std::round(bias / kBiasStep) * kBiasStep;
   }

   // Counters (frame / last frame, see "OnPresent()"): sampler binds that are mod variants, and draws that got a non zero bias
   inline uint32_t g_samplers_replaced_frame = 0, g_samplers_replaced = 0;
   inline uint32_t g_biased_draws_frame = 0, g_biased_draws = 0;

   struct Cache
   {
      struct Original
      {
         ComPtr<ID3D11SamplerState> sampler; // Keeps the original alive: its address is never reused by another sampler
         D3D11_SAMPLER_DESC desc = {};
         bool eligible = false;
      };
      struct VariantKey
      {
         ID3D11SamplerState* original;
         int32_t bias_steps; // In 1/64
         bool anisotropic;
         bool operator==(const VariantKey& other) const
         {
            return original == other.original && bias_steps == other.bias_steps && anisotropic == other.anisotropic;
         }
      };
      struct VariantKeyHash
      {
         size_t operator()(const VariantKey& key) const
         {
            return std::hash<const void*>()(key.original) ^ (size_t(uint32_t(key.bias_steps)) * 0x9E3779B97F4A7C15ull) ^ (key.anisotropic ? 0x5555ull : 0ull);
         }
      };
      // Guards the maps only, never held across a D3D call that creates objects
      std::mutex mutex;
      std::unordered_map<ID3D11SamplerState*, Original> originals;
      std::unordered_map<VariantKey, ComPtr<ID3D11SamplerState>, VariantKeyHash> variants;
      std::unordered_map<ID3D11SamplerState*, ID3D11SamplerState*> variant_to_original;
   };

   inline bool IsEligible(const D3D11_SAMPLER_DESC& desc)
   {
      const bool filter_ok = desc.Filter == D3D11_FILTER_ANISOTROPIC || desc.Filter == D3D11_FILTER_MIN_MAG_MIP_LINEAR || desc.Filter == D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
      const auto repeats = [](D3D11_TEXTURE_ADDRESS_MODE mode)
      { return mode == D3D11_TEXTURE_ADDRESS_WRAP || mode == D3D11_TEXTURE_ADDRESS_MIRROR; };
      return filter_ok && repeats(desc.AddressU) && repeats(desc.AddressV);
   }

   // Rebinds the pixel shader samplers of the draw about to run. "bias" is the pre-upscaler bias (0 after the upscaler, or with the render scale off).
   inline void Apply(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, Cache& cache, float bias)
   {
      const bool anisotropic = g_anisotropic_16x != 0;
      const int32_t bias_steps = int32_t(std::lround(bias / kBiasStep));

      ID3D11SamplerState* bound[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT] = {};
      native_device_context->PSGetSamplers(0, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, bound); // AddRef'd

      ID3D11SamplerState* targets[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT] = {};
      UINT first_changed = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, last_changed = 0;
      uint32_t replaced = 0;
      bool biased = false;
      for (UINT i = 0; i < D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT; i++)
      {
         targets[i] = bound[i];
         if (!bound[i])
            continue;

         ID3D11SamplerState* original = bound[i];
         Cache::Original* entry = nullptr;
         ID3D11SamplerState* variant = nullptr;
         bool need_create = false;
         D3D11_SAMPLER_DESC variant_desc = {};
         {
            const std::lock_guard lock(cache.mutex);
            if (const auto it = cache.variant_to_original.find(bound[i]); it != cache.variant_to_original.end())
               original = it->second;
            auto original_it = cache.originals.find(original);
            if (original_it == cache.originals.end())
            {
               Cache::Original new_entry;
               new_entry.sampler = original; // AddRef
               original->GetDesc(&new_entry.desc);
               new_entry.eligible = IsEligible(new_entry.desc);
               original_it = cache.originals.emplace(original, std::move(new_entry)).first;
            }
            entry = &original_it->second;
            if (!entry->eligible || (!anisotropic && bias_steps == 0))
            {
               variant = original;
            }
            else
            {
               const auto variant_it = cache.variants.find({original, bias_steps, anisotropic});
               if (variant_it != cache.variants.end())
               {
                  variant = variant_it->second.get();
               }
               else
               {
                  need_create = true;
                  variant_desc = entry->desc;
                  if (anisotropic)
                  {
                     variant_desc.Filter = D3D11_FILTER_ANISOTROPIC;
                     variant_desc.MaxAnisotropy = 16;
                  }
                  variant_desc.MipLODBias = std::clamp(variant_desc.MipLODBias + float(bias_steps) * kBiasStep, float(D3D11_MIP_LOD_BIAS_MIN), float(D3D11_MIP_LOD_BIAS_MAX));
               }
            }
         }
         if (need_create)
         {
            // Created outside of the lock (it raises ReShade events), and not captured by the handlers
            ComPtr<ID3D11SamplerState> created;
            {
               const BatmanMotionVectors::CreatingOwnObjects creating_own_objects;
               if (FAILED(native_device->CreateSamplerState(&variant_desc, created.put())))
                  created.reset();
            }
            const std::lock_guard lock(cache.mutex);
            if (created)
            {
               const auto inserted = cache.variants.emplace(Cache::VariantKey{original, bias_steps, anisotropic}, created);
               variant = inserted.first->second.get();
               if (inserted.second)
                  cache.variant_to_original[variant] = original;
            }
            else
            {
               variant = original; // Failed: the game's own sampler
            }
         }
         if (variant != original)
         {
            replaced++;
            if (bias_steps != 0)
               biased = true;
         }
         if (variant != bound[i])
         {
            targets[i] = variant;
            first_changed = (std::min)(first_changed, i);
            last_changed = i;
         }
      }
      if (first_changed <= last_changed)
         native_device_context->PSSetSamplers(first_changed, last_changed - first_changed + 1, &targets[first_changed]);
      g_samplers_replaced_frame += replaced;
      if (biased)
         g_biased_draws_frame++;
      for (ID3D11SamplerState* sampler : bound)
      {
         if (sampler)
            sampler->Release();
      }
   }
} // namespace BatmanTexFilter
