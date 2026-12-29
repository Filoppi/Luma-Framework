#pragma once

// Per-game sampler mip-LOD-bias upgrade for Digimon Story Time Stranger.
// Included by main.cpp after "../../Core/core.hpp" (single translation unit).
// DllMain must keep core's sampler upgrade off (enable_samplers_upgrade = false);
// this header owns sampler tracking, lazy creation and descriptor rewriting.

#include <algorithm>
#include <cfloat>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#if ENABLE_SR
// SR on: keyed by bias offset (0.0 for DLAA 1.0x). SR off: FLT_MAX sentinel, so game-native bias is kept.
static float GetDigimonSamplerCacheKey(const DeviceData& device_data)
{
   if (device_data.sr_type != SR::Type::None)
      return std::clamp(device_data.texture_mip_lod_bias_offset, D3D11_MIP_LOD_BIAS_MIN, D3D11_MIP_LOD_BIAS_MAX);
   return FLT_MAX;
}
#else
static float GetDigimonSamplerCacheKey(const DeviceData& device_data) { (void)device_data; return FLT_MAX; }
#endif

static std::shared_mutex s_digimon_samplers_mutex;
static std::unordered_map<uint64_t, std::unordered_map<uint64_t, std::unordered_map<float, com_ptr<ID3D11SamplerState>>>> s_digimon_custom_samplers;
static thread_local bool s_creating_custom_sampler = false;
static thread_local bool s_pushing_custom_samplers = false;

static bool DigimonSamplerDescEquals(const D3D11_SAMPLER_DESC& a, const D3D11_SAMPLER_DESC& b)
{
   return a.Filter == b.Filter && a.AddressU == b.AddressU && a.AddressV == b.AddressV &&
      a.AddressW == b.AddressW && a.MipLODBias == b.MipLODBias && a.MaxAnisotropy == b.MaxAnisotropy &&
      a.ComparisonFunc == b.ComparisonFunc && std::memcmp(a.BorderColor, b.BorderColor, sizeof(a.BorderColor)) == 0 &&
      a.MinLOD == b.MinLOD && a.MaxLOD == b.MaxLOD;
}

static com_ptr<ID3D11SamplerState> CreateDigimonCustomSampler(const DeviceData& device_data, ID3D11Device* native_device, const D3D11_SAMPLER_DESC& original_desc)
{
   if (native_device == nullptr)
      return {};
   D3D11_SAMPLER_DESC desc = original_desc;
   const bool upgrade_linear = desc.Filter == D3D11_FILTER_MIN_MAG_MIP_LINEAR &&
      (((desc.AddressU == D3D11_TEXTURE_ADDRESS_WRAP || desc.AddressU == D3D11_TEXTURE_ADDRESS_MIRROR) &&
        (desc.AddressV == D3D11_TEXTURE_ADDRESS_WRAP || desc.AddressV == D3D11_TEXTURE_ADDRESS_MIRROR)) ||
       original_desc.MipLODBias < -0.5f);
   if (desc.Filter != D3D11_FILTER_ANISOTROPIC && desc.Filter != D3D11_FILTER_COMPARISON_ANISOTROPIC && !upgrade_linear)
      return {};
   if (desc.Filter == D3D11_FILTER_MIN_MAG_MIP_LINEAR)
      desc.Filter = D3D11_FILTER_ANISOTROPIC;
   desc.MaxAnisotropy = D3D11_REQ_MAXANISOTROPY;

   bool sr_active = false;
#if ENABLE_SR
   sr_active = device_data.sr_type != SR::Type::None;
#endif
   if (sr_active)
   {
      desc.MipLODBias = std::clamp(device_data.texture_mip_lod_bias_offset, D3D11_MIP_LOD_BIAS_MIN, D3D11_MIP_LOD_BIAS_MAX);
      const float bias_delta = desc.MipLODBias - original_desc.MipLODBias;
      // Matches core.hpp CreateCustomSampler: only negative bias lowers MinLOD, floored at 0.
      desc.MinLOD = (std::max)(desc.MinLOD + (std::min)(bias_delta, 0.0f), 0.0f);
   }
   else
   {
      desc.MipLODBias = original_desc.MipLODBias;
      desc.MinLOD = original_desc.MinLOD;
   }
   if (DigimonSamplerDescEquals(desc, original_desc))
      return {};

   com_ptr<ID3D11SamplerState> custom_sampler;
   const bool previous = s_creating_custom_sampler;
   s_creating_custom_sampler = true;
   native_device->CreateSamplerState(&desc, &custom_sampler);
   s_creating_custom_sampler = previous;
   return custom_sampler;
}

