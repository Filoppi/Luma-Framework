// CPU-only unit fixture, never linked into the addon. No Windows/GPU/SDK DLLs.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <unordered_set>
#include <vector>
#include <algorithm>

static unsigned checks;
static void Check(bool ok, const char* name)
{
   ++checks;
   if (!ok)
   {
      std::printf("FAIL %s\n", name);
      std::exit(1);
   }
}

struct ID3D11Device
{
   int refs = 0;
   void AddRef()
   {
      ++refs;
   }
   void Release()
   {
      Check(refs > 0, "device reference balance");
      --refs;
   }
};
struct ID3D11DeviceContext
{
   int refs = 0;
   ID3D11Device* device;
   explicit ID3D11DeviceContext(ID3D11Device* value) : device(value)
   {
      device->AddRef();
   }
   void AddRef()
   {
      ++refs;
   }
   void Release()
   {
      Check(refs > 0, "context reference balance");
      if (--refs == 0) device->Release();
   }
};
namespace Microsoft::WRL
{
   template <class T>
   struct ComPtr
   {
      T* pointer = nullptr;
      ComPtr() = default;
      ComPtr(T* value) : pointer(value)
      {
         if (pointer) pointer->AddRef();
      }
      ComPtr(const ComPtr& other) : ComPtr(other.pointer)
      {
      }
      ~ComPtr()
      {
         Reset();
      }
      void Reset()
      {
         if (pointer)
         {
            auto* value = pointer;
            pointer = nullptr;
            value->Release();
         }
      }
      ComPtr& operator=(T* value)
      {
         if (value) value->AddRef();
         Reset();
         pointer = value;
         return *this;
      }
      T* Get() const
      {
         return pointer;
      }
   };
} // namespace Microsoft::WRL
struct NVSDK_NGX_Handle
{
   int id;
};
struct NVSDK_NGX_Parameter
{
   int id;
};
using NVSDK_NGX_Result = int;
#define NVSDK_NGX_SUCCEED(value) ((value) == 1)
namespace SR
{
   struct InstanceData
   {
      bool is_supported = false;
      virtual ~InstanceData() = default;
   };
} // namespace SR
static std::vector<int> released, destroyed;
static int shutdowns;
static bool fail_cleanup;
static ID3D11Device* current_device;
static ID3D11DeviceContext* current_context;
static NVSDK_NGX_Result NVSDK_NGX_D3D11_ReleaseFeature(NVSDK_NGX_Handle* value)
{
   Check(current_device->refs > 0 && current_context->refs > 0, "feature release keeps device/context alive");
   Check(std::find(released.begin(), released.end(), value->id) == released.end(), "feature released once");
   released.push_back(value->id);
   return fail_cleanup ? -1 : 1;
}
static NVSDK_NGX_Result NVSDK_NGX_D3D11_DestroyParameters(NVSDK_NGX_Parameter* value)
{
   Check(current_device->refs > 0 && current_context->refs > 0, "parameter destroy keeps device/context alive");
   Check(std::find(destroyed.begin(), destroyed.end(), value->id) == destroyed.end(), "map destroyed once");
   destroyed.push_back(value->id);
   return fail_cleanup ? -1 : 1;
}
[[maybe_unused]] static NVSDK_NGX_Result NVSDK_NGX_D3D11_Shutdown1(ID3D11Device* device)
{
   Check(device == current_device && device->refs > 0, "borrowed device alive through debug shutdown");
   ++shutdowns;
   return 1;
}
namespace NGX
{
   struct DLSS
   {
      void Deinit(SR::InstanceData*&, ID3D11Device* = nullptr);
   };
} // namespace NGX
#include "production-cleanup.inc"

static NGX::DLSSInstanceData* Make(ID3D11Device& device, ID3D11DeviceContext& context,
   NVSDK_NGX_Handle* handle, NVSDK_NGX_Parameter* runtime, NVSDK_NGX_Parameter* caps)
{
   auto* data = new NGX::DLSSInstanceData;
   data->device = &device;
   data->instance.command_list = &context;
   data->unique_handles.insert(handle);
   data->unique_handles.insert(handle);
   data->unique_parameters.insert(runtime);
   data->capabilities_params = caps;
   return data;
}

int main()
{
   NGX::DLSS dlss;
   SR::InstanceData* data = nullptr;
   dlss.Deinit(data);
   Check(released.empty() && destroyed.empty() && shutdowns == 0, "failed init/null handle is a no-op");
   ID3D11Device device;
   ID3D11DeviceContext context(&device);
   current_device = &device;
   current_context = &context;
   NVSDK_NGX_Handle handle{1};
   NVSDK_NGX_Parameter runtime{2}, caps{3};
   data = Make(device, context, &handle, &runtime, &caps);
   dlss.Deinit(data);
   Check(data == nullptr && released.size() == 1 && destroyed.size() == 2, "own handles/maps all released");
   Check(device.refs == 0 && context.refs == 0, "borrowed references fully released after cleanup");
   dlss.Deinit(data);
   Check(released.size() == 1 && destroyed.size() == 2, "repeated deinit is a no-op");
#ifdef NDEBUG
   Check(shutdowns == 0, "Publishing does not activate device-wide shutdown");
   ID3D11Device shared;
   ID3D11DeviceContext first(&shared), second(&shared);
   NVSDK_NGX_Handle first_handle{4}, second_handle{7};
   NVSDK_NGX_Parameter first_runtime{5}, first_caps{6}, second_runtime{8}, second_caps{9};
   auto* first_data = Make(shared, first, &first_handle, &first_runtime, &first_caps);
   auto* second_data = Make(shared, second, &second_handle, &second_runtime, &second_caps);
   data = first_data;
   current_device = &shared;
   current_context = &first;
   dlss.Deinit(data);
   Check(shared.refs > 0 && second.refs > 0 && shutdowns == 0, "same-device second consumer stays alive");
   Check(std::find(released.begin(), released.end(), 7) == released.end(), "other consumer feature untouched");
   Check(std::find(destroyed.begin(), destroyed.end(), 8) == destroyed.end(), "other consumer parameters untouched");
   data = second_data;
   current_context = &second;
   fail_cleanup = true; // Release assertions disappearing must not remove calls.
   dlss.Deinit(data, &shared);
   Check(data == nullptr && shared.refs == 0, "cleanup errors still release local references");
   Check(released.size() == 3 && destroyed.size() == 6 && shutdowns == 0, "all owned cleanup calls execute under NDEBUG");
#else
   Check(shutdowns == 1, "existing debug shutdown retained");
#endif
   std::printf("PASS cleanup_checks=%u feature_calls=%zu parameter_calls=%zu shutdown_calls=%d GPU_calls=0\n",
      checks, released.size(), destroyed.size(), shutdowns);
}