static void OnDigimonInitSampler(reshade::api::device* device, const reshade::api::sampler_desc&, reshade::api::sampler sampler)
{
   if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11 || sampler.handle == 0 || s_creating_custom_sampler)
      return;
   DeviceData* device_data = device->get_private_data<DeviceData>();
   if (device_data == nullptr)
      return;

   const uint64_t device_key = device->get_native();
   const float cache_key = GetDigimonSamplerCacheKey(*device_data);
   {
      std::shared_lock lock(s_digimon_samplers_mutex);
      auto dev_it = s_digimon_custom_samplers.find(device_key);
      if (dev_it != s_digimon_custom_samplers.end())
      {
         auto mid_it = dev_it->second.find(sampler.handle);
         if (mid_it != dev_it->second.end() && mid_it->second.find(cache_key) != mid_it->second.end())
            return;
      }
   }

   D3D11_SAMPLER_DESC native_desc = {};
   reinterpret_cast<ID3D11SamplerState*>(sampler.handle)->GetDesc(&native_desc);
   com_ptr<ID3D11SamplerState> custom_sampler = CreateDigimonCustomSampler(
      *device_data, reinterpret_cast<ID3D11Device*>(device->get_native()), native_desc);
   {
      std::unique_lock lock(s_digimon_samplers_mutex);
      auto& samplers = s_digimon_custom_samplers[device_key][sampler.handle];
      if (samplers.find(cache_key) == samplers.end())
         samplers.emplace(cache_key, std::move(custom_sampler));
   } // custom_sampler (when not moved) is released outside the lock
}

static void OnDigimonDestroySampler(reshade::api::device* device, reshade::api::sampler sampler)
{
   if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11 || sampler.handle == 0)
      return;
   DeviceData* device_data = device->get_private_data<DeviceData>();
   if (device_data == nullptr || device_data->destroyed)
      return;
   std::vector<com_ptr<ID3D11SamplerState>> to_release;
   {
      std::unique_lock lock(s_digimon_samplers_mutex);
      auto dev_it = s_digimon_custom_samplers.find(device->get_native());
      if (dev_it != s_digimon_custom_samplers.end())
      {
         auto mid_it = dev_it->second.find(sampler.handle);
         if (mid_it != dev_it->second.end())
         {
            to_release.reserve(mid_it->second.size());
            for (auto& entry : mid_it->second)
               to_release.push_back(std::move(entry.second));
            dev_it->second.erase(mid_it);
            if (dev_it->second.empty())
               s_digimon_custom_samplers.erase(dev_it);
         }
      }
   } // release outside the lock: destroy callbacks may re-enter
}

static void OnDigimonPushDescriptorsSamplers(reshade::api::command_list* cmd_list, reshade::api::shader_stage stages, reshade::api::pipeline_layout layout, uint32_t layout_param, const reshade::api::descriptor_table_update& update)
{
   if (cmd_list == nullptr || s_pushing_custom_samplers)
      return;
   if (update.type != reshade::api::descriptor_type::sampler || update.count == 0 || update.descriptors == nullptr)
      return;
   // Pure compute passes (FSR 3.1 / DLSS internal samplers) never benefit from 16x AF or mip LOD bias.
   if ((stages & reshade::api::shader_stage::compute) != 0 &&
       (stages & reshade::api::shader_stage::pixel) == 0 &&
       (stages & reshade::api::shader_stage::vertex) == 0)
      return;
   reshade::api::device* device = cmd_list->get_device();
   if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11)
      return;
   DeviceData* device_data = device->get_private_data<DeviceData>();
   if (device_data == nullptr)
      return;

   const reshade::api::sampler* src = static_cast<const reshade::api::sampler*>(update.descriptors);
   reshade::api::sampler stack_samplers[16];
   std::vector<reshade::api::sampler> heap_samplers;
   reshade::api::sampler* out = stack_samplers;
   if (update.count > 16)
   {
      heap_samplers.resize(update.count);
      out = heap_samplers.data();
   }
   for (uint32_t i = 0; i < update.count; ++i)
      out[i] = src[i];

   const uint64_t device_key = device->get_native();
   const float cache_key = GetDigimonSamplerCacheKey(*device_data);
   bool any_modified = false;
   std::vector<uint32_t> missing;
   {
      std::shared_lock lock(s_digimon_samplers_mutex);
      const auto dev_it = s_digimon_custom_samplers.find(device_key);
      for (uint32_t i = 0; i < update.count; ++i)
      {
         if (src[i].handle == 0)
            continue;
         if (dev_it != s_digimon_custom_samplers.end())
         {
            const auto mid_it = dev_it->second.find(src[i].handle);
            // Only upgrade handles registered by OnDigimonInitSampler as game samplers.
            // Unknown handles (FSR 3.1 / DLSS / Luma internal samplers) must stay untouched.
            if (mid_it != dev_it->second.end())
            {
               const auto inner_it = mid_it->second.find(cache_key);
               if (inner_it != mid_it->second.end())
               {
                  if (inner_it->second.get() != nullptr)
                  {
                     out[i].handle = reinterpret_cast<uint64_t>(inner_it->second.get());
                     any_modified = true;
                  }
                  continue;
               }
               missing.push_back(i);
            }
         }
      }
   }

   if (!missing.empty())
   {
      struct CreatedSampler { uint64_t original_handle; float cache_key; com_ptr<ID3D11SamplerState> sampler; };
      std::vector<CreatedSampler> created;
      created.reserve(missing.size());
      ID3D11Device* native_device = reinterpret_cast<ID3D11Device*>(device->get_native());
      for (uint32_t index : missing)
      {
         D3D11_SAMPLER_DESC native_desc = {};
         reinterpret_cast<ID3D11SamplerState*>(src[index].handle)->GetDesc(&native_desc);
         com_ptr<ID3D11SamplerState> custom = CreateDigimonCustomSampler(*device_data, native_device, native_desc);
         created.push_back({ src[index].handle, cache_key, std::move(custom) });
      }
      std::vector<uint64_t> resolved(created.size(), 0);
      {
         std::unique_lock lock(s_digimon_samplers_mutex);
         for (size_t c = 0; c < created.size(); ++c)
         {
            auto& samplers = s_digimon_custom_samplers[device_key][created[c].original_handle];
            auto it = samplers.find(created[c].cache_key);
            if (it == samplers.end())
               it = samplers.emplace(created[c].cache_key, std::move(created[c].sampler)).first;
            resolved[c] = reinterpret_cast<uint64_t>(it->second.get());
         }
      }
      created.clear(); // release duplicates outside the lock
      for (size_t c = 0; c < resolved.size(); ++c)
      {
         if (resolved[c] != 0)
         {
            out[missing[c]].handle = resolved[c];
            any_modified = true;
         }
      }
   }

   if (any_modified)
   {
      reshade::api::descriptor_table_update custom_update = update;
      custom_update.descriptors = out;
      const bool previous = s_pushing_custom_samplers;
      s_pushing_custom_samplers = true;
      cmd_list->push_descriptors(stages, layout, layout_param, custom_update);
      s_pushing_custom_samplers = previous;
   }
}

static void DestroyDigimonDeviceSamplers(reshade::api::device* device)
{
   if (device == nullptr)
      return;
   std::vector<com_ptr<ID3D11SamplerState>> to_release;
   {
      std::unique_lock lock(s_digimon_samplers_mutex);
      auto dev_it = s_digimon_custom_samplers.find(device->get_native());
      if (dev_it != s_digimon_custom_samplers.end())
      {
         for (auto& sampler_entry : dev_it->second)
            for (auto& custom_entry : sampler_entry.second)
               to_release.push_back(std::move(custom_entry.second));
         s_digimon_custom_samplers.erase(dev_it);
      }
   } // release outside the lock
}

static void RegisterSamplerUpgradeEvents()
{
   reshade::register_event<reshade::addon_event::init_sampler>(OnDigimonInitSampler);
   reshade::register_event<reshade::addon_event::destroy_sampler>(OnDigimonDestroySampler);
   reshade::register_event<reshade::addon_event::push_descriptors>(OnDigimonPushDescriptorsSamplers);
}

static void UnregisterSamplerUpgradeEvents()
{
   reshade::unregister_event<reshade::addon_event::init_sampler>(OnDigimonInitSampler);
   reshade::unregister_event<reshade::addon_event::destroy_sampler>(OnDigimonDestroySampler);
   reshade::unregister_event<reshade::addon_event::push_descriptors>(OnDigimonPushDescriptorsSamplers);
}
