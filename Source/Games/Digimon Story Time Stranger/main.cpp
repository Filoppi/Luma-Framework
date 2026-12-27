// Specify a define with the name of the game here (GAME_*).
// This is optional but can be used to hardcode custom (per game) behaviours in the core library,
// or other reasons. We can't automate it through the project define system (based on the project name) because
// we need these defines to be upper case and space free.
#define GAME_DIGIMON_STORY_TIME_STRANGER 1

//// Define all the global "core" defines before including its files: ////

// Enable support for Geometry Shaders (GS), rather rare.
#define GEOMETRY_SHADER_SUPPORT 0

// Enable to stop "You can now attach the debugger" popup.
#define DISABLE_AUTO_DEBUGGER 0

// DLSS/FSR are toggled via the "Luma Properties" page in the project properties (UseLumaNGX/UseLumaFSR).

// We take over the TAA pass by calling the original draw ourselves and then running DLSS
// on its output. That requires the framework to hand us the original draw lambda, which
// is only wired up when this is enabled (DEVELOPMENT enables it implicitly, so a release
// build silently gets a null callback and never runs DLSS at all).
#define ENABLE_POST_DRAW_DISPATCH_CALLBACK 1

// Instead of "manually" including the "core" library, we simply include its main code file (which is a header).
// The library in itself is standalone, as in, it compiles fine and could directly be used as a template addon etc if built as dll but,
// there's a major limitation in how libraries dependencies work by nature, and that is that you can only make
// one version of them for all other projects to use. For performance and tidiness reasons, we are interested in
// having global defines that can be turned on and off per game, as opposed to runtime (static) parameters.
// Hence why we specify the global defines before including the core Luma file (where near all of the generic Luma implementation is).
// If we wanted to use a library, we'd also need to add a core "main" definition in a cpp file, to link it properly.
// All externs that are currently defined in core would also need to be manually defined in each game's implementation (e.g. see "RESHADE_EXTERNS" above).
// The only disadvantage of not actually including the core as a library, is that we'll have to add the same include/library dependencies in our
// game project (e.g. add ReShade, DLSS, etc), and manually add all cpp files too.
//
// To compile in different modes (e.g. "DEVELOPMENT", "TEST" etc see "global_defines.h").
#include "..\..\Core\core.hpp"

// The in place camera patch is a delivery, not a probe, so the release build compiles it too
// (A8: mode 24 is the first path that both moves the picture and survives). Everything it
// costs at runtime is gated behind g_matjit_mode != 0, and DiagLogF is a stub without
// DEVELOPMENT, so the price of shipping it is a bigger binary and nothing else.
// Defined before every guard below, including the log helpers it comes with.
#define ENABLE_MATJIT_PATCH 1

// ---------------------------------------------------------------------------
// DIAG instrumentation: one append-only log we can read after each game launch.
// Compiled out of release builds (it costs GPU readbacks and file IO per frame).
// ---------------------------------------------------------------------------
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <intrin.h>
#include <mutex>
#include <set>

// 80: every switch and diagnostic file used to be opened through an absolute path into the
// developer's Binaries folder, which a published addon cannot reach. The folder is now resolved
// once at runtime from the module this addon was loaded from - ReShade loads Luma-_Template.addon
// from the game folder, so that is where a user drops tabgate.txt and friends. The process working
// directory is tried next, and the old developer path last so the research scripts that still
// write into Binaries keep working unchanged. A file that exists nowhere leaves the product
// default in place, which is the same behaviour a player's install has always had.
static char g_switch_dir_probe = 0;   // any address inside this module; never read

// RC-M2: conservative negative mip LOD bias for supersampled (render scale < 1) samplers.
// Restores texture crispness under DLSS while staying shallow enough to avoid distant moire.
static float ComputeConservativeSrMipLodBias(float render_scale)
{
   if (render_scale <= 0.05f || render_scale >= 0.99f)
      return 0.0f;
   return std::clamp(0.5f * std::log2f(render_scale), -0.5f, 0.0f);
}

static const char* SwitchDir(void)
{
   static char dir[MAX_PATH] = { 0 };
   static volatile LONG once = 0;
   if (InterlockedCompareExchange(&once, 1, 0) != 0)
      return dir;
   char path[MAX_PATH] = { 0 };
   HMODULE mod = nullptr;
   if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
         &g_switch_dir_probe, &mod) && mod != nullptr)
   {
      const DWORD n = GetModuleFileNameA(mod, path, MAX_PATH);
      if (n > 0 && n < MAX_PATH)
      {
         char* slash = strrchr(path, '\\');
         if (slash != nullptr && (slash - path) > 0)
         {
            *slash = '\0';
            strncpy_s(dir, path, _TRUNCATE);
         }
      }
   }
   if (dir[0] == '\0')
      GetCurrentDirectoryA(MAX_PATH, dir);
   return dir;
}

static const char* SwitchPath(int slot, const char* name)
{
   static char buf[3][MAX_PATH];
   char* out = buf[slot % 3];
   sprintf_s(out, MAX_PATH, "%s\\%s", SwitchDir(), name);
   return out;
}

// Switches are polled every frame, several of them per frame, so the three path buffers are used
// round robin: a caller's path stays valid until three more calls have happened.
static bool SwitchOpen(FILE** fp, const char* name, const char* mode)
{
   static volatile LONG slot = 0;
   const int s = (int)(InterlockedIncrement(&slot) % 3);
   if (fopen_s(fp, SwitchPath(s, name), mode) == 0 && *fp != nullptr)
      return true;
   *fp = nullptr;
   return false;
}


#if DEVELOPMENT
static void DiagLogF(const char* fmt, ...)
{
   static std::mutex s_mutex;
   std::lock_guard<std::mutex> lock(s_mutex);
   FILE* f = nullptr;
   if (SwitchOpen(&f, "dllmain_trace.txt", "a"))
   {
      va_list args;
      va_start(args, fmt);
      vfprintf(f, fmt, args);
      va_end(args);
      fputc('\n', f);
      fclose(f);
   }
}
#endif // DEVELOPMENT (the log itself never ships)

// The format name helper is harmless (pure, no IO) and the probe code that ships behind
// ENABLE_MATJIT_PATCH still references it, so it is compiled in both builds even though the
// release build never reaches it.
#if DEVELOPMENT || ENABLE_MATJIT_PATCH
static const char* DiagFmtName(DXGI_FORMAT fmt)
{
   switch (fmt)
   {
   case DXGI_FORMAT_R11G11B10_FLOAT: return "R11G11B10F";
   case DXGI_FORMAT_R10G10B10A2_UNORM: return "R10G10B10A2";
   case DXGI_FORMAT_R16G16B16A16_FLOAT: return "RGBA16F";
   case DXGI_FORMAT_R16G16_FLOAT: return "RG16F";
   case DXGI_FORMAT_R32_FLOAT: return "R32F";
   case DXGI_FORMAT_R32_TYPELESS: return "R32_TYPELESS";
   case DXGI_FORMAT_R8G8_UINT: return "R8G8_UINT";
   case DXGI_FORMAT_R8G8B8A8_UNORM: return "RGBA8";
   case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return "RGBA8_SRGB";
   case DXGI_FORMAT_R16G16B16A16_UNORM: return "RGBA16_UNORM";
   case DXGI_FORMAT_R16G16B16A16_TYPELESS: return "RGBA16_TYPELESS";
   case DXGI_FORMAT_R32G32B32A32_FLOAT: return "RGBA32F";
   default: break;
   }
   static thread_local char format_buffer[32];
   sprintf_s(format_buffer, "fmt#%d", (int)fmt);
   return format_buffer;
}

#endif // DEVELOPMENT (log only helpers above; the cbuffer reader below is needed at runtime)


#if DEVELOPMENT
// Forces the swapchain to the window's client size. The engine derives its internal
// render size from "resolution_type" but also creates the swapchain at that (smaller)
// size, which makes DWM stretch the image to the window. Without this, DLSS has nowhere
// to write a full resolution frame.
static bool ProbeCreateSwapchain(reshade::api::device_api api, reshade::api::swapchain_desc& desc, void* hwnd)
{
   // Optional override, read from Binaries/swapforce.txt ("WxH"): lets us test whether the
   // engine survives a swapchain that is bigger than its own internal resolution.
   unsigned int width = 0;
   unsigned int height = 0;
   FILE* file = nullptr;
   if (SwitchOpen(&file, "swapforce.txt", "r"))
   {
      if (fscanf_s(file, "%ux%u", &width, &height) != 2)
         width = height = 0;
      fclose(file);
   }
   if (width > 0 && height > 0 && desc.back_buffer.type == reshade::api::resource_type::texture_2d)
   {
      DiagLogF("SWAPCHAIN: requested %ux%u -> forcing %ux%u", desc.back_buffer.texture.width, desc.back_buffer.texture.height, width, height);
      desc.back_buffer.texture.width = width;
      desc.back_buffer.texture.height = height;
   }
   (void)hwnd;
   return true;
}
#endif

#if !DEVELOPMENT
// The stage 2 hook below is shared by release and development; release just loses the log.
static inline void DiagLogF(const char*, ...) {}
#endif

// Size the frame graph is actually built at. Stage 2 renders the whole pass graph below
// the swapchain size (hooked at 0x14029B970), so device_data.render_resolution no longer
// describes it and both the jitter injection and the upscale need this instead.
static volatile LONG g_graph_width = 0;
static volatile LONG g_graph_height = 0;

// A3: pixel offset injected into the camera matrix itself (Binaries/matjit.txt). Declared
// up here because both the unmap probe and the file toggle below use it.
static volatile LONG g_matjit_mode = 0;
static float g_matjit_px[2] = { 0.0f, 0.0f };
// Mode 26/27: restrict the patch to one VS constant slot. A9 patched slot 0 because A4 found
// the camera there; measuring all four slots (mode 25) shows slot 1 carrying it for most scene
// draws, so the two slots have to be told apart before anything is written again.
static int g_matjit_slot_filter = -1;   // -1 = every slot
constexpr int kSlotProbeMax = 14;       // every VS constant slot D3D11 allows
// The TAA pass' own camera matrix (read back from its PS cb0), i.e. the camera the visible
// frame is definitely built from. Mode 29 compares every camera looking block against it
// instead of guessing which pass a block belongs to.
static float g_taa_cam[16] = {};
static volatile LONG g_taa_cam_valid = 0;
// The whole TAA constant buffer, not just the camera basis at floats 4..19: the scene's
// view projection lives somewhere else in the same buffer (A1 measured it at c15), so a block
// can only be identified by asking "which of these 4x4 windows is it".
constexpr int kTaaCbMax = 256;
static float g_taa_cb[kTaaCbMax] = {};
static volatile LONG g_taa_cb_len = 0;
static volatile LONG g_match_best_micro = 1000000000;
static volatile LONG g_match_best_slot = -1;
static volatile LONG g_match_best_first = 0;
static volatile LONG g_match_best_k = 0;

// One pixel in clip space: the viewport maps [-1,1] onto w pixels. Shared by every path that
// writes a shift into a constant buffer (pool patch, in place scan, bound slot patch).
static bool ComputeMatJitDelta(float* dx, float* dy)
{
   const unsigned int w = (g_graph_width > 0) ? (unsigned int)g_graph_width : 0;
   const unsigned int h = (g_graph_height > 0) ? (unsigned int)g_graph_height : 0;
   if (w == 0 || h == 0)
      return false;
   *dx = 2.0f * g_matjit_px[0] / (float)w;
   *dy = 2.0f * g_matjit_px[1] / (float)h;
   return true;
}

// 94: Atomic per-frame jitter ring buffer published BEFORE ++g_pass_frame_id in OnPresent so
// every worker thread unmapping during StickyTick() and DLSS see the exact same (jx, jy) for frame.
struct FrameJitterEntry
{
   volatile LONG frame = -1;
   float jx = 0.0f;
   float jy = 0.0f;
};
static FrameJitterEntry g_frame_jitter[16];

static inline bool GetFrameJitterPx(uint32_t frame, float& out_jx, float& out_jy)
{
   FrameJitterEntry& e = g_frame_jitter[frame & 15u];
   if (InterlockedCompareExchange(&e.frame, 0, 0) == (LONG)frame)
   {
      MemoryBarrier();
      out_jx = e.jx;
      out_jy = e.jy;
      return true;
   }
   out_jx = g_matjit_px[0];
   out_jy = g_matjit_px[1];
   return false;
}

static inline bool ComputeFrameMatJitDelta(LONG frame, float* dx, float* dy)
{
   const unsigned int w = (g_graph_width > 0) ? (unsigned int)g_graph_width : 0;
   const unsigned int h = (g_graph_height > 0) ? (unsigned int)g_graph_height : 0;
   if (w == 0 || h == 0)
      return false;
   float jx = 0.0f, jy = 0.0f;
   GetFrameJitterPx((uint32_t)frame, jx, jy);
   *dx = 2.0f * jx / (float)w;
   *dy = 2.0f * jy / (float)h;
   return true;
}

#if DEVELOPMENT || ENABLE_MATJIT_PATCH
// ---------------------------------------------------------------------------
// Crash breadcrumbs for mode 24.
//
// The A7 exits leave no WER entry, no TDR and no final log line: the process simply stops
// between two draws, so every past attempt at blaming a call was a guess. Three cheap probes
// replace the guessing:
//   * a vectored exception handler, which turns an access violation into a log line naming the
//     faulting address, the faulting thread and the phase we were in;
//   * phase fields, updated on the hot paths (learning, patching), so the handler reports the
//     call that was running instead of only the module that faulted;
//   * hook thread counters: every table in the A4 path is plain memory without a lock, so if
//     the engine records through deferred contexts the draw and unmap hooks run on worker
//     threads and a half written binding table is a use after free waiting to happen.
// ---------------------------------------------------------------------------
struct DiagPhase
{
   volatile LONG stage;      // 0 idle, 1 learning a draw's b0, 2 patching a block
   volatile LONG frame;
   volatile LONG draw;
   volatile LONG first;
   volatile LONG handle_lo;
};
static DiagPhase g_diag_phase;

struct DiagThreads
{
   volatile LONG count;
   volatile LONG ids[4];
};
static DiagThreads g_diag_draw_threads;
static DiagThreads g_diag_unmap_threads;

static void NoteDiagThread(DiagThreads& seen)
{
   const LONG tid = (LONG)GetCurrentThreadId();
   const LONG count = seen.count;
   for (LONG i = 0; i < count && i < 4; ++i)
      if (seen.ids[i] == tid)
         return;
   if (count < 4)
   {
      seen.ids[count] = tid;
      InterlockedIncrement(&seen.count);
   }
}

#if DEVELOPMENT
static void FormatDiagThreads(char* out, size_t size, const DiagThreads& seen)
{
   const LONG count = seen.count;
   size_t used = 0;
   out[0] = '\0';
   for (LONG i = 0; i < count && i < 4 && used + 12 < size; ++i)
      used += (size_t)_snprintf_s(out + used, size - used, _TRUNCATE, (i == 0) ? "%ld" : ",%ld", (long)seen.ids[i]);
   if (count == 0)
      strcpy_s(out, size, "none");
}
#endif

// One shared budget for the per binding logs. Mode 24 rebuilds the table every frame, so every
// "this block is new" message fires again on every frame: ~2600 fopen/fprintf/fclose pairs in
// three seconds, on the render thread. Diagnostics keep the first few hundred lines, the rest
// of the run stays silent.
static volatile LONG g_bind_log_left = 400;
static bool DiagBindLogWanted()
{
   return InterlockedDecrement(&g_bind_log_left) >= 0;
}

#if DEVELOPMENT
static volatile LONG g_diag_in_handler = 0;
static LONG WINAPI DiagExceptionLogger(EXCEPTION_POINTERS* info)
{
   const DWORD code = info->ExceptionRecord->ExceptionCode;
   const bool fatal = (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR ||
      code == EXCEPTION_ILLEGAL_INSTRUCTION || code == EXCEPTION_PRIV_INSTRUCTION ||
      code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_STACK_OVERFLOW ||
      code == 0xC0000409 /* fail fast / abort */ || code == 0x80000003 /* breakpoint */);
   if (!fatal || InterlockedExchange(&g_diag_in_handler, 1) != 0)
      return EXCEPTION_CONTINUE_SEARCH;

   char draw_tids[64];
   char unmap_tids[64];
   FormatDiagThreads(draw_tids, sizeof(draw_tids), g_diag_draw_threads);
   FormatDiagThreads(unmap_tids, sizeof(unmap_tids), g_diag_unmap_threads);

   FILE* f = nullptr;
   if (SwitchOpen(&f, "dllmain_trace.txt", "a"))
   {
      fprintf(f, "MATJIT EXCEPTION code=%08lX addr=%p info0=%p info1=%p rip=%p tid=%ld\n",
         (unsigned long)code, (void*)info->ExceptionRecord->ExceptionAddress,
         (void*)info->ExceptionRecord->ExceptionInformation[0],
         (void*)info->ExceptionRecord->ExceptionInformation[1],
         (void*)info->ContextRecord->Rip, (long)GetCurrentThreadId());
      fprintf(f, "MATJIT EXCEPTION phase stage=%ld frame=%ld draw=%ld first=%ld handle=%08lX mode=%ld\n",
         (long)g_diag_phase.stage, (long)g_diag_phase.frame, (long)g_diag_phase.draw,
         (long)g_diag_phase.first, (unsigned long)g_diag_phase.handle_lo, (long)g_matjit_mode);
      // Which module the fault is in, so that a crash inside this addon is not mistaken for one
      // in the driver: the allocation base plus the offset is the address a disassembly of the
      // built addon can be searched for.
      MEMORY_BASIC_INFORMATION mbi = {};
      char module[MAX_PATH] = "?";
      unsigned long long offset = 0;
      if (VirtualQuery(info->ExceptionRecord->ExceptionAddress, &mbi, sizeof(mbi)) != 0 &&
         mbi.AllocationBase != nullptr)
      {
         if (GetModuleFileNameA((HMODULE)mbi.AllocationBase, module, MAX_PATH) == 0)
            strcpy_s(module, MAX_PATH, "?");
         offset = (unsigned long long)((uintptr_t)info->ExceptionRecord->ExceptionAddress -
            (uintptr_t)mbi.AllocationBase);
      }
      fprintf(f, "MATJIT EXCEPTION module=%s offset=%llX\n", module, offset);
      fprintf(f, "MATJIT EXCEPTION threads draw=[%s] unmap=[%s]\n", draw_tids, unmap_tids);
#if DEVELOPMENT
      const CONTEXT* c = info->ContextRecord;
      fprintf(f, "FAULT regs rax=%p rbx=%p rcx=%p rdx=%p rsi=%p rdi=%p rbp=%p rsp=%p r8=%p r9=%p r10=%p r11=%p\n",
         (void*)c->Rax, (void*)c->Rbx, (void*)c->Rcx, (void*)c->Rdx, (void*)c->Rsi, (void*)c->Rdi,
         (void*)c->Rbp, (void*)c->Rsp, (void*)c->R8, (void*)c->R9, (void*)c->R10, (void*)c->R11);
      {
         const uintptr_t* stack = (const uintptr_t*)c->Rsp;
         fprintf(f, "FAULT stack:");
         for (int i = 0; i < 24; ++i)
         {
            __try { fprintf(f, " %p", (void*)stack[i]); }
            __except (EXCEPTION_EXECUTE_HANDLER) { break; }
         }
         fprintf(f, "\n");
      }
#endif
      fclose(f);
   }
   return EXCEPTION_CONTINUE_SEARCH;
}

static PVOID s_diag_veh_handle = nullptr;

static void InstallDiagExceptionLogger()
{
   if (s_diag_veh_handle == nullptr)
      s_diag_veh_handle = AddVectoredExceptionHandler(1, &DiagExceptionLogger);
   DiagLogF("DIAG: crash breadcrumbs installed (phase at %p)", (void*)&g_diag_phase);
}

static void RemoveDiagExceptionLogger()
{
   if (s_diag_veh_handle != nullptr)
   {
      RemoveVectoredExceptionHandler(s_diag_veh_handle);
      s_diag_veh_handle = nullptr;
   }
}
#endif

// Logs the creation stack of every distinct render target size, so we can find the
// engine function that decides the internal render resolution (stage 2).
// The handler must not touch the log or allocate: doing that inside the callback
// killed the game. It only records sizes and return addresses, OnPresent flushes them.
static int g_probe_mode = 0; // 0 = off, 1 = record sizes, 2 = also capture stacks
static volatile LONG g_probe_entry_count = 0;

struct ProbeEntry
{
   uint32_t width;
   uint32_t height;
   uint32_t levels;
   void* frames[10];
};

static ProbeEntry g_probe_entries[96];

static bool ProbeCreateResource(reshade::api::device* device, reshade::api::resource_desc& desc, reshade::api::subresource_data* initial_data, reshade::api::resource_usage initial_state)
{
   if (desc.type != reshade::api::resource_type::texture_2d)
      return true;
   if (((uint32_t)desc.usage & (uint32_t)reshade::api::resource_usage::render_target) == 0)
      return true;

   const LONG index = InterlockedIncrement(&g_probe_entry_count) - 1;
   if (index < 0 || index >= (LONG)(sizeof(g_probe_entries) / sizeof(g_probe_entries[0])))
      return true;

   ProbeEntry& entry = g_probe_entries[index];
   entry.width = desc.texture.width;
   entry.height = desc.texture.height;
   entry.levels = desc.texture.levels;
   if (g_probe_mode >= 2)
      CaptureStackBackTrace(0, 10, entry.frames, nullptr);
   return true;
}

// init_resource is a void event fired after creation: no desc mutation involved, so it
// should not trip whatever makes create_resource fatal for this game.
static void ProbeInitResource(reshade::api::device* device, const reshade::api::resource_desc& desc, const reshade::api::subresource_data* initial_data, reshade::api::resource_usage initial_state, reshade::api::resource resource)
{
   if (desc.type != reshade::api::resource_type::texture_2d)
      return;
   if ((uint32_t(desc.usage) & uint32_t(reshade::api::resource_usage::render_target)) == 0)
      return;

   const LONG index = InterlockedIncrement(&g_probe_entry_count) - 1;
   if (index < 0 || index >= (LONG)(sizeof(g_probe_entries) / sizeof(g_probe_entries[0])))
      return;

   ProbeEntry& entry = g_probe_entries[index];
   entry.width = desc.texture.width;
   entry.height = desc.texture.height;
   entry.levels = desc.texture.levels;
   if (g_probe_mode >= 2)
      CaptureStackBackTrace(0, 10, entry.frames, nullptr);
}

static void ProbeOnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain, const reshade::api::rect* source_rect, const reshade::api::rect* dest_rect, uint32_t dirty_rect_count, const reshade::api::rect* dirty_rects)
{
   InterlockedIncrement(&g_probe_entry_count);
}

static void ProbeFlushEntries()
{
   static LONG s_flushed = 0;
   const LONG total = g_probe_entry_count;
   if (total <= s_flushed)
      return;

   HMODULE exe = GetModuleHandleW(nullptr);
   const LONG limit = (total < (LONG)(sizeof(g_probe_entries) / sizeof(g_probe_entries[0]))) ? total : (LONG)(sizeof(g_probe_entries) / sizeof(g_probe_entries[0]));
   for (LONG i = s_flushed; i < limit; ++i)
   {
      const ProbeEntry& entry = g_probe_entries[i];
      char line[512];
      int pos = sprintf_s(line, sizeof(line), "RTX: %ux%u mips=%u stack:", entry.width, entry.height, entry.levels);
      if (g_probe_mode >= 2)
      {
         int engine_frames = 0;
         for (int f = 0; f < 10 && entry.frames[f] != nullptr; ++f)
         {
            if (pos < 0 || pos >= (int)sizeof(line) - 24)
               break;
            HMODULE module = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)entry.frames[f], &module);
            if (module != exe)
               continue;
            pos += sprintf_s(line + pos, sizeof(line) - pos, " +%llX", (unsigned long long)((char*)entry.frames[f] - (char*)exe));
            if (++engine_frames >= 10)
               break;
         }
      }
      DiagLogF("%s", line);
   }
   s_flushed = limit;
}
#endif // DEVELOPMENT


// ---------------------------------------------------------------------------
// Stage 2: view size override.
//
// Reverse engineered chain for the frame render graph (2026-10-28):
//   0x14028E3A0  scene renderer entry, rdx = &{ u32 w, u32 h, u8 flag }
//   0x1404279C0  copies that struct, creates the 3840x2160 shared targets
//   0x14029B970  builds the whole pass graph (dispatch table slot 20)
//   0x1404518C0  per pass: forwards { w, h } plus the aspect factors taken from
//                ctx[0x19850]+0x14/0x18 (those are letterbox ratios, NOT rates)
//   0x14029A69E  reads [rdx] / [rdx+4] and allocates the entire RT pool
//   -> 0x1403546B0 -> resource manager 0x1402B2B80 -> CreateTexture2D
//
// NOTE: this stays enabled in release, it is the whole stage 2 feature.
//
// No frame in that chain does any arithmetic on the size: every one of them just
// forwards the same pointer, and the value ultimately comes from the window
// (properties "App.Window.W" / "App.Window.H" read at 0x140D34CC0).
// There is no "screen size * rate = view size" function in the engine, so the
// decoupling has to be injected here: the single point every pass size comes from.
// ---------------------------------------------------------------------------
#include "../../External/reshade/deps/minhook/include/MinHook.h"

// ---------------------------------------------------------------------------
// Dev automation: DirectInput8 keystroke injection ("sr_input.txt").
//
// SendInput is filtered by this game (it reads DirectInput8 directly), so the only
// reliable place to add a press is inside IDirectInputDevice8::GetDeviceState.
// dinput8.dll is loaded by name at runtime, so loading it ourselves first and then
// patching the export catches whatever handle the game gets later. From there:
//   DirectInput8Create -> IDirectInput8::CreateDevice (vtable 3)
//                      -> IDirectInputDevice8::GetDeviceState (vtable 9)
// The whole feature is dormant unless "sr_input.txt" sits next to the exe, so the
// shipped build has no side effects. Script format, one command per line:
//   wait <ms>              advance the clock
//   key <name> [hold_ms]   press for hold_ms (default 100, clock advances by hold+50)
// ---------------------------------------------------------------------------
namespace sr_input
{
struct Step
{
   unsigned at_ms;
   unsigned char dik;
   unsigned hold_ms;
};
struct KeyName
{
   const char* name;
   unsigned char dik;
};
typedef HRESULT(WINAPI* GetDeviceStateFn)(void*, DWORD, void*);
struct DeviceHook
{
   void* vtable;
   GetDeviceStateFn original;
};

static const KeyName kKeys[] = {
   {"esc", 0x01}, {"1", 0x02}, {"2", 0x03}, {"3", 0x04}, {"4", 0x05}, {"5", 0x06},
   {"6", 0x07}, {"7", 0x08}, {"8", 0x09}, {"9", 0x0A}, {"0", 0x0B}, {"back", 0x0E},
   {"tab", 0x0F}, {"q", 0x10}, {"w", 0x11}, {"e", 0x12}, {"r", 0x13}, {"t", 0x14},
   {"y", 0x15}, {"u", 0x16}, {"i", 0x17}, {"o", 0x18}, {"p", 0x19}, {"lctrl", 0x1D},
   {"enter", 0x1C}, {"a", 0x1E}, {"s", 0x1F}, {"d", 0x20}, {"f", 0x21}, {"g", 0x22},
   {"h", 0x23}, {"j", 0x24}, {"k", 0x25}, {"l", 0x26}, {"lshift", 0x2A}, {"z", 0x2C},
   {"x", 0x2D}, {"c", 0x2E}, {"v", 0x2F}, {"b", 0x30}, {"n", 0x31}, {"m", 0x32},
   {"space", 0x39}, {"f1", 0x3B}, {"f2", 0x3C}, {"f3", 0x3D}, {"f4", 0x3E}, {"f5", 0x3F},
   {"up", 0xC8}, {"left", 0xCB}, {"right", 0xCD}, {"down", 0xD0},
};

static const int kMaxSteps = 512;
static Step s_steps[kMaxSteps] = {};
static int s_step_count = 0;
static int s_next_step = 0;
static bool s_keyboard_probe_logged = false;
static ULONGLONG s_t0 = 0;
static unsigned char s_held[256] = {};
static ULONGLONG s_release_at[256] = {};

static DeviceHook s_device_hooks[8] = {};
static int s_device_hook_count = 0;
static void* s_patched_di_vtable = nullptr;

static void BuildExePath(char* out, size_t size, const char* name)
{
   char exe[MAX_PATH] = {};
   GetModuleFileNameA(nullptr, exe, MAX_PATH);
   char* slash = strrchr(exe, '\\');
   if (slash != nullptr)
      *(slash + 1) = '\0';
   sprintf_s(out, size, "%s%s", exe, name);
}

static void Log(const char* fmt, ...)
{
   char path[MAX_PATH] = {};
   BuildExePath(path, sizeof(path), "sr_input_log.txt");
   FILE* file = nullptr;
   if (fopen_s(&file, path, "a") != 0 || file == nullptr)
      return;
   va_list args;
   va_start(args, fmt);
   vfprintf(file, fmt, args);
   va_end(args);
   fputc('\n', file);
   fclose(file);
}

static bool PatchVTable(void* object, int index, void* detour, void** original)
{
   if (object == nullptr)
      return false;
   void** vtable = *(void***)object;
   DWORD old_protect = 0;
   if (!VirtualProtect(&vtable[index], sizeof(void*), PAGE_EXECUTE_READWRITE, &old_protect))
      return false;
   if (original != nullptr)
      *original = vtable[index];
   vtable[index] = detour;
   VirtualProtect(&vtable[index], sizeof(void*), old_protect, &old_protect);
   return true;
}

// The clock starts on the first keyboard poll, not at addon load: the game only
// reads the keyboard once it is ready for input, which keeps "wait" values stable.
static void AdvanceScript(ULONGLONG now)
{
   if (s_t0 == 0)
   {
      s_t0 = now;
      Log("clock started on first keyboard GetDeviceState");
   }
   const ULONGLONG elapsed = now - s_t0;
   while (s_next_step < s_step_count && s_steps[s_next_step].at_ms <= elapsed)
   {
      const Step& step = s_steps[s_next_step];
      s_held[step.dik] = 1;
      s_release_at[step.dik] = now + step.hold_ms;
      Log("t=%llums press dik 0x%02X hold %ums", (unsigned long long)elapsed, (unsigned)step.dik, step.hold_ms);
      ++s_next_step;
   }
}

static HRESULT WINAPI GetDeviceStateDetour(void* self, DWORD cb_data, void* data)
{
   GetDeviceStateFn original = nullptr;
   if (self != nullptr)
   {
      void* vtable = *(void***)self;
      for (int i = 0; i < s_device_hook_count; ++i)
         if (s_device_hooks[i].vtable == vtable)
         {
            original = s_device_hooks[i].original;
            break;
         }
   }
   const HRESULT hr = original != nullptr ? original(self, cb_data, data) : E_FAIL;
   if (FAILED(hr) || data == nullptr || cb_data != 256) // 256 bytes == DISCL_KEYBOARD
      return hr;

   if (!s_keyboard_probe_logged)
   {
      s_keyboard_probe_logged = true;
      Log("keyboard device seen (device %p)", self);
   }

   const ULONGLONG now = GetTickCount64();
   AdvanceScript(now);
   for (int i = 0; i < 256; ++i)
   {
      if (!s_held[i])
         continue;
      if (now >= s_release_at[i])
      {
         s_held[i] = 0;
         continue;
      }
      ((unsigned char*)data)[i] |= 0x80; // DI8 keyboard: high bit == pressed
   }
   return hr;
}

typedef HRESULT(WINAPI* CreateDeviceFn)(void*, const void*, void**, void*);
static CreateDeviceFn s_create_device_original = nullptr;

static HRESULT WINAPI CreateDeviceDetour(void* self, const void* rguid, void** device, void* outer)
{
   const HRESULT hr = s_create_device_original(self, rguid, device, outer);
   if (SUCCEEDED(hr) && device != nullptr && *device != nullptr)
   {
      void* vtable = *(void***)*device;
      bool known = false;
      for (int i = 0; i < s_device_hook_count; ++i)
         if (s_device_hooks[i].vtable == vtable)
            known = true;
      if (!known && s_device_hook_count < (int)(sizeof(s_device_hooks) / sizeof(s_device_hooks[0])))
      {
         DeviceHook& hook = s_device_hooks[s_device_hook_count];
         hook.vtable = vtable;
         hook.original = nullptr;
         if (PatchVTable(*device, 9, (void*)&GetDeviceStateDetour, (void**)&hook.original))
         {
            ++s_device_hook_count;
            Log("device %p vtable %p patched (GetDeviceState)", *device, vtable);
         }
         else
         {
            Log("device %p vtable %p patch FAILED", *device, vtable);
         }
      }
   }
   return hr;
}

typedef HRESULT(WINAPI* DirectInput8CreateFn)(HINSTANCE, DWORD, const void*, void**, void*);
static DirectInput8CreateFn s_create_original = nullptr;

static HRESULT WINAPI DirectInput8CreateDetour(HINSTANCE instance, DWORD version, const void* riid, void** out, void* outer)
{
   const HRESULT hr = s_create_original(instance, version, riid, out, outer);
   if (SUCCEEDED(hr) && out != nullptr && *out != nullptr)
   {
      void* vtable = *(void***)*out;
      if (s_patched_di_vtable != vtable)
      {
         if (PatchVTable(*out, 3, (void*)&CreateDeviceDetour, (void**)&s_create_device_original))
         {
            s_patched_di_vtable = vtable;
            Log("IDirectInput8 %p vtable %p patched (CreateDevice)", *out, vtable);
         }
         else
         {
            Log("IDirectInput8 %p vtable %p patch FAILED", *out, vtable);
         }
      }
   }
   return hr;
}

static unsigned char FindKey(const char* name)
{
   for (const KeyName& key : kKeys)
      if (_stricmp(key.name, name) == 0)
         return key.dik;
   return 0;
}

static bool LoadScript()
{
   char path[MAX_PATH] = {};
   FILE* file = nullptr;
   BuildExePath(path, sizeof(path), "sr_input.txt");
   if (fopen_s(&file, path, "r") != 0 || file == nullptr)
      return false;
   Log("script loaded from %s", path);

   char line[256] = {};
   unsigned cursor = 0;
   while (fgets(line, sizeof(line), file) != nullptr)
   {
      char* comment = strchr(line, '#');
      if (comment != nullptr)
         *comment = '\0';
      char command[64] = {};
      if (sscanf_s(line, "%63s", command, (unsigned)sizeof(command)) != 1)
         continue;
      if (_stricmp(command, "wait") == 0)
      {
         unsigned ms = 0;
         if (sscanf_s(line, "%*s %u", &ms) == 1)
            cursor += ms;
      }
      else if (_stricmp(command, "key") == 0)
      {
         char name[64] = {};
         unsigned hold = 100;
         if (sscanf_s(line, "%*s %63s %u", name, (unsigned)sizeof(name), &hold) < 1)
            continue;
         const unsigned char dik = FindKey(name);
         if (dik == 0)
         {
            Log("script: unknown key '%s'", name);
            continue;
         }
         if (s_step_count < kMaxSteps)
         {
            s_steps[s_step_count].at_ms = cursor;
            s_steps[s_step_count].dik = dik;
            s_steps[s_step_count].hold_ms = hold;
            ++s_step_count;
            cursor += hold + 50;
         }
      }
      else
      {
         Log("script: unknown command '%s'", command);
      }
   }
   fclose(file);
   Log("script parsed: %d steps", s_step_count);
   return s_step_count > 0;
}

static void Install()
{
   if (!LoadScript())
      return; // no script -> the feature stays completely off

   const HMODULE dinput8 = LoadLibraryA("dinput8.dll");
   if (dinput8 == nullptr)
   {
      Log("LoadLibrary(dinput8.dll) failed (%lu)", GetLastError());
      return;
   }
   void* target = (void*)GetProcAddress(dinput8, "DirectInput8Create");
   if (target == nullptr)
   {
      Log("GetProcAddress(DirectInput8Create) failed");
      return;
   }
   const MH_STATUS init = MH_Initialize();
   if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED)
   {
      Log("MinHook init failed (%d)", (int)init);
      return;
   }
   if (MH_CreateHook(target, (void*)&DirectInput8CreateDetour, (void**)&s_create_original) != MH_OK ||
       MH_EnableHook(target) != MH_OK)
   {
      Log("hook at %p failed, input injection disabled", target);
      s_create_original = nullptr;
      return;
   }
   Log("DirectInput8Create hooked at %p, %d script steps armed", target, s_step_count);
}
} // namespace sr_input

struct ViewSizeArg
{
   uint32_t width;
   uint32_t height;
   uint32_t flag;
   uint32_t pad;
};

typedef void* (__fastcall* ViewSizeFn)(void* self, const ViewSizeArg* size);

static ViewSizeFn s_view_size_original = nullptr;
static float s_view_scale = 0.5f;
static volatile LONG s_view_hits = 0;
static volatile LONG s_view_src_w = 0;
static volatile LONG s_view_src_h = 0;

// 86: mode 38 shifts the view projection so the upscaler history sees a sub pixel offset. With
// sr_rate >= 1.0 the scene is already at output size and the upscaler is skipped, so the shift
// buys nothing and costs a full sweep of the bind table per map (94: 25.5 ms vs 19.3 ms a
// frame). forcejit.txt = 1 keeps it on for A/B.
static volatile LONG g_force_jitter = -1;
static volatile LONG g_sr_bypass = 0;

static bool JitterForcedOff(void)
{
   LONG forced = g_force_jitter;
   if (forced < 0)
   {
      FILE* force_fp = nullptr;
      int force_tmp = 0;
      forced = 0;
      if (SwitchOpen(&force_fp, "forcejit.txt", "r"))
      {
         if (fscanf_s(force_fp, "%d", &force_tmp) == 1 && force_tmp != 0)
            forced = 1;
         fclose(force_fp);
      }
      InterlockedExchange(&g_force_jitter, forced);
   }
   return (forced == 0) && (g_sr_bypass != 0);
}

// Panel -> file. sr_rate.txt next to the game exe is what a fresh start reads (the copy under
// Binaries is the dev fallback), so this is the only way the slider can outlive the session.
static bool s_scale_pending = false;
// ---------------------------------------------------------------------------
// Live scale change (28-静态分析-实时挡位.md). The hooked function is
// NDSEffectPassResource::vfunc+0xA0: a self contained "rebuild every post chain
// resource for this size" that replaces each member (new -> swap -> release old).
// The engine itself re-runs it (twice per session, two different sizes), so the
// panel can replay it at a frame boundary instead of requiring a restart.
static void* volatile s_view_self = nullptr;  // the resource 'this' of the last engine call
static volatile LONG s_view_flag = 0;         // its flag field, replayed unchanged
static volatile LONG s_view_thread_id = 0;    // engine thread that last touched the graph
static volatile LONG s_apply_change_tick = 0; // GetTickCount() of the last slider change
static volatile LONG s_apply_pending = 0;     // slider changed, waiting for the debounce
static volatile LONG s_sr_reset_pending = 0;  // one frame of SR history reset after a rebuild
static volatile LONG s_sr_cooldown_frames = 0; // SR stays off this many frames after a rebuild
static volatile LONG s_post_replay_frames = 0; // DEV: present frames left to trace after a replay
static bool s_panel_slider_off = false;       // DEV: "panel_off.txt" mutes the quality slider
static volatile LONG s_sr_recreate_pending = 0; // re-create the SR backend after a graph rebuild
static float s_applied_scale = 0.5f;          // scale the graph was last built with
// Whether the live (in place) rebuild is allowed. On by default now that the replay
// goes through the engine's own "apply view resolution" (0x14028B110): it publishes a
// new view and wires its +0x120 camera mirror itself, and the SR backend is re-created
// for the new render size (see RecreateSrInstance). "live_apply.txt" holding 0 turns
// it back into the old restart-only behaviour.
static bool s_live_apply_enabled = true;

// HDR panel parameters (handoff 37, section 3). Stored and persisted by the addon itself:
// Luma's own ScenePaperWhite load is not dependable here (the same ini reads back as 203,
// 365 or 390 depending on when the branch at core.hpp:14428 runs), so once the values are
// ours they stay ours. They reach the replacement composite shader in a 2x1 RGBA32F bound
// at t1, one pixel per pair of parameters, refreshed every frame (change is instant).
// 0 / 1.0 mean "not loaded yet": the defaults are taken from Luma once, then from the ini.
static float s_hdr_paper_white = 0.f;   // nits, scene 1.0 lands here in HDR mode
static float s_hdr_peak_white = 0.f;    // nits, recorded only (no rolloff yet)
static float s_hdr_contrast = 1.f;      // pow(c / 0.18, contrast) * 0.18, 1 = off
static float s_hdr_gamma = 1.f;         // pow(c, 1 / gamma), 1 = off
static int s_hdr_tonemap = 0;           // highlight curve: 0 none, 1 Reinhard, 2 ACES, 3 Hable, 4 GT
static float s_fsr_sharpness = 0.5f;    // RCAS strength handed to FSR 3 (0 = neutral, 1 = maximum)
static const char* const s_hdr_tonemap_names = "Off\0Reinhard\0ACES\0Hable\0GT\0";
static const char* const s_hdr_config_section = "Luma HDR";
static const char* const s_sr_config_section = "Luma SR";
struct SrConfigBaseline
{
   LONG tab_gate;
   LONG group_all;
};
// Resolved [Luma SR] baseline (before any legacy .txt override) so the 120-frame poll can
// restore it when a legacy file disappears.
static SrConfigBaseline s_sr_cfg = { 0, 1 };

static bool ReadIniString(const char* key, char* out, size_t out_size)
{
   if (out == nullptr || out_size == 0)
      return false;
   char buf[128] = {};
   size_t len = sizeof(buf);
   if (!reshade::get_config_value(nullptr, s_sr_config_section, key, buf, &len))
      return false;
   buf[sizeof(buf) - 1] = '\0';
   char* start = buf;
   while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n')
      ++start;
   char* end = start + strlen(start);
   while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n'))
      --end;
   *end = '\0';
   if (*start == '\0')
      return false;
   strncpy_s(out, out_size, start, _TRUNCATE);
   return true;
}

static bool ReadIniInt(const char* key, int& out)
{
   char text[128] = {};
   if (!ReadIniString(key, text, sizeof(text)))
      return false;
   char* end = nullptr;
   const long value = strtol(text, &end, 10);
   if (end == text)
      return false;
   out = (int)value;
   return true;
}

static bool ReadIniFloat(const char* key, float& out)
{
   char text[128] = {};
   if (!ReadIniString(key, text, sizeof(text)))
      return false;
   char* end = nullptr;
   const double value = strtod(text, &end);
   if (end == text)
      return false;
   out = (float)value;
   return true;
}
// Frames left during which OnPresent must re-assert the HDR10 color space (and metadata) after
// swapchain creation/resize or a display mode switch: the game calls SetColorSpace1(0) right
// after CreateSwapChainForHwnd when its native HDR toggle is off, which would revert to SDR.
static volatile LONG g_hdr10_sc_enforce_countdown = 0;

static void WriteSrRateFile(float scale)
{
   char buffer[32];
   sprintf_s(buffer, "%.4f", (double)scale);
   reshade::set_config_value(nullptr, s_sr_config_section, "RenderScale", static_cast<const char*>(buffer));
   // Legacy sr_rate.txt is an override layer: only sync files that already exist, never create one.
   char local_path[MAX_PATH];
   sprintf_s(local_path, MAX_PATH, "%s\\sr_rate.txt", SwitchDir());
   const char* candidates[] = { local_path };
   for (const char* candidate : candidates)
   {
      if (GetFileAttributesA(candidate) == INVALID_FILE_ATTRIBUTES)
         continue;
      FILE* file = nullptr;
      if (fopen_s(&file, candidate, "w") == 0 && file != nullptr)
      {
         fputs(buffer, file);
         fclose(file);
      }
   }
}

// Runs on the render thread inside the engine: no logging, no allocation.
static void* __fastcall ViewSizeDetour(void* self, const ViewSizeArg* size)
{
   if (size == nullptr || s_view_size_original == nullptr)
      return nullptr;

   const uint32_t src_w = size->width;
   const uint32_t src_h = size->height;
   InterlockedIncrement(&s_view_hits);
   InterlockedExchange(&s_view_src_w, (LONG)src_w);
   InterlockedExchange(&s_view_src_h, (LONG)src_h);
   // Keep what a live rebuild needs later: the resource object itself, its flag
   // field (replayed unchanged) and which thread the engine calls it on.
   InterlockedExchangePointer(&s_view_self, self);
   InterlockedExchange(&s_view_flag, (LONG)size->flag);
   InterlockedExchange(&s_view_thread_id, (LONG)GetCurrentThreadId());

   if (s_view_scale > 0.05f && s_view_scale < 0.999f && src_w > 16 && src_h > 16)
   {
      ViewSizeArg scaled;
      scaled.width = (uint32_t)((float)src_w * s_view_scale + 0.5f);
      scaled.height = (uint32_t)((float)src_h * s_view_scale + 0.5f);
      scaled.flag = size->flag;
      scaled.pad = 0;
      InterlockedExchange(&g_graph_width, (LONG)scaled.width);
      InterlockedExchange(&g_graph_height, (LONG)scaled.height);
      return s_view_size_original(self, &scaled);
   }

   InterlockedExchange(&g_graph_width, (LONG)src_w);
   InterlockedExchange(&g_graph_height, (LONG)src_h);
   return s_view_size_original(self, size);
}

// Frame boundary replay of the graph build. OnPresent only, never from a draw
// hook: tearing engine resources down while draws are being recorded is what
// crashed in A6. The original (unhooked) function is called directly so the
// detour does not scale the size a second time.
static void ApplyPendingViewScale()
{
   if (!s_live_apply_enabled)
      return;
   if (InterlockedCompareExchange(&s_apply_pending, 0, 0) == 0)
      return;
   // Debounce: the slider reports every tick while dragged; rebuild once the
   // value has been stable for a moment instead of once per tick.
   const LONG change_tick = InterlockedCompareExchange(&s_apply_change_tick, 0, 0);
   if (change_tick != 0 && (LONG)GetTickCount() - change_tick < 350)
      return;

   void* self = s_view_self;
   const float scale = s_view_scale;
   const LONG src_w = InterlockedCompareExchange(&s_view_src_w, 0, 0);
   const LONG src_h = InterlockedCompareExchange(&s_view_src_h, 0, 0);
   if (self == nullptr || s_view_size_original == nullptr || src_w <= 16 || src_h <= 16)
   {
      InterlockedExchange(&s_apply_pending, 0);
      return;
   }
   if (fabsf(scale - s_applied_scale) < 0.0005f)
   {
      InterlockedExchange(&s_apply_pending, 0); // the graph already matches the slider
      return;
   }

   // The apply wants the *window* size: the engine calls the view size function
   // (0x14029B970, hooked) on its way in, and that hook applies the scale. Handing
   // it an already scaled size scaled twice (1503x845 -> 882x496 with scale 0.587)
   // and left the published view size and the rebuilt resources disagreeing.
   ViewSizeArg want;
   want.width = (uint32_t)src_w;
   want.height = (uint32_t)src_h;
   want.flag = (uint32_t)InterlockedCompareExchange(&s_view_flag, 0, 0);
   want.pad = 0;
   const uint32_t want_graph_w = (uint32_t)((float)src_w * scale + 0.5f);
   const uint32_t want_graph_h = (uint32_t)((float)src_h * scale + 0.5f);
   // Replay the engine's own "apply view resolution" entry point (0x14028B110), the
   // one the window size layer calls at startup (both boot applies came from
   // exe+28B26E, inside it). Calling the composer apply (vtable+0x60) directly is
   // not enough: that function only rebuilds the composer, while 0x14028B110 also
   // clears the dirty bit at [composer+0x58], writes the size into the TLS context
   // ([[TLS+0x2C0]+0x19850]+4/+8 plus the letterbox ratio at +0x14/+0x18), re-creates
   // the two 0xA0 objects at [resource+0x80]+0x698/+0x6A0 and the 0x150 one behind
   // them, and then drives the window/swapchain resize. Skipping that bookkeeping
   // made the engine quit silently one frame after the rebuild, with no access
   // violation and no WER event.
   typedef void* (__fastcall* ApplyViewResFn)(const ViewSizeArg* size);
   ApplyViewResFn apply_view_res = (ApplyViewResFn)((char*)GetModuleHandleW(nullptr) +
      (__int64)(0x14028B110ull - 0x140000000ull));
   InterlockedExchange(&g_graph_width, (LONG)want_graph_w);
   InterlockedExchange(&g_graph_height, (LONG)want_graph_h);
   // Snapshot the live view for the log. 0x14028B110 publishes a *new* view into
   // [G+0x50] and wires its +0x120 to a freshly allocated 0x750 mirror itself, so
   // nothing has to be restored here. An earlier build copied the *old* view's
   // +0x120 over instead - the engine then freed that mirror along with the old
   // view and the next user of the slot jumped through a recycled vtable
   // (fault at exe+0x17851E0, from the view destructor at exe+0x33359F).
   void* G = *(void**)((char*)GetModuleHandleW(nullptr) + (__int64)(0x141ECFE40ull - 0x140000000ull));
   void* old_view = (G != nullptr) ? *(void**)((char*)G + 0x50) : nullptr;
   void* old_v120 = (old_view != nullptr) ? *(void**)((char*)old_view + 0x120) : nullptr;
   void* old_v128 = (old_view != nullptr) ? *(void**)((char*)old_view + 0x128) : nullptr;
   apply_view_res(&want); // the engine's own "apply view resolution", start to finish
   // Record what the engine published: a view object in [G+0x50] and, if the
   // replay behaved like startup, a new 0x750 mirror in view+0x120 (the per frame
   // camera mirror the render worker fills).
   if (G != nullptr)
   {
      void* g18 = *(void**)((char*)G + 0x18);
      void* view = *(void**)((char*)G + 0x50);
      void* mirror = (g18 != nullptr) ? *(void**)((char*)g18 + 0x10) : nullptr;
      void* new_v120 = (view != nullptr) ? *(void**)((char*)view + 0x120) : nullptr;
      void* new_v128 = (view != nullptr) ? *(void**)((char*)view + 0x128) : nullptr;
      void* wire = (old_v120 != nullptr) ? old_v120 : mirror;
      DiagLogF("WIRED: old_view=%p old_v120=%p old_v128=%p -> view=%p new_v120=%p new_v128=%p g18=%p mirror=%p (leaving the engine's own wiring alone)",
         old_view, old_v120, old_v128, view, new_v120, new_v128, g18, mirror);
      (void)wire; // kept for the log only: see below
   }
   s_applied_scale = scale;
   InterlockedExchange(&s_apply_pending, 0);
   InterlockedExchange(&s_post_replay_frames, 60);
   InterlockedExchange(&s_sr_reset_pending, 1); // stale SR history would smear a frame
   InterlockedExchange(&s_sr_recreate_pending, 1); // DLSS/FSR state is tied to the old size
   // Run a few frames of pure engine rendering while everything settles: the engine
   // side has just swapped every post chain resource, and our SR paths would see the
   // new sizes mid-transition (DLSS/FSR would also re-create their feature in the
   // middle of a frame). Suspending SR isolates engine side crashes from ours.
   InterlockedExchange(&s_sr_cooldown_frames, 4);

   char apply_buffer[192];
   sprintf_s(apply_buffer, "[Luma] SR: graph rebuilt in place: %ux%u (asked %ux%u, scale %.4f, engine thread %ld, present thread %ld, SR off for 4 frames)",
      (unsigned)want_graph_w, (unsigned)want_graph_h, (unsigned)want.width, (unsigned)want.height, (double)scale,
      (long)InterlockedCompareExchange(&s_view_thread_id, 0, 0), (long)GetCurrentThreadId());
   reshade::log::message(reshade::log::level::info, apply_buffer);
}

static void InstallViewSizeHook()
{
   // Build 110 defaults: 0.5. [Luma SR] RenderScale is the persisted setting; an existing
   // legacy sr_rate.txt overrides it (highest priority).
   s_view_scale = 0.5f;
   {
      float value = 0.0f;
      if (ReadIniFloat("RenderScale", value) && value > 0.05f && value <= 1.0f)
         s_view_scale = value;
   }
   {
      FILE* file = nullptr;
      if (SwitchOpen(&file, "sr_rate.txt", "r"))
      {
         float value = 0.0f;
         if (fscanf_s(file, "%f", &value) == 1 && value > 0.05f && value <= 1.0f)
            s_view_scale = value;
         fclose(file);
      }
   }
   s_applied_scale = s_view_scale;
   // Opt-in switch for the experimental in place rebuild (see the comment at
   // s_live_apply_enabled). Absent or zero keeps the shipped restart-only semantics.
   {
      FILE* file = nullptr;
      if (fopen_s(&file, "live_apply.txt", "r") == 0 && file != nullptr)
      {
         int value = 0;
         if (fscanf_s(file, "%d", &value) == 1)
            s_live_apply_enabled = (value != 0);
         fclose(file);
      }
   }

   {
      // DEV: the slider kept re-applying on its own (a held RDP mouse button drags
      // it while the value is re-seeded), which turns a bisection into an
      // oscillation. "panel_off.txt" mutes it; "live_target.txt" drives instead.
      FILE* file = nullptr;
      if (fopen_s(&file, "panel_off.txt", "r") == 0 && file != nullptr)
      {
         s_panel_slider_off = true;
         fclose(file);
      }
   }

   const MH_STATUS initialized = MH_Initialize();
   if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED)
   {
      DiagLogF("VIEW: MinHook init failed (%d)", (int)initialized);
      return;
   }

   HMODULE exe = GetModuleHandleW(nullptr);
   void* target = (char*)exe + (__int64)(0x14029B970ull - 0x140000000ull);
   if (MH_CreateHook(target, (void*)&ViewSizeDetour, (void**)&s_view_size_original) != MH_OK ||
       MH_EnableHook(target) != MH_OK)
   {
      DiagLogF("VIEW: hook at %p failed, leaving the engine untouched", target);
      s_view_size_original = nullptr;
      return;
   }

   DiagLogF("VIEW: hook at %p installed, scale %.4f", target, (double)s_view_scale);

   // Release builds have no diag trace, so the one line that proves the feature is live
   // has to go to ReShade.log instead.
   char buffer[256];
   sprintf_s(buffer, "[Luma] SR: view size hook at %p, render scale %.4f", target, (double)s_view_scale);
   reshade::log::message(reshade::log::level::info, buffer);
}

#if DEVELOPMENT
// ---------------------------------------------------------------------------
// 30 task 3.1: who drives the composer's "apply view resolution" (0x14028E3A0)
// at startup? The live replay rebuilds every resource but leaves the per frame
// view state slot ([0x141ECFE40]+0x50 -> +0x120) unwired, and a worker thread
// null dereferences it one frame later. The wiring presumably lives in the
// startup caller's continuation, so record the first few return addresses
// (the engine calls this twice at boot, two different sizes). Also goes to
// ReShade.log so a release run could answer the same question if ever needed.
// ---------------------------------------------------------------------------
typedef void* (__fastcall* ComposerApplyFn)(void* self, const ViewSizeArg* size);
static ComposerApplyFn s_composer_apply_original = nullptr;
static volatile LONG s_composer_apply_calls = 0;

static void* __fastcall ComposerApplyDetour(void* self, const ViewSizeArg* size)
{
   const LONG index = InterlockedIncrement(&s_composer_apply_calls);
   if (index <= 4)
   {
      const uintptr_t caller = (uintptr_t)_ReturnAddress();
      const uintptr_t base = (uintptr_t)GetModuleHandleW(nullptr);
      const unsigned w = size ? (unsigned)size->width : 0u;
      const unsigned h = size ? (unsigned)size->height : 0u;
      char buffer[160];
      sprintf_s(buffer, "[Luma] SR: composer apply #%ld self=%p size=%ux%u caller=exe+%llX",
         (long)index, self, w, h, (unsigned long long)(caller - base));
      DiagLogF("APPLY: #%ld self=%p size=%ux%u caller=exe+%llX", (long)index, self, w, h,
         (unsigned long long)(caller - base));
      reshade::log::message(reshade::log::level::info, buffer);
   }
   return s_composer_apply_original(self, size);
}

static void InstallComposerApplyHook()
{
   HMODULE exe = GetModuleHandleW(nullptr);
   void* target = (char*)exe + (__int64)(0x14028E3A0ull - 0x140000000ull);
   const MH_STATUS created = MH_CreateHook(target, (void*)&ComposerApplyDetour, (void**)&s_composer_apply_original);
   if (created != MH_OK || MH_EnableHook(target) != MH_OK)
   {
      DiagLogF("APPLY: hook at %p failed (%d), leaving the engine untouched", target, (int)created);
      s_composer_apply_original = nullptr;
      return;
   }
   DiagLogF("APPLY: hook at %p installed", target);
}

// Dev convenience: drive the live rebuild from a file instead of the panel slider,
// so a crash bisection does not need a human dragging anything. "live_target.txt"
// (next to the exe) holds the scale to switch to; it fires once, at frame 200.
static void MaybeAutoApplyFromFile()
{
   static LONG s_frames = 0;
   static bool s_done = false;
   if (s_done)
      return;
   if (InterlockedIncrement(&s_frames) != 200)
      return;
   s_done = true;
   FILE* file = nullptr;
   if (fopen_s(&file, "live_target.txt", "r") != 0 || file == nullptr)
      return;
   float target = 0.0f;
   if (fscanf_s(file, "%f", &target) == 1 && target > 0.05f && target < 1.0f)
   {
      s_view_scale = target;
      InterlockedExchange(&s_apply_change_tick, (LONG)GetTickCount() - 1000);
      InterlockedExchange(&s_apply_pending, 1);
      DiagLogF("AUTO: target scale %.4f requested at frame 200", (double)target);
   }
   fclose(file);
}

// The exits around a live replay are silent (no VEH record), so the only way to
// learn how far the process got is a short breadcrumb trail: one line per present
// for the first 60 frames after a replay, with the view slots the workers use.
static void LogPostReplay()
{
   const LONG left = InterlockedCompareExchange(&s_post_replay_frames, 0, 0);
   if (left <= 0)
      return;
   const LONG n = 60 - left;
   InterlockedDecrement(&s_post_replay_frames);
   if (n >= 8 && (n % 10) != 0)
      return;
   void* G = *(void**)((char*)GetModuleHandleW(nullptr) + (__int64)(0x141ECFE40ull - 0x140000000ull));
   void* view = (G != nullptr) ? *(void**)((char*)G + 0x50) : nullptr;
   void* v120 = (view != nullptr) ? *(void**)((char*)view + 0x120) : nullptr;
   void* v128 = (view != nullptr) ? *(void**)((char*)view + 0x128) : nullptr;
   void* vt = (view != nullptr) ? *(void**)view : nullptr;
   unsigned w = 0, h = 0;
   float fov = 0.0f, aspect = 0.0f, nearp = 0.0f, farp = 0.0f;
   if (v120 != nullptr)
   {
      struct MirrorTail { float a, b, c, d, e, f; } tail = {};
      memcpy(&tail, (char*)v120 + 0x6C4, sizeof(tail));
      fov = tail.a; aspect = tail.b; nearp = tail.d; farp = tail.e;
   }
   w = (unsigned)InterlockedCompareExchange(&g_graph_width, 0, 0);
   h = (unsigned)InterlockedCompareExchange(&g_graph_height, 0, 0);
   DiagLogF("POST: +%ld view=%p vt=%p v120=%p v128=%p graph=%ux%u fov=%.4f aspect=%.4f nf=%.3f/%.1f",
      (long)n, view, vt, v120, v128, w, h, (double)fov, (double)aspect, (double)nearp, (double)farp);
}

// ---------------------------------------------------------------------------
// 30 task 3.4 criterion: is the per frame view state slot a per frame value
// (transient -> the replay merely races the worker thread) or a startup
// constant (a missing wiring step)? Read it from the present thread instead of
// hooking the crashing per frame function (0x14029CDF0, TLS based, unknown
// signature - not worth the risk). Logs on every change plus a slow heartbeat.
// ---------------------------------------------------------------------------
static bool VsReadable(const void* p)
{
   if (p == nullptr)
      return false;
   MEMORY_BASIC_INFORMATION info = {};
   return VirtualQuery(p, &info, sizeof(info)) == sizeof(info) && info.State == MEM_COMMIT &&
      (info.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) != 0;
}

// Logs the engine's view state wiring: G = *(0x141ECFE40), view = [G+0x50] (what
// the composer apply publishes), the mirror view = [[G+0x18]+0x10] (allocated by
// the G+0x18 holder ctor and by the resource rebuild as three 0x750 objects).
// The per frame function reads [view+0x120] and expects it to be that mirror;
// after a live replay it is null and workers crash. Normal runs should show
// v120 == mirror, which is the invariant the replay has to restore.
static void LogViewStateSlot()
{
   static LONG s_vs_frame = 0;
   static void* s_vs_last_view = (void*)(uintptr_t)1;
   static void* s_vs_last_v120 = (void*)(uintptr_t)1;
   static void* s_vs_last_mirror = (void*)(uintptr_t)1;
   static LONG s_vs_log_left = 80;
   const LONG frame = InterlockedIncrement(&s_vs_frame);
   if (s_vs_log_left <= 0)
      return;
   void* G = *(void**)((char*)GetModuleHandleW(nullptr) + (__int64)(0x141ECFE40ull - 0x140000000ull));
   void* view = nullptr;
   void* view_vt = nullptr;
   void* v120 = nullptr;
   void* g18 = nullptr;
   void* mirror = nullptr;
   if (VsReadable(G))
   {
      view = *(void**)((char*)G + 0x50);
      g18 = *(void**)((char*)G + 0x18);
   }
   if (VsReadable(view))
   {
      view_vt = *(void**)view;
      v120 = *(void**)((char*)view + 0x120);
   }
   if (VsReadable(g18))
      mirror = *(void**)((char*)g18 + 0x10);
   if (view != s_vs_last_view || v120 != s_vs_last_v120 || mirror != s_vs_last_mirror || (frame % 900) == 0)
   {
      --s_vs_log_left;
      DiagLogF("VSLOT: frame=%ld G=%p view=%p vt=%p v120=%p g18=%p mirror=%p",
         (long)frame, G, view, view_vt, v120, g18, mirror);
      s_vs_last_view = view;
      s_vs_last_v120 = v120;
      s_vs_last_mirror = mirror;
   }
}
#endif // DEVELOPMENT

#if DEVELOPMENT
// Called from OnPresent so the detour itself stays allocation free.
static void FlushViewSizeStats()
{
   static LONG s_reported = 0;
   const LONG hits = s_view_hits;
   if (hits == s_reported)
      return;
   s_reported = hits;
   DiagLogF("VIEW: graph build #%ld %ux%u -> %ux%u (scale %.4f)", hits,
      (unsigned)s_view_src_w, (unsigned)s_view_src_h,
      (unsigned)g_graph_width, (unsigned)g_graph_height, (double)s_view_scale);
}
#endif // DEVELOPMENT

#if DEVELOPMENT || ENABLE_MATJIT_PATCH
// ---------------------------------------------------------------------------
// Plan A probe 1: per pass view size.
//
// 0x1404518C0 is the only place in the graph build chain that hands a { w, h }
// to an individual pass. "Keep post processing and UI at the output resolution"
// only works if that size can differ per pass, so the decisive experiment is to
// log every call it receives over one whole frame:
//   - every call gets the same size -> per pass sizing happens elsewhere (most
//     likely the RT pool's mip levels, which is exactly how the half resolution
//     chain shows up as 853x480), so plan A has to touch the pool instead
//   - sizes differ per call -> the tail of the chain can simply be asked for the
//     full size and the plan works as written
//
// The detour runs on the render thread inside the engine, so it only appends to
// a fixed array: no allocation, no logging, no locks.
// ---------------------------------------------------------------------------
constexpr LONG kPassSizeRecs = 512;

struct PassSizeRec
{
   void* self;
   void* arg2;
   void* arg3;
   void* caller;
   LONG frame;
   uint32_t width;
   uint32_t height;
   int raw[4];
};

static PassSizeRec g_pass_size_recs[kPassSizeRecs];
static volatile LONG g_pass_size_count = 0;
static volatile LONG g_pass_frame_id = 0;

// Release builds have no pass dump and therefore no draw counter of their own, but the camera
// patch still needs "which draw of this frame am I" to reset the binding table once per frame.
static volatile LONG g_patch_draw_index = 0;
static volatile LONG g_pass_size_shape = 0;    // 0 = unprobed, 1 = arg2 really is { w, h }
static volatile LONG g_pass_size_rejected = 0;
static volatile LONG g_pass_size_base = 0;

typedef void* (__fastcall* PassSizeFn)(void* self, const void* arg2, const void* arg3, void* arg4);
static PassSizeFn s_pass_size_original = nullptr;

static void* __fastcall PassSizeDetour(void* self, const void* arg2, const void* arg3, void* arg4)
{
   const LONG index = InterlockedIncrement(&g_pass_size_count) - 1;
   PassSizeRec& rec = g_pass_size_recs[index % kPassSizeRecs];
   rec.self = self;
   rec.arg2 = (void*)arg2;
   rec.arg3 = (void*)arg3;
   rec.caller = _ReturnAddress();
   rec.frame = g_pass_frame_id;
   rec.width = 0;
   rec.height = 0;
   rec.raw[0] = rec.raw[1] = rec.raw[2] = rec.raw[3] = 0;

   if (arg2 != nullptr)
   {
      bool readable = g_pass_size_shape != 0;
      if (!readable)
      {
         MEMORY_BASIC_INFORMATION info = {};
         if (VirtualQuery(arg2, &info, sizeof(info)) == sizeof(info) &&
             info.State == MEM_COMMIT &&
             (info.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_WRITECOPY)) != 0 &&
             (const uint8_t*)arg2 + 16 <= (const uint8_t*)info.BaseAddress + info.RegionSize)
            readable = true;
      }
      if (readable)
      {
         memcpy(rec.raw, arg2, sizeof(rec.raw));
         if (g_pass_size_shape == 0)
         {
            // Plausible width/height in the first two dwords: treat the layout as confirmed
            // and stop paying for VirtualQuery on every call.
            if (rec.raw[0] >= 16 && rec.raw[0] <= 16384 && rec.raw[1] >= 16 && rec.raw[1] <= 16384)
               InterlockedExchange(&g_pass_size_shape, 1);
            else
               InterlockedIncrement(&g_pass_size_rejected);
         }
         if (g_pass_size_shape != 0)
         {
            rec.width = (uint32_t)rec.raw[0];
            rec.height = (uint32_t)rec.raw[1];
         }
      }
   }

   return s_pass_size_original(self, arg2, arg3, arg4);
}

static void InstallPassSizeHook()
{
   HMODULE exe = GetModuleHandleW(nullptr);
   void* target = (char*)exe + (__int64)(0x1404518C0ull - 0x140000000ull);
   const MH_STATUS created = MH_CreateHook(target, (void*)&PassSizeDetour, (void**)&s_pass_size_original);
   if (created != MH_OK || MH_EnableHook(target) != MH_OK)
   {
      DiagLogF("PASS: size hook at %p failed (%d)", target, (int)created);
      s_pass_size_original = nullptr;
      return;
   }
   DiagLogF("PASS: size hook at %p installed", target);
}

// ---------------------------------------------------------------------------
// Plan A probe 2: the whole pass list of one frame.
//
// Written every kPassDumpInterval presents, so no manual trigger is needed: the
// file always holds the most recent frame, i.e. whatever is on screen while the
// game is being played. Apart from the draw order it records the mip slice and
// mip count of every target, which is what tells apart "the pass renders into a
// mip of a graph sized pool texture" from "there is a real per size allocation".
// ---------------------------------------------------------------------------
constexpr LONG kPassDumpInterval = 600;

static FILE* g_pass_dump_file = nullptr;
static volatile LONG g_frame_draw_index = 0;
// A1 probe bookkeeping, reset for every dumped frame.
static std::set<uint64_t> g_cb_dump_keys;
static int g_cb_dump_count = 0;
static bool g_taa_cb_dumped = false;
// The A1 investigation only needs one clean frame; a single dump also makes the file
// readable without racing the writer (it stays closed afterwards).
static bool g_pass_dump_done = false;

// A constant buffer range that looked interesting while the frame was being recorded and
// has to be read back at the next present (the GPU is idle there, so the Map does not
// stall and cannot wedge the render thread).
struct PendingCbCopy
{
   com_ptr<ID3D11Buffer> buffer;
   UINT first = 0;
   UINT num = 0;
   UINT max_bytes = 0;
   const char* tag = "VCB";
   long draw = 0;
   int slot = 0;
};
static std::vector<PendingCbCopy> g_pending_cb_copies;
static FILE* g_cb_bytes_file = nullptr;

static void PassDumpView(FILE* file, const char* tag, ID3D11View* view, bool depth)
{
   fprintf(file, " %s=", tag);
   if (view == nullptr)
   {
      fprintf(file, "none");
      return;
   }

   com_ptr<ID3D11Resource> resource;
   view->GetResource(&resource);
   com_ptr<ID3D11Texture2D> texture;
   if (resource.get() == nullptr || FAILED(resource->QueryInterface(&texture)))
   {
      fprintf(file, "?");
      return;
   }

   D3D11_TEXTURE2D_DESC desc = {};
   texture->GetDesc(&desc);

   UINT mip_slice = 0;
   if (depth)
   {
      com_ptr<ID3D11DepthStencilView> dsv;
      if (SUCCEEDED(view->QueryInterface(&dsv)) && dsv.get() != nullptr)
      {
         D3D11_DEPTH_STENCIL_VIEW_DESC vd = {};
         dsv->GetDesc(&vd);
         if (vd.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D)
            mip_slice = vd.Texture2D.MipSlice;
      }
   }
   else
   {
      com_ptr<ID3D11RenderTargetView> rtv;
      if (SUCCEEDED(view->QueryInterface(&rtv)) && rtv.get() != nullptr)
      {
         D3D11_RENDER_TARGET_VIEW_DESC vd = {};
         rtv->GetDesc(&vd);
         if (vd.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D)
            mip_slice = vd.Texture2D.MipSlice;
      }
   }

   fprintf(file, "%ux%u/%s/mip%u-of-%u", desc.Width, desc.Height,
      DiagFmtName(desc.Format), mip_slice, desc.MipLevels);
}

static void PassDumpBegin()
{
   if (!SwitchOpen(&g_pass_dump_file, "passdump_out.txt", "w"))
      g_pass_dump_file = nullptr;
   g_pass_size_base = g_pass_size_count;
   g_cb_dump_keys.clear();
   g_cb_dump_count = 0;
   g_taa_cb_dumped = false;
   if (g_pass_dump_file == nullptr)
      return;
   fprintf(g_pass_dump_file, "FRAME graph=%ux%u scale=%.4f draws=%ld pass_size_calls=%ld shape=%ld\n",
      (unsigned)g_graph_width, (unsigned)g_graph_height, (double)s_view_scale,
      (long)g_frame_draw_index, (long)g_pass_size_count, (long)g_pass_size_shape);
}

static void PassDumpEnd()
{
   if (g_pass_dump_file == nullptr)
      return;

   LONG total = g_pass_size_count;
   LONG base = g_pass_size_base;
   // The graph is built once and cached, so most frames see no new calls at all: fall
   // back to showing the most recent ones instead of an empty list.
   const bool carried_over = (total == base);
   if (carried_over)
      base = (total > 8) ? (total - 8) : 0;
   if (total - base > kPassSizeRecs)
      base = total - kPassSizeRecs;

   fprintf(g_pass_dump_file, "PASS-SIZE new=%ld window=%ld..%ld%s shape=%ld rejected=%ld\n",
      (long)(total - g_pass_size_base), (long)base, (long)total,
      carried_over ? " (nothing new this frame)" : "",
      (long)g_pass_size_shape, (long)g_pass_size_rejected);

   HMODULE exe = GetModuleHandleW(nullptr);
   for (LONG i = base; i < total; ++i)
   {
      const PassSizeRec& rec = g_pass_size_recs[i % kPassSizeRecs];
      fprintf(g_pass_dump_file, "  P %3ld frame=%ld self=%p %ux%u raw=%d,%d,%d,%d arg3=%p from=+%llX\n",
         (long)(i - base), (long)rec.frame, rec.self, rec.width, rec.height,
         rec.raw[0], rec.raw[1], rec.raw[2], rec.raw[3], rec.arg3,
         (unsigned long long)((char*)rec.caller - (char*)exe));
   }

   fclose(g_pass_dump_file);
   g_pass_dump_file = nullptr;
   g_pass_dump_done = true;

   if (g_cb_bytes_file != nullptr)
   {
      fclose(g_cb_bytes_file);
      g_cb_bytes_file = nullptr;
   }
}

// ---------------------------------------------------------------------------
// Cost split probe.
//
// 15.6 ms of frame time that only drops 27% when pixel count drops 2.56x means a
// large part of the frame is not pixel bound. Measure the split before optimising
// anything:
//   submit = first draw entry -> last draw entry on the render thread, i.e. the
//            part that scales with draw count (engine + driver), not resolution
//   hook   = time spent inside our own OnDrawOrDispatch (must stay near zero,
//            otherwise the instrument is measuring itself)
//   frame  = present to present, already reported by PERF
// Two QueryPerformanceCounter calls per draw add ~0.2 ms per 5000 draw frame,
// which is visible in the numbers and has to be subtracted when reading them.
// ---------------------------------------------------------------------------
static LARGE_INTEGER g_cost_freq = {};
static LONGLONG g_cost_first_qpc = 0;
static LONGLONG g_cost_last_qpc = 0;
static LONGLONG g_cost_hook_qpc = 0;
static long g_cost_draws = 0;

struct DiagDrawTimer
{
   LARGE_INTEGER start;

   DiagDrawTimer()
   {
      if (g_cost_freq.QuadPart == 0)
         QueryPerformanceFrequency(&g_cost_freq);
      QueryPerformanceCounter(&start);
      if (g_cost_draws == 0)
         g_cost_first_qpc = start.QuadPart;
      g_cost_last_qpc = start.QuadPart;
      ++g_cost_draws;
   }

   ~DiagDrawTimer()
   {
      LARGE_INTEGER end = {};
      QueryPerformanceCounter(&end);
      g_cost_hook_qpc += end.QuadPart - start.QuadPart;
   }
};

// ---------------------------------------------------------------------------
// Buffer upload probe.
//
// The TAA replacement shader needs last frame's camera, which today is fetched with a
// blocking GPU -> CPU copy (4 ms per frame). If the engine pushes that constant buffer
// through an UpdateSubresource style call, ReShade hands us the CPU side bytes directly
// and the readback can disappear entirely; if it uses Map(DISCARD) instead, this route is
// closed. Count both and check whether the TAA pass' own buffer ever shows up.
// ---------------------------------------------------------------------------
static volatile LONG64 g_cam_cb_native = 0; // native ID3D11Buffer* of the TAA pass' slot 0
static volatile LONG g_cb_update_calls = 0;
static volatile LONG g_cb_update_hits = 0;
static volatile LONG g_cb_update_bytes = 0;
static volatile LONG g_cb_map_calls = 0;
static volatile LONG g_cb_map_hits = 0;

static void TrackBigBufferMap(uint64_t handle, void* data, uint64_t offset, uint64_t size);
static void TrackMappedBuffer(uint64_t handle, void* data, uint64_t offset, uint64_t size, bool write_discard = false);
static void PatchSceneCbUpdate(const void* data, uint64_t dest_offset, uint64_t size, uint64_t handle, float dx, float dy);

static bool ProbeUpdateBufferRegion(reshade::api::device* device, const void* data, reshade::api::resource dest, uint64_t dest_offset, uint64_t size)
{
   InterlockedIncrement(&g_cb_update_calls);

#if DEVELOPMENT || ENABLE_MATJIT_PATCH
   // Mode 8, second route: some constant buffers never go through Map at all.
   if (g_matjit_mode == 8 && data != nullptr && dest.handle != 0)
   {
      float dx = 0.0f, dy = 0.0f;
      if (ComputeMatJitDelta(&dx, &dy))
         PatchSceneCbUpdate(data, dest_offset, size, (uint64_t)dest.handle, dx, dy);
   }
#endif
   const LONG64 target = g_cam_cb_native;
   if (target != 0 && (LONG64)dest.handle == target)
   {
      InterlockedIncrement(&g_cb_update_hits);
      InterlockedExchangeAdd(&g_cb_update_bytes, (LONG)((size > 0x10000ull) ? 0x10000 : (LONG)size));
   }
   return false; // never skip the engine's own update
}

static void ProbeMapBufferRegion(reshade::api::device* device, reshade::api::resource resource, uint64_t offset, uint64_t size, reshade::api::map_access access, void** data)
{
   InterlockedIncrement(&g_cb_map_calls);
   const LONG64 target = g_cam_cb_native;
   if (target != 0 && (LONG64)resource.handle == target)
      InterlockedIncrement(&g_cb_map_hits);

#if DEVELOPMENT || ENABLE_MATJIT_PATCH
   // The event hands over size = UINT64_MAX ("whole buffer"), so the real size has to come
   // from the description, otherwise the scan below can never be bounded.
   UINT64 buffer_size = 0;
   if (resource.handle != 0)
   {
      D3D11_BUFFER_DESC desc = {};
      reinterpret_cast<ID3D11Buffer*>(resource.handle)->GetDesc(&desc);
      buffer_size = desc.ByteWidth;
   }
   TrackBigBufferMap(resource.handle, (data != nullptr) ? *data : nullptr, offset, buffer_size);
   // ReShade reports size = UINT64_MAX for "the whole buffer"; the offset is always real.
   uint64_t mapped_size = size;
   if (mapped_size == UINT64_MAX || mapped_size > buffer_size - offset)
      mapped_size = buffer_size - offset;
   const bool write_discard = (access == reshade::api::map_access::write_discard);
   TrackMappedBuffer(resource.handle, (data != nullptr) ? *data : nullptr, offset, mapped_size, write_discard);
#endif
}

// A2 probe: the engine uploads every draw's constants into a big pool with Map(DISCARD),
// so the CPU side is the only place where a "jitter the projection" patch can be applied
// without a GPU readback. These two callbacks only observe; nothing is modified yet.
#if DEVELOPMENT || ENABLE_MATJIT_PATCH
struct BigBufferMap
{
   uint64_t handle = 0;
   void* data = nullptr;
   uint64_t offset = 0;
   uint64_t size = 0;
   int maps = 0;
#if DEVELOPMENT
   bool scanned = false;
#endif
};
static BigBufferMap g_big_maps[8];
static int g_big_map_events = 0;
#if DEVELOPMENT
static volatile LONG g_matrix_scan_request = 0;
static volatile LONG g_matrix_scan_done = 0;
#endif

// One slot per buffer, always overwritten: a DISCARD map hands out a new pointer every
// time, so keeping the old one would leave a stale address behind and the scan would read
// freed memory. (That is exactly what crashed the first version of this probe.)
static void TrackBigBufferMap(uint64_t handle, void* data, uint64_t offset, uint64_t size)
{
   if (size < (256u << 10) || data == nullptr)
      return;
   for (int i = 0; i < 8; ++i)
   {
      if (g_big_maps[i].handle == handle)
      {
         g_big_maps[i].data = data;
         g_big_maps[i].offset = offset;
         g_big_maps[i].size = size;
         ++g_big_maps[i].maps;
         return;
      }
      if (g_big_maps[i].handle == 0)
      {
         g_big_maps[i].handle = handle;
         g_big_maps[i].data = data;
         g_big_maps[i].offset = offset;
         g_big_maps[i].size = size;
         g_big_maps[i].maps = 1;
         ++g_big_map_events;
         return;
      }
   }
}

// Looks for the "same 64 byte block repeated at a 512 byte stride" pattern: the engine
// writes one identical view/projection matrix in front of every draw of a pass, and b0
// advances by exactly 32 constants per draw, so the matrix shows up as a long run.
#if DEVELOPMENT
static void ScanForRepeatedMatrix(const BigBufferMap& map)
{
   const uint8_t* base = (const uint8_t*)map.data;
   if (base == nullptr || map.size < (2u << 20) || map.size > (32u << 20))
      return;

   FILE* f = nullptr;
   if (!SwitchOpen(&f, "matrix_scan.txt", "a"))
      return;

   fprintf(f, "BUFFER handle=%llX size=%llu offset=%llu maps=%d\n",
      (unsigned long long)map.handle, (unsigned long long)map.size,
      (unsigned long long)map.offset, map.maps);
   fflush(f); // Keep whatever was found if the scan trips over bad memory.

   const uint64_t stride = 512;
   int runs = 0;
   for (uint64_t p = 0; p + stride + 64 <= map.size && runs < 64; p += 16)
   {
      const float* a = (const float*)(base + p);
      if (a[0] == 0.0f && a[1] == 0.0f && a[2] == 0.0f && a[3] == 0.0f)
         continue;
      if (memcmp(base + p, base + p + stride, 64) != 0)
         continue;

      // Walk forward while the run continues, so one matrix is reported once.
      uint64_t run = 1;
      while (p + (run + 1) * stride + 64 <= map.size &&
         memcmp(base + p, base + p + run * stride, 64) == 0)
         ++run;

      fprintf(f, "RUN off=%llu copies=%llu value=", (unsigned long long)p, (unsigned long long)run);
      for (int i = 0; i < 16; ++i)
         fprintf(f, " % .5f", a[i]);
      fprintf(f, "\n");
      fflush(f);
      ++runs;
      p += run * stride;
   }
   fclose(f);
}
#endif
#endif // DEVELOPMENT
// A3 probe: a pixel offset written straight into the CPU copy of the camera matrix.
//
// The engine uploads every draw's b0 into the 4 MB Map(DISCARD) pool once per frame and the
// camera 4x4 sits at a handful of fixed offsets inside it (09-阶段四-A1-矩阵定位.md),
// repeated once per draw at a 512 byte stride. Editing the mapped copy at unmap time is
// free: no readback, no extra draw, no shader change.
//
// Which convention the matrix follows decides whether the offset belongs in the axis row
// (column vector, v_clip = M * v) or the axis column (row vector, v_clip = v * M).
// Binaries/matjit.txt picks one, so a wrong guess costs a file edit instead of a rebuild:
//     <mode> <px_x> <px_y>     0 = off, 1 = column vector, 2 = row vector
struct MatJitRun { uint32_t offset; uint16_t copies; };
static const MatJitRun kMatJitRuns[] = {
   { 0, 38 }, { 19712, 13 }, { 26624, 15 }, { 34560, 19 },
   { 44544, 16 }, { 52992, 141 }, { 125440, 13 }, { 132352, 5 },
};
constexpr int kMatJitRunCount = (int)(sizeof(kMatJitRuns) / sizeof(kMatJitRuns[0]));
constexpr int kMatJitMaxCopies = 141;
constexpr uint32_t kMatJitStride = 512;

// Value written last, per run and copy. A block that still matches it is already patched,
// and patching twice would shift by two pixels.
static float g_matjit_written[64][kMatJitMaxCopies][16];
static LONG g_matjit_cached_mode = 0;

// Five exact zeros plus a unit length w row: the measured signature. It survives a one
// pixel patch of a single axis, so untouched and already patched blocks both pass.
static bool IsCameraMatrix(const float* m)
{
   // Zeros of the measured matrix: indices 1, 4, 6, 9, 13 (not 8 -- that is the x of the
   // forward vector, see the value dump in the trace).
   if (m[1] != 0.0f || m[4] != 0.0f || m[6] != 0.0f || m[9] != 0.0f || m[13] != 0.0f)
      return false;
   const float sx = fabsf(m[0]);
   const float sy = fabsf(m[5]);
   if (sx < 0.2f || sx > 8.0f || sy < 0.2f || sy > 8.0f)
      return false;
   const float len = sqrtf(m[8] * m[8] + m[9] * m[9] + m[10] * m[10]);
   return len > 0.9f && len < 1.1f;
}

// Learned layout for the scene currently loaded: the offsets measured offline do not
// survive a scene change (the pool is packed per draw, so every scene shifts the runs).
constexpr int kMatJitMaxRuns = 64;
static MatJitRun g_matjit_learned[kMatJitMaxRuns];
static int g_matjit_learned_count = 0;

// Mode 3: walk the mapped pool once and record every run of identical camera matrices.
// Expensive (one pass over the pool), so it runs once per mode change and the patch modes
// reuse the result.
// Some passes store the matrix transposed (measured: every 256 bytes inside the same 512
// byte block, see the MATJIT proj lines in the trace). Both orientations are the same
// camera, so the patch works on a normalised copy and writes back in the original layout.
static bool NormaliseCameraMatrix(const float* m, float* out, bool* was_transposed)
{
   if (IsCameraMatrix(m))
   {
      memcpy(out, m, 64);
      *was_transposed = false;
      return true;
   }

   float t[16];
   for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c)
         t[r * 4 + c] = m[c * 4 + r];
   if (IsCameraMatrix(t))
   {
      memcpy(out, t, 64);
      *was_transposed = true;
      return true;
   }
   return false;
}

static void LearnCameraMatrixRuns(void* base, uint64_t size)
{
   g_matjit_learned_count = 0;
   DiagLogF("MATJIT learn start size=%llu", (unsigned long long)size);
   const uint8_t* bytes = (const uint8_t*)base;
   for (uint64_t off = 0; off + 64 <= size && g_matjit_learned_count < kMatJitMaxRuns; off += 16)
   {
      const float* m = (const float*)(bytes + off);
      float norm[16];
      bool transposed = false;
      if (!NormaliseCameraMatrix(m, norm, &transposed))
         continue;

      uint32_t copies = 1;
      while (copies < 512 && off + (uint64_t)(copies + 1) * kMatJitStride + 64 <= size &&
         memcmp(m, bytes + off + (uint64_t)copies * kMatJitStride, 64) == 0)
         ++copies;

      DiagLogF("MATJIT learned off=%llu copies=%u transposed=%d value=%.5f %.5f %.5f %.5f | %.5f %.5f %.5f %.5f | %.5f %.5f %.5f %.5f | %.5f %.5f %.5f %.5f",
         (unsigned long long)off, copies, (int)transposed,
         norm[0], norm[1], norm[2], norm[3], norm[4], norm[5], norm[6], norm[7],
         norm[8], norm[9], norm[10], norm[11], norm[12], norm[13], norm[14], norm[15]);

      g_matjit_learned[g_matjit_learned_count].offset = (uint32_t)off;
      // The patch table is bounded even when the run is longer: overflowing it corrupted
      // memory and crashed the game while a save was loading.
      g_matjit_learned[g_matjit_learned_count].copies =
         (uint16_t)((copies > (uint32_t)kMatJitMaxCopies) ? kMatJitMaxCopies : copies);
      ++g_matjit_learned_count;
      off += (uint64_t)copies * kMatJitStride;   // continue past the run
      off -= 16;
   }
   // Second sweep: any block that looks like a projection (its two axis scales differ by the
   // 16:9 aspect ratio). Today's scene yields runs above that carry no projection scale at
   // all, so this tells us whether the view/projection pair lives somewhere else entirely.
   int proj_hits = 0;
   int logged = 0;
   for (uint64_t off = 0; off + 64 <= size; off += 16)
   {
      const float* m = (const float*)(bytes + off);
      const float sx = fabsf(m[0]);
      const float sy = fabsf(m[5]);
      if (!(sx > 0.8f && sx < 3.0f && sy > 1.3f && sy < 6.0f))
         continue;
      const float ratio = sy / sx;
      if (ratio < 1.72f || ratio > 1.84f)
         continue;
      ++proj_hits;
      if (logged < 8)
      {
         ++logged;
         DiagLogF("MATJIT proj off=%llu value=%.5f %.5f %.5f %.5f | %.5f %.5f %.5f %.5f | %.5f %.5f %.5f %.5f | %.5f %.5f %.5f %.5f",
            (unsigned long long)off,
            m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7],
            m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
      }
   }

   DiagLogF("MATJIT learn done runs=%d proj_hits=%d", g_matjit_learned_count, proj_hits);
}

// Mode 7: no offset table at all. The pool is repacked every frame, so the learned offsets
// go stale within seconds; instead the first megabyte is walked and every camera matrix in
// it is patched in place. The direct mapped cache is what makes that idempotent: a block
// that still holds the value we wrote is skipped, a block the engine rewrote is patched.
constexpr uint32_t kMatJitScanLimit = 1u << 20;
constexpr int kMatJitCacheSlots = 1024;
struct MatJitCacheEntry { uint32_t off; float val[16]; };
static MatJitCacheEntry g_matjit_cache[kMatJitCacheSlots];

static void PatchScanInPlace(void* base, uint64_t size, float dx, float dy)
{
   const uint8_t* bytes = (const uint8_t*)base;
   const uint64_t end = (size < kMatJitScanLimit) ? size : kMatJitScanLimit;
   int found = 0;
   int patched = 0;
   for (uint64_t off = 0; off + 64 <= end; off += 16)
   {
      float* m = (float*)(bytes + off);
      if (m[1] != 0.0f || m[4] != 0.0f || m[6] != 0.0f)   // holds for both orientations
         continue;

      MatJitCacheEntry* slot = &g_matjit_cache[(off >> 4) & (kMatJitCacheSlots - 1)];
      if (slot->off == (uint32_t)off && memcmp(m, slot->val, 64) == 0)
         continue;                                        // already patched

      float norm[16];
      bool transposed = false;
      if (!NormaliseCameraMatrix(m, norm, &transposed))
         continue;
      ++found;

      float out[16];
      memcpy(out, norm, 64);
      out[0] += dx * norm[12]; out[1] += dx * norm[13]; out[2] += dx * norm[14]; out[3] += dx * norm[15];
      out[4] += dy * norm[12]; out[5] += dy * norm[13]; out[6] += dy * norm[14]; out[7] += dy * norm[15];
      if (transposed)
      {
         float back[16];
         for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c)
               back[r * 4 + c] = out[c * 4 + r];
         memcpy(out, back, 64);
      }
      memcpy(m, out, 64);
      slot->off = (uint32_t)off;
      memcpy(slot->val, out, 64);
      ++patched;
   }

   static int s_log_tick = 0;
   if ((++s_log_tick % 200) == 0)
      DiagLogF("MATJIT scan res=%ux%u limit=%llu found=%d patched=%d", (unsigned int)g_graph_width,
         (unsigned int)g_graph_height, (unsigned long long)end, found, patched);
}

static int PatchSceneCbBinding(void* base, uint64_t region_offset, uint64_t region_size, uint64_t handle, float dx, float dy);

static void ApplyCameraMatrixJitter(void* base, uint64_t size, uint64_t handle)
{
   const LONG mode = g_matjit_mode;
   if (mode == 0 || base == nullptr)
      return;

   // A learn run and a patch run must not overlap in the same buffer pass.
   if (mode != g_matjit_cached_mode)
   {
      memset(g_matjit_written, 0, sizeof(g_matjit_written));
      g_matjit_cached_mode = mode;
      if (mode == 3)
      {
         LearnCameraMatrixRuns(base, size);
         return;
      }
   }
   if (mode == 3)
      return;

   const unsigned int w = (g_graph_width > 0) ? (unsigned int)g_graph_width : 0;
   const unsigned int h = (g_graph_height > 0) ? (unsigned int)g_graph_height : 0;
   if (w == 0 || h == 0)
      return;

   // One pixel in clip space: the viewport maps [-1,1] onto w pixels.
   const float dx = 2.0f * g_matjit_px[0] / (float)w;
   const float dy = 2.0f * g_matjit_px[1] / (float)h;

   if (mode == 7)
   {
      PatchScanInPlace(base, size, dx, dy);
      return;
   }

   // Modes 8/9/10/13/15/16 are driven from ProbeUnmapBufferRegion or WrapRebindDraw, which know
   // the exact (handle, first) the scene VS binds; the blind pool scan must stay out of their
   // way or it patches hundreds of unrelated matrices on every unmap of every big buffer.
   if (mode == 8 || mode == 9 || mode == 10 || mode == 13 || mode == 15 || mode == 16 ||
      mode == 17 || mode == 18 || mode == 19 || mode == 20 || mode == 21 || mode == 22 ||
      mode == 23 || mode == 24 || mode == 25 || mode == 26 || mode == 27 || mode == 28 ||
      mode == 29 || mode == 30 || mode == 31 || mode == 32 || mode == 33 || mode == 34 ||
      mode == 35 || mode == 36 || mode == 37 || mode == 38 || mode >= 39)
      return;   // 39..46 are aliases of 38, so the blind scan has to stay out of their way too

   // Prefer the layout learned for the scene that is actually loaded; the offline table is
   // only a fallback for when nothing has been learned yet.
   const MatJitRun* runs = (g_matjit_learned_count > 0) ? g_matjit_learned : kMatJitRuns;
   int run_count = (g_matjit_learned_count > 0) ? g_matjit_learned_count : kMatJitRunCount;

   // Mode 4: only the biggest run, i.e. the one the main scene draws share. Patching every
   // learned run at once also hits shadow/reflection cameras, which hides the answer.
   int first_run = 0;
   if (mode == 4)
   {
      int best = 0;
      for (int r = 1; r < run_count; ++r)
         if (runs[r].copies > runs[best].copies)
            best = r;
      first_run = best;
      run_count = best + 1;
   }

   int found = 0;
   int patched = 0;
   for (int r = first_run; r < run_count; ++r)
   {
      const uint64_t run_base = runs[r].offset;
      int copies = runs[r].copies;
      if (copies > kMatJitMaxCopies)
         copies = kMatJitMaxCopies;
      if (run_base + (uint64_t)copies * kMatJitStride + 64 > size)
         continue;

      for (int c = 0; c < copies; ++c)
      {
         float* m = (float*)((uint8_t*)base + run_base + (uint64_t)c * kMatJitStride);
         float* written = g_matjit_written[r][c];
         if (memcmp(m, written, 64) == 0)
            continue;                // this block is already patched for this frame
         float norm[16];
         bool transposed = false;
         if (!NormaliseCameraMatrix(m, norm, &transposed))
            continue;
         ++found;

         float out[16];
         memcpy(out, norm, 64);
         // Modes 5/6 split the two orientations apart: only one of them drives the scene
         // vertex transform, the other one is a copy some later pass reads back.
         if ((mode == 5 && !transposed) || (mode == 6 && transposed))
            continue;

         if (mode != 2)
         {
            // v_clip = M * v: x is row 0, w is row 3.
            out[0] += dx * norm[12]; out[1] += dx * norm[13]; out[2] += dx * norm[14]; out[3] += dx * norm[15];
            out[4] += dy * norm[12]; out[5] += dy * norm[13]; out[6] += dy * norm[14]; out[7] += dy * norm[15];
         }
         else
         {
            // v_clip = v * M: x is column 0, w is column 3.
            out[0] += dx * norm[3]; out[4] += dx * norm[7]; out[8] += dx * norm[11]; out[12] += dx * norm[15];
            out[1] += dy * norm[3]; out[5] += dy * norm[7]; out[9] += dy * norm[11]; out[13] += dy * norm[15];
         }

         if (transposed)
         {
            float back[16];
            for (int r = 0; r < 4; ++r)
               for (int c = 0; c < 4; ++c)
                  back[r * 4 + c] = out[c * 4 + r];
            memcpy(out, back, 64);
         }
         memcpy(written, out, 64);
         memcpy(m, out, 64);
         ++patched;
      }
   }

   static int s_log_tick = 0;
   if ((++s_log_tick % 5000) == 0)
      DiagLogF("MATJIT mode=%ld px=%.3f %.3f res=%ux%u runs=%d found=%d patched=%d", (long)mode,
         g_matjit_px[0], g_matjit_px[1], w, h, run_count, found, patched);
}

// Mode 8: patch exactly the block the scene VS binds.
//
// Mode 7 patched every camera matrix it could find in the pool (up to 850 blocks per unmap)
// and the picture did not move, so the copies we were editing are not what the GPU reads.
// The draw hook is the only place that knows the truth: it sees the bound ID3D11Buffer* and
// the first constant, so first*16 is the byte offset the GPU will fetch. Patching there
// removes the guessing (and the per-frame layout instability) completely.
struct SceneCbBinding
{
   uint64_t handle = 0;
   uint32_t first = 0;
   uint32_t num = 0;
   int state = 0;              // 0 = nothing logged yet, 1 = hit logged, 2 = miss logged
   bool mapseen = false;       // the unmap hook ever handed us this buffer
   LONG patched_frame = -1;    // frame the shift was written in, so a repeat map is free
   uint8_t block[256] = {};    // mode 13: the bound constants, copied and shifted on our side
   bool captured = false;
   int main_pass = 0;          // mode 22: this block feeds the dominant scene render target
   int slot = 0;               // mode 25: which VS constant slot the draw bound it in
   uint64_t rt0 = 0;           // mode 25: first render target of that draw, i.e. its pass
   uint32_t cam_off = 0;       // mode 33/34: absolute offset of the camera found in this block
   int cam_found = 0;          // 0 = not searched yet this frame, 1 = camera here, 2 = none
   void* rebind_cb = nullptr;  // mode 13/16: our own constant buffer holding that copy
   uint32_t rebind_num = 0;    // mode 13/16: constant count currently uploaded in rebind_cb
   bool block_dirty = false;   // mode 13/16: copy changed, needs an upload on the right context
   float value[16] = {};       // what we wrote last, so a second patch does not double shift
   uint8_t p40_view = 0;       // mode 40: this window holds the TAA view matrix (cb 4..19)
   uint8_t p40_vp = 0;         // mode 40: this window holds the TAA view projection (cb 60..75)
   LONG p40_frame = -1;        // mode 40: frame the window was scored in, so it is scored once
   uint8_t has_dsv = 0;        // Build 110: pass binds a depth-stencil view (3D depth-tested scene pass)
};
// Was 512. Every run so far sat exactly at the cap, so "how many blocks does a frame really
// bind" was never measured: if the scene pass binds more than this, the camera blocks are
// dropped by the dedupe and the table fills up with object transforms instead - which is
// exactly the symptom A9 hit (512 binds, 0 of them a camera).
constexpr int kSceneBindMax = 2048;
static SceneCbBinding g_scene_binds[kSceneBindMax];
static int g_scene_bind_count = 0;
static LONG g_bind_dropped = 0;   // learns the table could not hold, to size kSceneBindMax
// The b0 query is issued from the draw hook, and this engine reaches that hook from several
// threads at once (measured in A8: four distinct thread ids inside one run, and the unmap hook
// runs on a different set). A single cached context is a use after free in that world: the
// thread that sees a different context next resets the com_ptr, and release drops the object
// while another thread is still calling through it. The symptom is exactly what A7 chased -
// an access violation reading address 0 inside this addon, from a thread that is in the middle
// of a query. One cache per thread is also all the caching this needs.
struct SceneBindContext
{
   ID3D11DeviceContext* ctx = nullptr;
   com_ptr<ID3D11DeviceContext1> ctx1;
};
static thread_local SceneBindContext g_scene_bind_ctx;

static bool IsPooledHandle(uint64_t handle)
{
   for (int i = 0; i < 8; ++i)
      if (g_big_maps[i].handle == handle)
         return true;
   return false;
}

// Every mapped buffer, not just the eight big pools: the scene VS b0 is a per pass buffer
// whose handle never shows up in g_big_maps (measured, see MATJIT bind ... pooled=0), and the
// only way to reach its bytes is the pointer the engine got from Map.
struct MappedBuf
{
   uint64_t handle = 0;
   void* data = nullptr;    // points at the start of the mapped region, not the buffer
   uint64_t offset = 0;     // where that region starts inside the buffer
   uint64_t size = 0;       // region length in bytes
   bool write_discard = false;
};
static constexpr int kTlMappedMax = 32;
static thread_local MappedBuf tl_mapped[kTlMappedMax] = {};
static LONG g_bind_unmap_events = 0;
static LONG g_bind_patch_count = 0;   // blocks actually written, to see the per unmap ratio

// Once every bind of a pool is stamped for the frame, the remaining ~9k maps of that pool
// in the same frame have nothing to do; this keeps the hook out of the 8 MB buffer entirely.
struct BindHandleProgress { uint64_t handle = 0; LONG frame = -1; LONG gen = -1; int total = 0; int written = 0; };
static thread_local BindHandleProgress g_bind_progress[8];
static volatile LONG g_bind_progress_gen = 0;

// The engine maps these pools per draw, not once per frame (measured: ~10k unmaps of a bind
// handle per frame), so the offset a bind points at is usually outside the mapped region.
// Patching only what the region covers turns 512 offset probes per unmap into one compare.
// 91: thread-local map table eliminates cross-thread pData overwrites when multiple D3D11
// deferred-context worker threads Map(DISCARD) the same dynamic CB handle concurrently.
static void TrackMappedBuffer(uint64_t handle, void* data, uint64_t offset, uint64_t size, bool write_discard)
{
   if (handle == 0 || size == 0)
      return;
   int free_slot = -1;
   for (int i = 0; i < kTlMappedMax; ++i)
   {
      if (tl_mapped[i].handle == handle)
      {
         tl_mapped[i].data = data;
         tl_mapped[i].offset = offset;
         tl_mapped[i].size = size;
         tl_mapped[i].write_discard = write_discard;
         return;
      }
      if ((tl_mapped[i].data == nullptr || tl_mapped[i].handle == 0) && free_slot < 0)
         free_slot = i;
   }
   // Table full: recycle the slot with the smallest size. A DISCARD map always
   // brings a fresh pointer so a stale entry can only cost us one frame.
   int slot = free_slot;
   if (slot < 0)
   {
      slot = 0;
      for (int i = 1; i < kTlMappedMax; ++i)
         if (tl_mapped[i].size < tl_mapped[slot].size)
            slot = i;
   }
   tl_mapped[slot].handle = handle;
   tl_mapped[slot].data = data;
   tl_mapped[slot].offset = offset;
   tl_mapped[slot].size = size;
   tl_mapped[slot].write_discard = write_discard;
}

// The per draw question "what does this draw bind as VS b0?" costs ~5 us to ask and is
// dominated by RSGetViewports (measured: mode 8 minus the viewport query is 13.6 ms instead
// of 37 ms). The answer is a property of the draw index, not of the frame: draw order is
// stable inside a scene (measured 4874 vs 4876 draws), and so is what each index binds. So it
// is learned by one full sweep and then only refreshed one slice at a time; in between, the
// draw hook does nothing at all. That was 25 ms of the 57 ms frame.
struct SceneDrawPlan
{
   uint64_t handle = 0;     // VS b0 this draw binds; 0 = it binds none
   uint64_t rt0 = 0;        // first render target, i.e. which pass this draw feeds
   uint32_t first = 0;
   uint32_t num = 0;
   uint8_t valid = 0;       // a sweep has filled this slot
   uint8_t scene = 0;       // the viewport was the frame graph size
   uint8_t has_dsv = 0;
   uint8_t with_b0 = 0;     // scene && handle != 0, so the hook needs no branch
};
constexpr int kScenePlanMax = 16384;         // ~4900 draws in a scene, ~6500 in a transition
constexpr int kScenePlanSlices = 32;         // a refresh covers the table in 32 slices
constexpr int kScenePlanRefreshPeriod = 128; // ... and one slice runs every 128 frames
constexpr int kScenePlanSliceWidth = kScenePlanMax / kScenePlanSlices;
static SceneDrawPlan g_scene_plan[kScenePlanMax];
static volatile LONG g_scene_plan_invalid = 1;   // 1 = re-sweep from scratch
static volatile LONG g_scene_plan_sweep = 0;     // 1 = the current frame is a full sweep
static LONG g_scene_plan_draws = 0;              // draws the last full sweep counted

// Appends one (handle, first) to the patch list unless it is already known.
static bool P42Selected(uint64_t rt);
static bool P42HasSelection(void);
static void AddSceneCbBinding(uint64_t handle, uint32_t first, uint32_t num, float vp_w, float vp_h,
   int slot = 0, uint64_t rt0 = 0, uint8_t has_dsv = 0)
{
   const int count = g_scene_bind_count;
   if (count >= kSceneBindMax)
   {
      ++g_bind_dropped;
      return;
   }
   for (int i = 0; i < count; ++i)
      if (g_scene_binds[i].handle == handle && g_scene_binds[i].first == first &&
         g_scene_binds[i].slot == slot)
      {
         if (rt0 != 0 && g_scene_binds[i].rt0 == 0)
            g_scene_binds[i].rt0 = rt0;
         else if (rt0 != 0 && P42HasSelection() && !P42Selected(g_scene_binds[i].rt0) && P42Selected(rt0))
            g_scene_binds[i].rt0 = rt0;
         if (has_dsv != 0)
            g_scene_binds[i].has_dsv = 1;
         return;
      }

   SceneCbBinding& bind = g_scene_binds[count];
   bind.handle = handle;
   bind.first = first;
   bind.num = num;
   bind.slot = slot;
   bind.rt0 = rt0;
   bind.has_dsv = has_dsv;
   bind.state = 0;
   bind.patched_frame = -1;
   bind.p40_frame = -1;
   bind.main_pass = 0;
   bind.captured = false;
   bind.block_dirty = false;
   bind.cam_found = 0;
   bind.cam_off = 0;
   memset(bind.value, 0, sizeof(bind.value));
   // Published last: the unmap hook walks this table while the draw hook grows it, and a slot
   // that is visible before it is filled hands the patch path a stale (first).
   g_scene_bind_count = count + 1;
   if (DiagBindLogWanted())
   {
      DiagLogF("MATJIT bind handle=%llX first=%u num=%u off=%llu pooled=%d vp=%.0fx%.0f",
         (unsigned long long)handle, first, num, (unsigned long long)first * 16ull,
         (int)IsPooledHandle(handle), vp_w, vp_h);
   }
}

static void ResetScenePlan()
{
   g_scene_bind_count = 0;
   g_bind_patch_count = 0;
   InterlockedIncrement(&g_bind_progress_gen);
   for (int i = 0; i < kScenePlanMax; ++i)
      g_scene_plan[i].valid = 0;
}

// Fills one plan slot: the viewport gate, the bound b0, and the render target the draw
// writes. Only the draws the sweep picked this frame reach it.
static void LearnSceneDrawPlan(ID3D11DeviceContext* ctx, LONG frame_draw_index)
{
   if (frame_draw_index < 0 || frame_draw_index >= kScenePlanMax)
      return;

   SceneDrawPlan& plan = g_scene_plan[frame_draw_index];
   plan.valid = 1;
   plan.scene = 0;
   plan.with_b0 = 0;
   plan.handle = 0;
   plan.first = 0;
   plan.num = 0;
   plan.rt0 = 0;
   plan.has_dsv = 0;
   if (g_graph_width <= 0 || g_graph_height <= 0)
      return;

   UINT vp_count = 1;
   D3D11_VIEWPORT vp = {};
   ctx->RSGetViewports(&vp_count, &vp);
   if (vp_count != 1 ||
      (unsigned int)vp.Width != (unsigned int)g_graph_width ||
      (unsigned int)vp.Height != (unsigned int)g_graph_height)
      return;
   plan.scene = 1;

   if (g_scene_bind_ctx.ctx != ctx)
   {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() == nullptr)
      return;

   ID3D11Buffer* cb = nullptr;
   UINT first = 0;
   UINT num = 0;
   g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, 1, &cb, &first, &num);
   if (cb == nullptr || num == 0)
      return;
   plan.handle = (uint64_t)(uintptr_t)cb;
   cb->Release();
   plan.first = first;
   plan.num = num;
   plan.with_b0 = 1;

   com_ptr<ID3D11RenderTargetView> rtv;
   com_ptr<ID3D11DepthStencilView> dsv;
   ctx->OMGetRenderTargets(1, &rtv, &dsv);
   plan.has_dsv = (dsv.get() != nullptr) ? 1 : 0;
   if (rtv.get() != nullptr)
   {
      com_ptr<ID3D11Resource> res;
      rtv->GetResource(&res);
      plan.rt0 = (uint64_t)(uintptr_t)res.get();
   }
   AddSceneCbBinding(plan.handle, plan.first, plan.num, vp.Width, vp.Height);
}

// Mode 24: the exact per draw query, used on the frame the block is patched in. This is what
// A4 did and it is the only configuration that ever moved the picture; the plan table cannot
// replace it because the same draw index does not bind the same block from one frame to the next.
constexpr int kBlkClassMax = 2048;
struct BlkClass
{
   uint64_t handle;
   uint32_t first;
   int32_t verdict;            // 0 = not classified yet, 1 = scene pass camera, -1 = ignore
};
static BlkClass g_blk_class[kBlkClassMax];
static LONG g_blk_class_frame[kBlkClassMax];   // frame the verdict was already applied in

static void ClearBlkClass()
{
   memset(g_blk_class, 0, sizeof(g_blk_class));
   memset(g_blk_class_frame, 0, sizeof(g_blk_class_frame));
}

static void LearnExactCbBindingNocache(ID3D11DeviceContext* ctx)
{
   if (g_graph_width <= 0 || g_graph_height <= 0)
      return;

   if (g_scene_bind_ctx.ctx != ctx)
   {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() == nullptr)
      return;

   UINT vp_count = 1;
   D3D11_VIEWPORT vp = {};
   ctx->RSGetViewports(&vp_count, &vp);
   if (vp_count != 1 ||
      (unsigned int)vp.Width != (unsigned int)g_graph_width ||
      (unsigned int)vp.Height != (unsigned int)g_graph_height)
      return;

   ID3D11Buffer* cb = nullptr;
   UINT first = 0;
   UINT num = 0;
   g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, 1, &cb, &first, &num);
   if (cb == nullptr || num == 0)
      return;
   cb->Release();
   AddSceneCbBinding((uint64_t)(uintptr_t)cb, first, num, vp.Width, vp.Height);
}

// Mode 25: "the camera is VS b0" has been an assumption since A4, and A9 measured a scene
// where only 102 of 1153 scene draws had a camera at b0[0] - and shifting those 102 moved
// nothing. Two explanations are still open: the camera lives in a different slot for this
// scene's passes, or first*16 is not where the camera sits inside the bound window. So ask
// all four vertex slots, remember the pass each bind feeds (rt0), and let the unmap side
// check the whole window instead of just its first 64 bytes.
static void LearnExactCbBindingSlots(ID3D11DeviceContext* ctx)
{
   if (g_graph_width <= 0 || g_graph_height <= 0)
      return;

   if (g_scene_bind_ctx.ctx != ctx)
   {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() == nullptr)
      return;

   UINT vp_count = 1;
   D3D11_VIEWPORT vp = {};
   ctx->RSGetViewports(&vp_count, &vp);
   if (vp_count != 1 ||
      (unsigned int)vp.Width != (unsigned int)g_graph_width ||
      (unsigned int)vp.Height != (unsigned int)g_graph_height)
      return;

   // Eight slots, not four: nothing so far rules out the camera sitting in a slot above 3, and
   // asking for eight in one call costs the same as asking for one.
   ID3D11Buffer* cbs[kSlotProbeMax] = {};
   UINT firsts[kSlotProbeMax] = {};
   UINT nums[kSlotProbeMax] = {};
   g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, kSlotProbeMax, cbs, firsts, nums);

   uint64_t rt0 = 0;
   uint8_t has_dsv = 0;
   {
      com_ptr<ID3D11RenderTargetView> rtv;
      com_ptr<ID3D11DepthStencilView> dsv;
      ctx->OMGetRenderTargets(1, &rtv, &dsv);
      if (rtv.get() != nullptr)
      {
         com_ptr<ID3D11Resource> res;
         rtv->GetResource(&res);
         rt0 = (uint64_t)(uintptr_t)res.get();
      }
      has_dsv = (dsv.get() != nullptr) ? 1 : 0;
   }

   for (int slot = 0; slot < kSlotProbeMax; ++slot)
   {
      ID3D11Buffer* cb = cbs[slot];
      if (cb == nullptr)
         continue;
      if (nums[slot] != 0 && (g_matjit_slot_filter < 0 || slot == g_matjit_slot_filter))
         AddSceneCbBinding((uint64_t)(uintptr_t)cb, firsts[slot], nums[slot], vp.Width, vp.Height,
            slot, rt0, has_dsv);
      cb->Release();
   }
}

static void LearnExactCbBinding(ID3D11DeviceContext* ctx, LONG frame)
{
   if (g_graph_width <= 0 || g_graph_height <= 0)
      return;

   if (g_scene_bind_ctx.ctx != ctx)
   {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() == nullptr)
      return;

   ID3D11Buffer* cb = nullptr;
   UINT first = 0;
   UINT num = 0;
   g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, 1, &cb, &first, &num);
   if (cb == nullptr || num == 0)
      return;
   cb->Release();

   const uint64_t handle = (uint64_t)(uintptr_t)cb;
   uint32_t slot = (uint32_t)(((handle >> 4) ^ (handle >> 13) ^ ((uint64_t)first * 2654435761ull)) %
      (uint64_t)kBlkClassMax);
   for (int probe = 0; probe < 32; ++probe, slot = (slot + 1) % (uint32_t)kBlkClassMax)
   {
      BlkClass& c = g_blk_class[slot];
      if (c.verdict != 0 && c.handle == handle && c.first == first)
      {
         if (c.verdict == 1 && g_blk_class_frame[slot] != frame)
         {
            g_blk_class_frame[slot] = frame;
            AddSceneCbBinding(handle, first, num, (float)g_graph_width, (float)g_graph_height);
         }
         return;
      }
      if (c.verdict == 0)
      {
         UINT vp_count = 1;
         D3D11_VIEWPORT vp = {};
         ctx->RSGetViewports(&vp_count, &vp);
         const bool scene = (vp_count == 1 &&
            (unsigned int)vp.Width == (unsigned int)g_graph_width &&
            (unsigned int)vp.Height == (unsigned int)g_graph_height);
         c.handle = handle;
         c.first = first;
         c.verdict = scene ? 1 : -1;
         if (scene)
         {
            g_blk_class_frame[slot] = frame;
            AddSceneCbBinding(handle, first, num, vp.Width, vp.Height);
         }
         return;
      }
   }
}

// True while this draw index is one the current frame is (re)learning.
static bool ScenePlanWants(LONG frame_draw_index)
{
   if (g_scene_plan_sweep != 0)
      return true;
   const LONG frame = g_pass_frame_id;
   if ((frame % kScenePlanRefreshPeriod) != 0)
      return false;
   const LONG slice = (frame / kScenePlanRefreshPeriod) % kScenePlanSlices;
   const LONG lo = slice * kScenePlanSliceWidth;
   return frame_draw_index >= lo && frame_draw_index < lo + kScenePlanSliceWidth;
}

// Plan report: how many scene draws bind a camera, which render targets they feed, and how
// many distinct blocks carry a depth buffer. The last number is the write budget a narrowed
// patch would have.
static void LogScenePlanStats()
{
   uint64_t rt_seen[8];
   uint64_t blk_handle[kSceneBindMax];
   uint32_t blk_first[kSceneBindMax];
   int rt_n = 0, blk_n = 0;
   int scene = 0, with_b0 = 0, with_rt = 0, b0_dsv = 0, b0_no_dsv = 0;

   for (int i = 0; i < kScenePlanMax; ++i)
   {
      const SceneDrawPlan& plan = g_scene_plan[i];
      if (!plan.valid || !plan.scene)
         continue;
      ++scene;
      if (!plan.with_b0)
         continue;
      ++with_b0;
      if (plan.has_dsv)
         ++b0_dsv;
      else
         ++b0_no_dsv;
      if (plan.rt0 != 0)
      {
         ++with_rt;
         bool known = false;
         for (int k = 0; k < rt_n; ++k)
            if (rt_seen[k] == plan.rt0)
               known = true;
         if (!known && rt_n < 8)
         {
            rt_seen[rt_n] = plan.rt0;
            DiagLogF("MATJIT plan rt[%d]=%llX", rt_n, (unsigned long long)plan.rt0);
            ++rt_n;
         }
      }
      if (plan.has_dsv && blk_n < kSceneBindMax)
      {
         bool known = false;
         for (int k = 0; k < blk_n; ++k)
            if (blk_handle[k] == plan.handle && blk_first[k] == plan.first)
               known = true;
         if (!known)
         {
            blk_handle[blk_n] = plan.handle;
            blk_first[blk_n] = plan.first;
            ++blk_n;
         }
      }
   }
   DiagLogF("MATJIT plan scene=%d b0=%d rt=%d rt_uniq=%d dsv_b0=%d nods_b0=%d dsv_blocks=%d binds=%d draws=%ld",
      scene, with_b0, with_rt, rt_n, b0_dsv, b0_no_dsv, blk_n, g_scene_bind_count,
      (long)g_scene_plan_draws);
}

// Mode 22: which of the bound blocks actually reach the screen. The plan records the render
// target of every scene draw, so the target that appears most often is taken as the colour
// pass and only the blocks that pass binds get shifted. Mode 15 shifted every camera block,
// which also moved the motion vector and shadow cameras and visibly damaged the frame.
static uint64_t g_main_rt0 = 0;

static void MarkMainPassBindings()
{
   uint64_t rt_seen[8] = {};
   int rt_count[8] = {};
   int rt_n = 0;
   for (int i = 0; i < kScenePlanMax; ++i)
   {
      const SceneDrawPlan& plan = g_scene_plan[i];
      if (!plan.valid || !plan.with_b0 || plan.rt0 == 0)
         continue;
      int slot = -1;
      for (int k = 0; k < rt_n; ++k)
         if (rt_seen[k] == plan.rt0)
            slot = k;
      if (slot < 0)
      {
         if (rt_n >= 8)
            continue;
         slot = rt_n++;
         rt_seen[slot] = plan.rt0;
      }
      ++rt_count[slot];
   }

   int best = -1;
   for (int k = 0; k < rt_n; ++k)
      if (best < 0 || rt_count[k] > rt_count[best])
         best = k;
   g_main_rt0 = (best >= 0) ? rt_seen[best] : 0;

   for (int i = 0; i < g_scene_bind_count; ++i)
      g_scene_binds[i].main_pass = 0;
   int marked = 0;
   if (g_main_rt0 != 0)
   {
      for (int i = 0; i < kScenePlanMax; ++i)
      {
         const SceneDrawPlan& plan = g_scene_plan[i];
         if (!plan.valid || !plan.with_b0 || plan.rt0 != g_main_rt0)
            continue;
         for (int b = 0; b < g_scene_bind_count; ++b)
            if (g_scene_binds[b].handle == plan.handle && g_scene_binds[b].first == plan.first)
            {
               if (!g_scene_binds[b].main_pass)
               {
                  g_scene_binds[b].main_pass = 1;
                  ++marked;
               }
               break;
            }
      }
   }
   DiagLogF("MATJIT mainpass rt=%llX draws=%d marked=%d binds=%d",
      (unsigned long long)g_main_rt0, (best >= 0) ? rt_count[best] : 0, marked, g_scene_bind_count);
}

// Frame boundary, called right before the draw counter is reset: decides when to re-sweep
// (scene change) and reports what the plan looks like, which is also the measurement needed
// to decide whether the writes can be narrowed down to the passes that reach the screen.
static void TickScenePlan()
{
   if (g_scene_plan_sweep == 1)
   {
      g_scene_plan_draws = g_frame_draw_index;
      g_scene_plan_sweep = 0;
      if (g_matjit_mode == 22 || g_matjit_mode == 23)
         MarkMainPassBindings();
   }
   else if (g_scene_plan_invalid != 0)
   {
      ResetScenePlan();
      g_scene_plan_sweep = 1;
      g_scene_plan_invalid = 0;
   }
   else if (g_scene_plan_draws > 0 && g_frame_draw_index > 0)
   {
      const LONG delta = (g_frame_draw_index > g_scene_plan_draws)
         ? (g_frame_draw_index - g_scene_plan_draws)
         : (g_scene_plan_draws - g_frame_draw_index);
      const LONG slack = (g_scene_plan_draws / 8 > 80) ? (g_scene_plan_draws / 8) : 80;
      if (delta > slack)
         g_scene_plan_invalid = 1;   // menus, transitions: the whole layout is different
   }

   if ((g_pass_frame_id % 120) == 60 && (g_matjit_mode == 8 || g_matjit_mode == 9 || g_matjit_mode == 10))
      LogScenePlanStats();
   if ((g_pass_frame_id % 60) == 20 && (g_matjit_mode == 22 || g_matjit_mode == 23))
      MarkMainPassBindings();
}

// Called from the draw hook for every draw of a frame until the table is full. Only draws
// whose viewport is the frame graph size are recorded; the shadow/character passes run at
// their own resolutions and would only waste slots.
static void RecordSceneCbBinding(ID3D11DeviceContext* ctx, LONG frame_draw_index)
{
   if (frame_draw_index == 0)
      g_scene_bind_count = 0;         // the layout is re-learned every frame
   if (g_scene_bind_count >= kSceneBindMax || g_graph_width <= 0 || g_graph_height <= 0)
      return;

   UINT vp_count = 1;
   D3D11_VIEWPORT vp = {};
   ctx->RSGetViewports(&vp_count, &vp);
   if (vp_count != 1 ||
      (unsigned int)vp.Width != (unsigned int)g_graph_width ||
      (unsigned int)vp.Height != (unsigned int)g_graph_height)
      return;

   if (g_scene_bind_ctx.ctx != ctx)
   {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() == nullptr)
      return;

   ID3D11Buffer* cb = nullptr;
   UINT first = 0;
   UINT num = 0;
   g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, 1, &cb, &first, &num);
   if (cb == nullptr)
      return;
   const uint64_t handle = (uint64_t)(uintptr_t)cb;
   cb->Release();
   if (num == 0)
      return;

   for (int i = 0; i < g_scene_bind_count; ++i)
      if (g_scene_binds[i].handle == handle && g_scene_binds[i].first == first)
         return;

   SceneCbBinding& bind = g_scene_binds[g_scene_bind_count++];
   bind.handle = handle;
   bind.first = first;
   bind.num = num;
   bind.state = 0;
   bind.patched_frame = -1;
   memset(bind.value, 0, sizeof(bind.value));
   DiagLogF("MATJIT bind handle=%llX first=%u num=%u off=%llu pooled=%d vp=%.0fx%.0f",
      (unsigned long long)handle, first, num, (unsigned long long)first * 16ull,
      (int)IsPooledHandle(handle), vp.Width, vp.Height);
}

// Writes a pixel shift into one 4x4 block, normalising the transposed orientation first.
// Returns false when the block is not a camera matrix at all, so the caller can say so.
static bool PatchCameraMatrixBlock(float* m, float dx, float dy, bool* was_transposed)
{
   float norm[16];
   bool transposed = false;
   if (!NormaliseCameraMatrix(m, norm, &transposed))
      return false;

   float out[16];
   memcpy(out, norm, 64);
   // v_clip = M * v: x is row 0, w is row 3.
   out[0] += dx * norm[12]; out[1] += dx * norm[13]; out[2] += dx * norm[14]; out[3] += dx * norm[15];
   out[4] += dy * norm[12]; out[5] += dy * norm[13]; out[6] += dy * norm[14]; out[7] += dy * norm[15];
   if (transposed)
   {
      float back[16];
      for (int r = 0; r < 4; ++r)
         for (int c = 0; c < 4; ++c)
            back[r * 4 + c] = out[c * 4 + r];
      memcpy(out, back, 64);
   }
   memcpy(m, out, 64);
   if (was_transposed != nullptr)
      *was_transposed = transposed;
   return true;
}

// Mode 12: what does it cost to ask every draw for its vertex b0? A delivery that rebinds a
// private constant buffer has to know, for every draw, whether it uses one of the pools, and
// that question is only answerable through VSGetConstantBuffers1. Measured before building it.
static LONG g_cb_query_draws = 0;
static LONG g_cb_query_hits = 0;
static void ProbeCbQueryCost(ID3D11DeviceContext* ctx)
{
   if (g_scene_bind_ctx.ctx != ctx)
   {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() == nullptr)
      return;

   ID3D11Buffer* cb = nullptr;
   UINT first = 0;
   UINT num = 0;
   g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, 1, &cb, &first, &num);
   ++g_cb_query_draws;
   if (cb != nullptr)
   {
      const uint64_t handle = (uint64_t)(uintptr_t)cb;
      cb->Release();
      for (int i = 0; i < g_scene_bind_count; ++i)
         if (g_scene_binds[i].handle == handle)
         {
            ++g_cb_query_hits;
            break;
         }
   }
}

// Mode 31: which draws the probe is not looking at. Every mode so far gates on "viewport equals
// the graph size", which silently drops every draw whose viewport is anything else - and if the
// scene pass is one of those, no amount of block matching can ever find its camera. This counts
// the viewports of a whole frame, and how many draws in each actually bind a vertex cb0.
constexpr int kVpHistMax = 24;
struct VpHistEntry { volatile LONG w, h, nvp, draws, with_b0; };
static VpHistEntry g_vp_hist[kVpHistMax];

static void ProbeViewportHistogram(ID3D11DeviceContext* ctx)
{
   UINT vp_count = 1;
   D3D11_VIEWPORT vp = {};
   ctx->RSGetViewports(&vp_count, &vp);
   const LONG w = (vp_count > 0) ? (LONG)vp.Width : -1;
   const LONG h = (vp_count > 0) ? (LONG)vp.Height : -1;

   bool with_b0 = false;
   if (g_scene_bind_ctx.ctx != ctx)
   {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() != nullptr)
   {
      ID3D11Buffer* cb = nullptr;
      UINT first = 0, num = 0;
      g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, 1, &cb, &first, &num);
      with_b0 = (cb != nullptr && num != 0);
      if (cb != nullptr)
         cb->Release();
   }

   for (int i = 0; i < kVpHistMax; ++i)
   {
      if (g_vp_hist[i].w == w && g_vp_hist[i].h == h)
      {
         InterlockedIncrement(&g_vp_hist[i].draws);
         if (with_b0)
            InterlockedIncrement(&g_vp_hist[i].with_b0);
         if ((LONG)vp_count > g_vp_hist[i].nvp)
            g_vp_hist[i].nvp = (LONG)vp_count;
         return;
      }
      if (g_vp_hist[i].w == 0)
      {
         if (InterlockedCompareExchange(&g_vp_hist[i].w, w, 0) == 0)
         {
            g_vp_hist[i].h = h;
            g_vp_hist[i].nvp = (LONG)vp_count;
            g_vp_hist[i].draws = 1;
            g_vp_hist[i].with_b0 = with_b0 ? 1 : 0;
            return;
         }
         --i;   // another thread took the slot this frame, look again
      }
   }
}

static void LogVpHistogram(void)
{
   for (int i = 0; i < kVpHistMax; ++i)
   {
      if (g_vp_hist[i].w == 0)
         continue;
      DiagLogF("MATJIT vp %ldx%ld draws=%ld b0=%ld nvp=%ld",
         (long)g_vp_hist[i].w, (long)g_vp_hist[i].h, (long)g_vp_hist[i].draws,
         (long)g_vp_hist[i].with_b0, (long)g_vp_hist[i].nvp);
      g_vp_hist[i].draws = 0;
      g_vp_hist[i].with_b0 = 0;
   }
   DiagLogF("MATJIT vp graph=%ldx%ld", (long)g_graph_width, (long)g_graph_height);
}

// Mode 15: patch on every map of the pool instead of only on the first one per frame. Whether
// the engine rewrites the pool after the first map is the open question; the writes are cheap
// now (measured ~3 us), so paying them per map is affordable if it is what makes the shift
// survive until the draw.
static bool g_patch_every_map = false;
static LONG g_patch_calls = 0;        // PatchSceneCbBinding runs, to see how often the frame reaches it
static LONG g_patch_resolved = 0;     // blocks settled (written, or known not to be a camera)
static LONG g_patch_written = 0;      // blocks actually written

static int PatchSceneCbBinding(void* base, uint64_t region_offset, uint64_t region_size, uint64_t handle, float dx, float dy)
{
   const LONG frame = g_pass_frame_id;
   int resolved = 0;                    // settled this frame, patched or known not a camera
   ++g_patch_calls;
   for (int i = 0; i < g_scene_bind_count; ++i)
   {
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle)
         continue;
      // The engine maps this pool about twice per draw, so the same block shows up ~19 times
      // per frame. Skipping on the frame stamp keeps that from turning into 19 cache cold
      // reads of an 8 MB buffer per block per frame.
      if (!g_patch_every_map && bind.patched_frame == frame)
         continue;

      // Mode 22 narrows mode 15 to the passes that reach the screen: shifting every camera
      // block also shifted the motion vector and shadow cameras, which is what damaged the
      // picture. main_pass is recomputed from the plan's render targets.
      if ((g_matjit_mode == 22 || g_matjit_mode == 23) && bind.main_pass != 1)
         continue;

      const uint64_t off = (uint64_t)bind.first * 16ull;
      if (off < region_offset || off + 64 > region_offset + region_size)
         continue;                     // this map does not cover the bound slot

      float* m = (float*)((uint8_t*)base + (off - region_offset));
      if (bind.state == 1 && memcmp(m, bind.value, 64) == 0)
      {
         bind.patched_frame = frame;   // still holds our own value, do not shift twice
         ++resolved;
         continue;
      }

      bool transposed = false;
      g_diag_phase.stage = 2;
      g_diag_phase.frame = frame;
      g_diag_phase.first = (LONG)bind.first;
      g_diag_phase.handle_lo = (LONG)(handle & 0xffffffffull);
      if (!PatchCameraMatrixBlock(m, dx, dy, &transposed))
      {
         bind.patched_frame = frame;   // not a camera block; no point re-reading it
         ++resolved;
         if (bind.state == 0)
         {
            bind.state = 2;
            // A9: the scene pass reports 1153 bound blocks and only ~100 pass the camera test,
            // and shifting those does not move the picture. So the open question is what the
            // rejected blocks actually hold. A handful of full dumps answers it without
            // another build: a real camera shows up as an orthonormal 3x3 with a zero fourth
            // row (or column), an object transform as a scale/shear with no such structure.
            static int s_miss_dump_left = 40;
            if (s_miss_dump_left > 0)
            {
               --s_miss_dump_left;
               DiagLogF("MATJIT missdump off=%llu first=%u num=%u m=%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f",
                  (unsigned long long)off, bind.first, bind.num,
                  m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7],
                  m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
            }
            else if (DiagBindLogWanted())
               DiagLogF("MATJIT bind miss off=%llu first=%u head=%.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f",
                  (unsigned long long)off, bind.first,
                  m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7]);
         }
         continue;
      }
      if (g_matjit_mode == 10)      // 10 = exercise the reads, never write back
      {
         memcpy(bind.value, m, 64);
         bind.patched_frame = frame;
         ++resolved;
         continue;
      }
      memcpy(bind.value, m, 64);
      bind.patched_frame = frame;
      ++resolved;
      ++g_bind_patch_count;
      ++g_patch_written;

      if (bind.state != 1)
      {
         bind.state = 1;
         if (DiagBindLogWanted())
            DiagLogF("MATJIT bind hit off=%llu first=%u transposed=%d px=%.3f %.3f",
               (unsigned long long)off, bind.first, (int)transposed, dx, dy);
      }
   }
   g_diag_phase.stage = 0;
   g_patch_resolved += resolved;
   return resolved;
}

// Mode 25: read only, never write. For every bind of the frame it walks the whole bound
// window ([first*16, (first+num)*16) in 16 byte steps) and looks for a camera matrix anywhere
// inside it, which separates the two remaining explanations for A9: "the camera is at b0[0]
// but in a slot other than 0" from "first*16 is not where the camera sits in the window".
// The results are grouped by slot and by the render target the draw fed, so a camera that
// only feeds an offscreen pass is visible as such.
struct SlotProbe
{
   volatile LONG binds = 0;
   volatile LONG d0 = 0;      // camera exactly at first*16, the offset A4 patched
   volatile LONG dk = 0;      // camera somewhere else inside the window
   volatile LONG dsum = 0;    // sum of the found constant offsets, so a fixed shift shows up
   volatile LONG none = 0;    // no camera anywhere inside the window
   volatile LONG oob = 0;     // window not covered by this map, so no bytes were read
};
static SlotProbe g_slot_probe[kSlotProbeMax];
struct ProbeRt { volatile LONG64 rt; volatile LONG binds; volatile LONG cams; };
static ProbeRt g_probe_rt[8];
static LONG g_probe_binds = 0;

static void NoteProbeRt(uint64_t rt, bool camera)
{
   if (rt == 0)
      return;
   for (int i = 0; i < 8; ++i)
      if (InterlockedCompareExchange64(&g_probe_rt[i].rt, 0, 0) == (LONG64)rt)
      {
         InterlockedIncrement(camera ? &g_probe_rt[i].cams : &g_probe_rt[i].binds);
         return;
      }
   for (int i = 0; i < 8; ++i)
      if (InterlockedCompareExchange64(&g_probe_rt[i].rt, (LONG64)rt, 0) == 0)
      {
         InterlockedIncrement(camera ? &g_probe_rt[i].cams : &g_probe_rt[i].binds);
         return;
      }
}

static int ProbeSceneCbWindow(void* base, uint64_t region_offset, uint64_t region_size, uint64_t handle)
{
   const uint8_t* bytes = (const uint8_t*)base;
   const LONG frame = g_pass_frame_id;
   int probed = 0;
   for (int i = 0; i < g_scene_bind_count; ++i)
   {
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle)
         continue;
      if (bind.patched_frame == frame)
         continue;               // one read of the block per frame is enough
      bind.patched_frame = frame;
      ++probed;

      const int slot = (bind.slot >= 0 && bind.slot < kSlotProbeMax) ? bind.slot : 0;
      SlotProbe& st = g_slot_probe[slot];
      InterlockedIncrement(&st.binds);
      InterlockedIncrement(&g_probe_binds);

      const uint64_t off = (uint64_t)bind.first * 16ull;
      uint32_t count = (bind.num > 0) ? bind.num : 1u;
      if (count > 64u)            // 1 KB is more than any block this engine binds
         count = 64u;
      const uint64_t end = off + (uint64_t)count * 16ull;
      if (off < region_offset || end > region_offset + region_size)
      {
         InterlockedIncrement(&st.oob);
         NoteProbeRt(bind.rt0, false);
         continue;
      }

      int delta = -1;
      for (uint32_t k = 0; k < count; ++k)
      {
         float norm[16];
         bool transposed = false;
         if (NormaliseCameraMatrix((const float*)(bytes + (off - region_offset) + (uint64_t)k * 16ull),
            norm, &transposed))
         {
            delta = (int)k;
            break;
         }
      }

      // Once per bind, log what was found: the offset delta matters, the handle and the rt
      // identify the pass. Bounded by the shared bind budget so the log cannot flood.
      if (DiagBindLogWanted())
         DiagLogF("MATJIT probe bind slot=%d first=%u num=%u off=%llu rs=%llu delta=%d rt=%llX handle=%llX",
            slot, bind.first, bind.num, (unsigned long long)off,
            (unsigned long long)region_size, delta, (unsigned long long)bind.rt0,
            (unsigned long long)handle);

      if (delta == 0)
      {
         InterlockedIncrement(&st.d0);
         InterlockedIncrement(&st.dsum);
      }
      else if (delta > 0)
      {
         InterlockedIncrement(&st.dk);
         InterlockedAdd(&st.dsum, (LONG)delta);
      }
      else
         InterlockedIncrement(&st.none);
      NoteProbeRt(bind.rt0, delta >= 0);
   }
   return probed;
}

// Mode 28: patch wherever the camera actually is inside the bound window. Mode 26 settled one
// thing: the slot whose camera sits at the window start (slot 1, ~54% of the scene binds) is
// not the one the visible frame is drawn from - writing all of them leaves shiftest at dx=+0.
// The remaining candidate is the slot 0 pool, where the same scan does find a camera, but at a
// constant offset that varies per draw (mean ~+4.7). So walk the window and write at the offset
// the scan found instead of assuming first*16.
static int PatchSceneCbScanWindow(void* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, float dx, float dy)
{
   uint8_t* bytes = (uint8_t*)base;
   const LONG frame = g_pass_frame_id;
   int written = 0;
   for (int i = 0; i < g_scene_bind_count; ++i)
   {
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle)
         continue;

      const uint64_t off = (uint64_t)bind.first * 16ull;
      uint32_t count = (bind.num > 0) ? bind.num : 1u;
      if (count > 64u)
         count = 64u;
      const uint64_t end = off + (uint64_t)count * 16ull;
      if (off < region_offset || end > region_offset + region_size)
         continue;

      for (uint32_t k = 0; k < count; ++k)
      {
         float* m = (float*)(bytes + (off - region_offset) + (uint64_t)k * 16ull);
         // No per frame guard: this runs on every map of the handle, which is what makes the
         // shift survive an engine that rewrites the block before each draw. Patching twice is
         // prevented by the value itself - a block that still holds what we wrote is left alone.
         if (bind.state == 1 && memcmp(m, bind.value, 64) == 0)
            break;
         bool transposed = false;
         g_diag_phase.stage = 2;
         g_diag_phase.frame = frame;
         g_diag_phase.first = (LONG)(bind.first + k);
         g_diag_phase.handle_lo = (LONG)(handle & 0xffffffffull);
         if (!PatchCameraMatrixBlock(m, dx, dy, &transposed))
            continue;
         g_diag_phase.stage = 0;
         memcpy(bind.value, m, 64);
         bind.state = 1;
         ++written;
         ++g_patch_written;
         if (DiagBindLogWanted())
            DiagLogF("MATJIT scan hit slot=%d first=%u k=%u off=%llu transposed=%d rt=%llX",
               bind.slot, bind.first, k, (unsigned long long)(off + (uint64_t)k * 16ull),
               (int)transposed, (unsigned long long)bind.rt0);
         break;
      }
      g_diag_phase.stage = 0;
   }
   return written;
}

// Mode 29: stop guessing which pass a camera block belongs to and compare it to the camera
// the TAA pass itself uses (g_taa_cam, read back from its PS cb0). Every block that looks like
// a matrix is scored against it in both orientations; the best score of the frame says whether
// the main camera is inside any vertex constant buffer at all. Blocks that match are patched,
// so a match would also be the fix.
static float MatrixMatchScore(const float* a, const float* b)
{
   float direct = 0.0f;
   float transposed = 0.0f;
   for (int i = 0; i < 16; ++i)
   {
      const float scale = (fabsf(b[i]) > 1.0f) ? fabsf(b[i]) : 1.0f;
      const float d0 = fabsf(a[i] - b[i]) / scale;
      if (d0 > direct)
         direct = d0;
      const float d1 = fabsf(a[i] - b[(i % 4) * 4 + (i / 4)]) / scale;
      if (d1 > transposed)
         transposed = d1;
   }
   return (direct < transposed) ? direct : transposed;
}

static void NoteMatchScore(float score, int slot, uint32_t first, uint32_t k)
{
   const LONG v = (LONG)(score * 1000000.0f);
   for (;;)
   {
      const LONG cur = g_match_best_micro;
      if (v >= cur)
         return;
      if (InterlockedCompareExchange(&g_match_best_micro, v, cur) == cur)
      {
         // Best effort locator: a race can only point at another equally good block.
         g_match_best_slot = slot;
         g_match_best_first = (LONG)first;
         g_match_best_k = (LONG)k;
         return;
      }
   }
}

// Mode 30: the same idea as 29, but view vs view projection cannot be compared element by
// element - a projection matrix scales the rotation rows by 1/tan(fov/2) and 1/aspect, so the
// numbers differ even when the camera is the same. Comparing row normalised rotation parts
// survives that (and the transposed storage), which is what decides "is this the camera the
// final frame is drawn with".
static float RowNormalised3x3Score(const float* a, const float* b, bool transpose_b)
{
   float worst = 0.0f;
   for (int r = 0; r < 3; ++r)
   {
      float av[3] = { a[r * 4 + 0], a[r * 4 + 1], a[r * 4 + 2] };
      float bv[3];
      for (int c = 0; c < 3; ++c)
         bv[c] = transpose_b ? b[c * 4 + r] : b[r * 4 + c];
      const float al = sqrtf(av[0] * av[0] + av[1] * av[1] + av[2] * av[2]);
      const float bl = sqrtf(bv[0] * bv[0] + bv[1] * bv[1] + bv[2] * bv[2]);
      if (al < 1e-6f || bl < 1e-6f)
         return 1.0f;
      const float dot = (av[0] * bv[0] + av[1] * bv[1] + av[2] * bv[2]) / (al * bl);
      const float bad = 1.0f - fabsf(dot);
      if (bad > worst)
         worst = bad;
   }
   return worst;
}

static float MatrixRotationScore(const float* a, const float* b)
{
   const float s0 = RowNormalised3x3Score(a, b, false);
   const float s1 = RowNormalised3x3Score(a, b, true);
   return (s0 < s1) ? s0 : s1;
}

static LONG g_rot_blocks = 0;
static LONG g_rot_hits = 0;
static LONG g_rot_written = 0;
static volatile LONG g_rot_best_micro = 1000000000;
static float g_rot_dump_a[16] = {};
static float g_rot_dump_b[16] = {};
static volatile LONG g_rot_dump_ready = 0;

static int PatchSceneCbRotationWindow(void* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, float dx, float dy)
{
   if (g_taa_cam_valid == 0)
      return 0;
   uint8_t* bytes = (uint8_t*)base;
   int written = 0;
   for (int i = 0; i < g_scene_bind_count; ++i)
   {
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle)
         continue;

      const uint64_t off = (uint64_t)bind.first * 16ull;
      uint32_t count = (bind.num > 0) ? bind.num : 1u;
      if (count > 64u)
         count = 64u;
      const uint64_t end = off + (uint64_t)count * 16ull;
      if (off < region_offset || end > region_offset + region_size)
         continue;

      for (uint32_t k = 0; k < count; ++k)
      {
         float norm[16];
         bool transposed = false;
         float* m = (float*)(bytes + (off - region_offset) + (uint64_t)k * 16ull);
         if (!NormaliseCameraMatrix(m, norm, &transposed))
            continue;
         const float score = MatrixRotationScore(norm, g_taa_cam);
         InterlockedIncrement(&g_rot_blocks);

         const LONG micro = (LONG)(score * 1000000.0f);
         if (micro < g_rot_best_micro)
         {
            if (InterlockedCompareExchange(&g_rot_best_micro, micro, g_rot_best_micro) == micro)
            {
               if (g_rot_dump_ready == 0)
               {
                  memcpy(g_rot_dump_a, norm, 64);
                  memcpy(g_rot_dump_b, g_taa_cam, 64);
                  InterlockedExchange(&g_rot_dump_ready, 1);
               }
            }
         }

         if (score > 0.01f)
            continue;
         InterlockedIncrement(&g_rot_hits);
         if (bind.state == 1 && memcmp(m, bind.value, 64) == 0)
            break;
         if (!PatchCameraMatrixBlock(m, dx, dy, nullptr))
            break;
         memcpy(bind.value, m, 64);
         bind.state = 1;
         ++written;
         ++g_rot_written;
         if (DiagBindLogWanted())
            DiagLogF("MATJIT rot slot=%d first=%u k=%u off=%llu score=%.6f rt=%llX",
               bind.slot, bind.first, k, (unsigned long long)(off + (uint64_t)k * 16ull),
               score, (unsigned long long)bind.rt0);
         break;
      }
   }
   return written;
}

static void LogRotationProbe(void)
{
   DiagLogF("MATJIT rot best=%ld.%06ld blocks=%ld hits=%ld wrote=%ld",
      (long)(g_rot_best_micro / 1000000), (long)(g_rot_best_micro % 1000000),
      (long)g_rot_blocks, (long)g_rot_hits, (long)g_rot_written);
   if (g_taa_cam_valid != 0)
   {
      DiagLogF("MATJIT cam taa=%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f",
         g_taa_cam[0], g_taa_cam[1], g_taa_cam[2], g_taa_cam[3],
         g_taa_cam[4], g_taa_cam[5], g_taa_cam[6], g_taa_cam[7],
         g_taa_cam[8], g_taa_cam[9], g_taa_cam[10], g_taa_cam[11],
         g_taa_cam[12], g_taa_cam[13], g_taa_cam[14], g_taa_cam[15]);
      DiagLogF("MATJIT cam blk=%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f",
         g_rot_dump_a[0], g_rot_dump_a[1], g_rot_dump_a[2], g_rot_dump_a[3],
         g_rot_dump_a[4], g_rot_dump_a[5], g_rot_dump_a[6], g_rot_dump_a[7],
         g_rot_dump_a[8], g_rot_dump_a[9], g_rot_dump_a[10], g_rot_dump_a[11],
         g_rot_dump_a[12], g_rot_dump_a[13], g_rot_dump_a[14], g_rot_dump_a[15]);
      InterlockedExchange(&g_rot_dump_ready, 0);
   }
   g_rot_best_micro = 1000000000;
   g_rot_blocks = 0;
   g_rot_hits = 0;
   g_rot_written = 0;
}

// Mode 33: the detector was wrong, not the blocks. IsCameraMatrix was written from a dump of a
// different scene and demands zeros at 1/4/6/9/13; the camera this scene actually uses (read
// back from the TAA pass) has its basis in rows 1..3 and its position in row 0, so that test
// rejects the real camera and accepts other matrices that happen to fit the zero pattern. The
// replacement is structural: a matrix that carries a camera has three orthonormal 3-vectors and
// one translation vector, in rows or in columns. On top of that the basis has to agree with the
// camera the TAA pass used, so "an object transform with a clean basis" cannot pass.
static bool IsAffineCameraV2(const float* m, bool* transposed_out)
{
   for (int transpose = 0; transpose < 2; ++transpose)
   {
      float v[4][3];
      for (int r = 0; r < 4; ++r)
         for (int c = 0; c < 3; ++c)
            v[r][c] = transpose ? m[c * 4 + r] : m[r * 4 + c];

      float len[4];
      for (int r = 0; r < 4; ++r)
         len[r] = sqrtf(v[r][0] * v[r][0] + v[r][1] * v[r][1] + v[r][2] * v[r][2]);

      for (int t = 0; t < 4; ++t)
      {
         if (len[t] < 0.05f || len[t] > 1e6f)
            continue;                     // the translation row/column must be somewhere else
         int axis[3];
         int n = 0;
         bool unit = true;
         for (int r = 0; r < 4; ++r)
         {
            if (r == t)
               continue;
            if (len[r] < 0.7f || len[r] > 1.4f)
            {
               unit = false;
               break;
            }
            axis[n++] = r;
         }
         if (!unit)
            continue;
         bool ortho = true;
         for (int a = 0; a < 3 && ortho; ++a)
            for (int b = a + 1; b < 3 && ortho; ++b)
            {
               const float dot = (v[axis[a]][0] * v[axis[b]][0] + v[axis[a]][1] * v[axis[b]][1] +
                  v[axis[a]][2] * v[axis[b]][2]) / (len[axis[a]] * len[axis[b]]);
               if (fabsf(dot) > 0.02f)
                  ortho = false;
            }
         if (!ortho)
            continue;
         if (transposed_out != nullptr)
            *transposed_out = (transpose != 0);
         return true;
      }
   }
   return false;
}

// How well the three unit vectors of a block agree with those of the reference camera, ignoring
// order and sign (a transposed or permuted copy is still the same camera).
static float CameraBasisSimilarity(const float* m, const float* reference)
{
   float a[4][3], b[4][3];
   float alen[4], blen[4];
   for (int r = 0; r < 4; ++r)
   {
      for (int c = 0; c < 3; ++c)
      {
         a[r][c] = m[r * 4 + c];
         b[r][c] = reference[r * 4 + c];
      }
      alen[r] = sqrtf(a[r][0] * a[r][0] + a[r][1] * a[r][1] + a[r][2] * a[r][2]);
      blen[r] = sqrtf(b[r][0] * b[r][0] + b[r][1] * b[r][1] + b[r][2] * b[r][2]);
   }

   const int max_vec = 8;
   float av[max_vec][3], bv[max_vec][3];
   int an = 0, bn = 0;
   for (int r = 0; r < 4; ++r)
   {
      if (alen[r] > 0.7f && alen[r] < 1.4f && an < max_vec)
      {
         for (int c = 0; c < 3; ++c)
            av[an][c] = a[r][c] / alen[r];
         ++an;
      }
      if (blen[r] > 0.7f && blen[r] < 1.4f && bn < max_vec)
      {
         for (int c = 0; c < 3; ++c)
            bv[bn][c] = b[r][c] / blen[r];
         ++bn;
      }
   }
   if (an < 3 || bn < 3)
      return 1.0f;

   float worst = 0.0f;
   for (int i = 0; i < 3; ++i)
   {
      float best = 0.0f;
      for (int j = 0; j < bn; ++j)
      {
         const float dot = fabsf(av[i][0] * bv[j][0] + av[i][1] * bv[j][1] + av[i][2] * bv[j][2]);
         if (dot > best)
            best = dot;
      }
      if (1.0f - best > worst)
         worst = 1.0f - best;
   }
   return worst;
}

// The shift math only works on one layout (basis rows 0..2, translation row 3, column vector
// convention), so the block is rotated into that layout, shifted, and rotated back.
static bool PatchCameraMatrixBlockV2(float* m, float dx, float dy, bool* was_transposed)
{
   bool transposed = false;
   if (!IsAffineCameraV2(m, &transposed))
      return false;

   float src[16];
   for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c)
         src[r * 4 + c] = transposed ? m[c * 4 + r] : m[r * 4 + c];

   float len[4];
   for (int r = 0; r < 4; ++r)
      len[r] = sqrtf(src[r * 4 + 0] * src[r * 4 + 0] + src[r * 4 + 1] * src[r * 4 + 1] +
         src[r * 4 + 2] * src[r * 4 + 2]);
   int t = 3;
   for (int r = 0; r < 4; ++r)
      if (!(len[r] > 0.7f && len[r] < 1.4f))
      {
         t = r;
         break;
      }

   // rotation: move row t to the last position, pushing the ones below it up
   float rot[16];
   for (int r = 0; r < 4; ++r)
   {
      const int from = (r < t) ? r : ((r == 3) ? t : r + 1);
      memcpy(&rot[r * 4], &src[from * 4], 16);
   }

   float out[16];
   memcpy(out, rot, 64);
   for (int c = 0; c < 4; ++c)
   {
      out[0 * 4 + c] += dx * rot[12 + c];
      out[4 + c] += dy * rot[12 + c];
   }

   // inverse rotation, then back to the storage orientation
   float back[16];
   for (int r = 0; r < 4; ++r)
   {
      const int to = (r < t) ? r : ((r == 3) ? t : r + 1);
      memcpy(&back[to * 4], &out[r * 4], 16);
   }
   for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c)
         m[r * 4 + c] = transposed ? back[c * 4 + r] : back[r * 4 + c];
   if (was_transposed != nullptr)
      *was_transposed = transposed;
   return true;
}

// The basis alone still lets object matrices through: a character facing the camera has the
// same three axes, which is what mode 34 corrupted (its skinning broke, the street did not
// move). The camera is also *at* the camera's position, so the translation row has to agree
// with the TAA camera's too - object transforms sit wherever their object is.
static bool MatrixTranslation(const float* m, float* out)
{
   for (int r = 0; r < 4; ++r)
   {
      const float len = sqrtf(m[r * 4 + 0] * m[r * 4 + 0] + m[r * 4 + 1] * m[r * 4 + 1] +
         m[r * 4 + 2] * m[r * 4 + 2]);
      if (len > 0.7f && len < 1.4f)
         continue;                     // this one is a basis row
      out[0] = m[r * 4 + 0];
      out[1] = m[r * 4 + 1];
      out[2] = m[r * 4 + 2];
      return true;
   }
   return false;
}

static bool TranslationMatchesCamera(const float* m)
{
   float a[3], b[3];
   if (!MatrixTranslation(m, a) || !MatrixTranslation(g_taa_cam, b))
      return false;
   return (fabsf(a[0] - b[0]) + fabsf(a[1] - b[1]) + fabsf(a[2] - b[2])) < 1.5f;
}

// Mode 36: identify a block instead of guessing. Every 4x4 window of the TAA constant buffer is
// a reference; the block is scored against all of them in both orientations, so the answer is
// "this block is cb window N", which says exactly what it is (view, view projection, previous
// view projection, ...) and whether the visible geometry reads it.
static float g_ref_best = 1e9f;
static volatile LONG g_ref_best_window = -1;
static volatile LONG g_ref_best_transposed = 0;
static LONG g_ref_blocks = 0;
static LONG g_ref_hits = 0;
static LONG g_ref_written = 0;
static float g_ref_dump[16] = {};
static volatile LONG g_ref_dump_ready = 0;

static float MatchAgainstTaaCb(const float* block, int* window_out, bool* transposed_out)
{
   const int n = (int)g_taa_cb_len;
   float best = 1e9f;
   int best_window = -1;
   bool best_transposed = false;
   for (int j = 0; j + 16 <= n; j += 4)
   {
      for (int t = 0; t < 2; ++t)
      {
         float worst = 0.0f;
         for (int i = 0; i < 16; ++i)
         {
            const float ref = (t != 0) ? g_taa_cb[j + (i % 4) * 4 + (i / 4)] : g_taa_cb[j + i];
            const float scale = (fabsf(ref) > 1.0f) ? fabsf(ref) : 1.0f;
            const float d = fabsf(block[i] - ref) / scale;
            if (d > worst)
            {
               worst = d;
               if (worst >= best)
                  break;
            }
         }
         if (worst < best)
         {
            best = worst;
            best_window = j;
            best_transposed = (t != 0);
         }
      }
   }
   if (window_out != nullptr)
      *window_out = best_window;
   if (transposed_out != nullptr)
      *transposed_out = best_transposed;
   return best;
}

static int PatchSceneCbRefWindow(void* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, float dx, float dy)
{
   if (g_taa_cam_valid == 0 || g_taa_cb_len < 16)
      return 0;
   uint8_t* bytes = (uint8_t*)base;
   int written = 0;
   for (int i = 0; i < g_scene_bind_count; ++i)
   {
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle)
         continue;
      const uint64_t off = (uint64_t)bind.first * 16ull;
      uint32_t count = (bind.num > 0) ? bind.num : 1u;
      if (count > 16u)
         count = 16u;
      const uint64_t end = off + (uint64_t)count * 16ull;
      if (off < region_offset || end > region_offset + region_size)
         continue;

      for (uint32_t k = 0; k < count; ++k)
      {
         float* m = (float*)(bytes + (off - region_offset) + (uint64_t)k * 16ull);
         int window = -1;
         bool transposed = false;
         const float score = MatchAgainstTaaCb(m, &window, &transposed);
         InterlockedIncrement(&g_ref_blocks);
         if (score < g_ref_best)
         {
            g_ref_best = score;
            g_ref_best_window = window;
            g_ref_best_transposed = transposed ? 1 : 0;
            if (g_ref_dump_ready == 0)
            {
               memcpy(g_ref_dump, m, 64);
               InterlockedExchange(&g_ref_dump_ready, 1);
            }
         }
         if (score > 0.004f)
            continue;
         InterlockedIncrement(&g_ref_hits);
         if (bind.state == 1 && memcmp(m, bind.value, 64) == 0)
            break;
         // The shift is applied in the block's own orientation: cb window N was found either as
         // itself or transposed, and both are the same matrix.
         if (!PatchCameraMatrixBlockV2(m, dx, dy, nullptr))
            break;
         memcpy(bind.value, m, 64);
         bind.state = 1;
         ++written;
         ++g_ref_written;
         if (DiagBindLogWanted())
            DiagLogF("MATJIT ref slot=%d first=%u k=%u off=%llu score=%.5f window=%d transposed=%d rt=%llX",
               bind.slot, bind.first, k, (unsigned long long)(off + (uint64_t)k * 16ull),
               score, window, (int)transposed, (unsigned long long)bind.rt0);
         break;
      }
   }
   return written;
}

static void LogRefProbe(void)
{
   DiagLogF("MATJIT ref best=%.6f window=%ld transposed=%ld blocks=%ld hits=%ld wrote=%ld len=%ld",
      g_ref_best, (long)g_ref_best_window, (long)g_ref_best_transposed,
      (long)g_ref_blocks, (long)g_ref_hits, (long)g_ref_written, (long)g_taa_cb_len);
   if (g_ref_dump_ready != 0)
   {
      DiagLogF("MATJIT ref blk=%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f",
         g_ref_dump[0], g_ref_dump[1], g_ref_dump[2], g_ref_dump[3],
         g_ref_dump[4], g_ref_dump[5], g_ref_dump[6], g_ref_dump[7],
         g_ref_dump[8], g_ref_dump[9], g_ref_dump[10], g_ref_dump[11],
         g_ref_dump[12], g_ref_dump[13], g_ref_dump[14], g_ref_dump[15]);
      const int w = (int)g_ref_best_window;
      if (w >= 0 && w + 16 <= kTaaCbMax)
         DiagLogF("MATJIT ref cb=%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f",
            g_taa_cb[w], g_taa_cb[w + 1], g_taa_cb[w + 2], g_taa_cb[w + 3],
            g_taa_cb[w + 4], g_taa_cb[w + 5], g_taa_cb[w + 6], g_taa_cb[w + 7],
            g_taa_cb[w + 8], g_taa_cb[w + 9], g_taa_cb[w + 10], g_taa_cb[w + 11],
            g_taa_cb[w + 12], g_taa_cb[w + 13], g_taa_cb[w + 14], g_taa_cb[w + 15]);
      InterlockedExchange(&g_ref_dump_ready, 0);
   }
   g_ref_best = 1e9f;
   g_ref_best_window = -1;
   g_ref_blocks = 0;
   g_ref_hits = 0;
   g_ref_written = 0;
}

// Mode 37: mode 36 identified the block (TAA cb window 60, stored transposed; A1 had already
// written "the same matrix as the TAA cb0 c15, transposed"). So the search is not needed any
// more: canonicalise the block by that orientation, apply the clip space shift, write it back in
// the storage order it had. No structural detector, which is what rejected these blocks before.
constexpr int kRefWindow = 60;
// 66: how close a pool block has to be to the reference before the delivery calls it "this frame's
// view projection" (see StickyCanonDelta). 65 §5.2 asked for 1e-3; everything the same matrix can
// drift by is below 6e-4, and the nearest thing that is not this matrix is ~1.5% away.
constexpr float kRefMatchEps = 1e-3f;
// 67: the same number as a runtime switch (refeps.txt, in percent, default 0.1 = 1e-3). w71 kept
// 3 black frames per 337 with 1e-3, so the band between "the same matrix" and "clearly another
// matrix" still needs a measurement inside one boot: 0.1 (1e-3) against 0.001 (1e-5).
static volatile LONG g_ref_match_x1e6 = 1000;

// 65: the reference matrix is written once per frame by whichever recording thread gets there
// first and read by all of them while they build ref+shift, with no synchronisation at all. A
// 64 byte memcpy tears, and PatchRefBlock then overwrites a whole engine block with the torn
// view projection - which is exactly the black wall / rotated frame of 63/64. Publish it through
// a seqlock instead: writers serialise so their byte copies never interleave, readers copy one
// generation and retry when the counter moved under them. Readers never take the lock, so the
// ~1e5 lookups a frame cost a volatile read each; the 64 byte copy happens once per frame per
// caller that caches (StickyShiftCached) or once per written block.
static float         g_jit_ref[16] = {};
static volatile LONG g_jit_ref_seq = 0;    // odd = a writer is copying
static volatile LONG g_jit_ref_lock = 0;   // single writer gate
static volatile LONG g_jit_ref_tears = 0;  // reader/writer overlaps that were retried
static volatile LONG g_jit_ref_spins = 0;  // give ups (writer stuck); expected 0

static void PublishJitRef(const float* m)
{
   while (InterlockedCompareExchange(&g_jit_ref_lock, 1, 0) != 0)
      YieldProcessor();
   MemoryBarrier();
   InterlockedIncrement(&g_jit_ref_seq);   // odd: copy in flight
   MemoryBarrier();
   memcpy(g_jit_ref, m, sizeof(g_jit_ref));
   MemoryBarrier();
   InterlockedIncrement(&g_jit_ref_seq);   // even: complete
   MemoryBarrier();
   InterlockedExchange(&g_jit_ref_lock, 0);
}

// False when a writer stayed inside its copy for 1000 retries (a suspended thread, say). The
// caller gets the last bytes anyway: a stalled render thread is worse than one stale frame.
static bool SnapshotJitRef(float* out)
{
   for (int spin = 0; spin < 1000; ++spin)
   {
      const LONG s1 = g_jit_ref_seq;
      if ((s1 & 1) != 0)
      {
         YieldProcessor();
         continue;
      }
      MemoryBarrier();
      memcpy(out, g_jit_ref, 64);
      MemoryBarrier();
      if (g_jit_ref_seq == s1)
         return true;
      InterlockedIncrement(&g_jit_ref_tears);
   }
   memcpy(out, g_jit_ref, 64);
   InterlockedIncrement(&g_jit_ref_spins);
   return false;
}

// 65b: the seqlock removed the tears but a broken frame still got through, and a tear is a
// nanosecond wide event while the artifact hit ~9% of frames. The second channel is the adoption
// itself: StickyTableRefreshRef takes the candidate as soon as two entries of one map agree, and
// two entries that both hold last frame's ref+shift agree perfectly. Whatever matrix that is then
// becomes the reference and PatchRefBlock writes it into every block of the table.
//
// The reference is the engine's view projection, which moves smoothly: between two frames its
// elements change by a fraction of a percent. So a candidate that jumps by more than kRefJumpPct
// is either a real cut (a scene change) or a mis-adopted block, and the two are told apart by the
// next frame: a real jump repeats, a bad adoption does not. A jump is therefore parked as
// "pending" for one frame and only published when the next candidate matches it. The rest of the
// time the previous reference stays live, which is exactly what the delivery content check needs.
constexpr float kRefJumpPct = 0.02f;
// 66: the threshold has to be measured against real camera motion before it can be trusted, so
// it is a Binaries/refjump.txt knob (percent, "2.0" = 2%, "0" or "100" = gate off) that the
// release cfg block re-reads every 20 frames. The histogram next to it is what says how far a
// candidate sits from the live reference: at rest the true reference lands in bucket 0 and the
// foreign-camera blocks in the last one; while the camera turns the mass tells us the actual
// per-frame rate, which is the number the gate has to sit above.
static volatile LONG g_jit_ref_jump_x1e4 = 200;
static volatile LONG g_jit_ref_dhist[6] = {};
static float         g_jit_ref_pending[16] = {};
static volatile LONG g_jit_ref_pending_valid = 0;
static volatile LONG g_jit_ref_pending_frame = -1;
static volatile LONG g_jit_ref_refused = 0;   // candidates parked as pending
static volatile LONG g_jit_ref_jumps = 0;     // jumps that the next frame confirmed
// 69: the same three per frame, for the tablediag=2 line.
static volatile LONG g_shit_ad_f = 0;         // reference adoptions this frame
static volatile LONG g_shit_rj_f = 0;         // candidates parked this frame
static volatile LONG g_shit_jp_f = 0;         // confirmed jumps this frame

static float RefMaxDelta(const float* a, const float* b)
{
   float worst = 0.0f;
   for (int i = 0; i < 16; ++i)
   {
      const float scale = (fabsf(b[i]) > 1.0f) ? fabsf(b[i]) : 1.0f;
      const float d = fabsf(a[i] - b[i]) / scale;
      if (d > worst)
         worst = d;
   }
   return worst;
}

static bool IsValidViewProj(const float* m)
{
   for (int i = 0; i < 16; ++i)
   {
      if (!std::isfinite(m[i]) || fabsf(m[i]) >= 1e6f)
         return false;
   }
   const float c0x = m[0], c0y = m[4], c0z = m[8];
   const float c1x = m[1], c1y = m[5], c1z = m[9];
   const float c2x = m[2], c2y = m[6], c2z = m[10];
   const float c3x = m[3], c3y = m[7], c3z = m[11];

   const float l0 = sqrtf(c0x * c0x + c0y * c0y + c0z * c0z);
   const float l1 = sqrtf(c1x * c1x + c1y * c1y + c1z * c1z);
   const float l3 = sqrtf(c3x * c3x + c3y * c3y + c3z * c3z);
   if (l3 < 0.95f || l3 > 1.05f)
      return false;
   if (l0 < 0.2f || l0 > 25.0f || l1 < 0.2f || l1 > 25.0f)
      return false;

   const float d01 = fabsf(c0x * c1x + c0y * c1y + c0z * c1z) / (l0 * l1);
   const float d03 = fabsf(c0x * c3x + c0y * c3y + c0z * c3z) / (l0 * l3);
   const float d13 = fabsf(c1x * c3x + c1y * c3y + c1z * c3z) / (l1 * l3);
   if (d01 >= 0.03f || d03 >= 0.03f || d13 >= 0.03f)
      return false;

   const float proj23 = (c2x * c3x + c2y * c3y + c2z * c3z) / (l3 * l3);
   if (fabsf(proj23) < 0.90f || fabsf(proj23) > 1.10f)
      return false;
   const float rx = c2x - proj23 * c3x;
   const float ry = c2y - proj23 * c3y;
   const float rz = c2z - proj23 * c3z;
   if (rx * rx + ry * ry + rz * rz >= 0.04f * 0.04f)
      return false;

   const float near_d = fabsf(m[14] - m[15]);
   if (near_d < 0.002f || near_d > 20.0f)
      return false;
   return true;
}

static void UnjitterViewProj(float m[16], float* out_dx = nullptr, float* out_dy = nullptr)
{
   const float l3sq = m[3] * m[3] + m[7] * m[7] + m[11] * m[11];
   if (l3sq < 0.5f)
   {
      if (out_dx) *out_dx = 0.0f;
      if (out_dy) *out_dy = 0.0f;
      return;
   }
   const float dx_in = (m[0] * m[3] + m[4] * m[7] + m[8] * m[11]) / l3sq;
   const float dy_in = (m[1] * m[3] + m[5] * m[7] + m[9] * m[11]) / l3sq;
   if (out_dx) *out_dx = dx_in;
   if (out_dy) *out_dy = dy_in;
   if (fabsf(dx_in) > 1e-7f || fabsf(dy_in) > 1e-7f)
   {
      for (int r = 0; r < 4; ++r)
      {
         m[r * 4 + 0] -= dx_in * m[r * 4 + 3];
         m[r * 4 + 1] -= dy_in * m[r * 4 + 3];
      }
   }
}

static bool ViewProjContinuous(const float* a, const float* b)
{
   const float c0ax = a[0], c0ay = a[4], c0az = a[8];
   const float c1ax = a[1], c1ay = a[5], c1az = a[9];
   const float c3ax = a[3], c3ay = a[7], c3az = a[11];
   const float c0bx = b[0], c0by = b[4], c0bz = b[8];
   const float c1bx = b[1], c1by = b[5], c1bz = b[9];
   const float c3bx = b[3], c3by = b[7], c3bz = b[11];

   const float l0a = sqrtf(c0ax * c0ax + c0ay * c0ay + c0az * c0az);
   const float l1a = sqrtf(c1ax * c1ax + c1ay * c1ay + c1az * c1az);
   const float l3a = sqrtf(c3ax * c3ax + c3ay * c3ay + c3az * c3az);
   const float l0b = sqrtf(c0bx * c0bx + c0by * c0by + c0bz * c0bz);
   const float l1b = sqrtf(c1bx * c1bx + c1by * c1by + c1bz * c1bz);
   const float l3b = sqrtf(c3bx * c3bx + c3by * c3by + c3bz * c3bz);

   const float near_a = fabsf(a[14] - a[15]);
   const float near_b = fabsf(b[14] - b[15]);
   if (fabsf(l0a - l0b) / l0b > 0.02f || fabsf(l1a - l1b) / l1b > 0.02f ||
       fabsf(near_a - near_b) / near_b > 0.05f)
      return false;

   const float d0 = (c0ax * c0bx + c0ay * c0by + c0az * c0bz) / (l0a * l0b);
   const float d1 = (c1ax * c1bx + c1ay * c1by + c1az * c1bz) / (l1a * l1b);
   const float d3 = (c3ax * c3bx + c3ay * c3by + c3az * c3bz) / (l3a * l3b);
   const float dmin = (d0 < d1) ? ((d0 < d3) ? d0 : d3) : ((d1 < d3) ? d1 : d3);
   return dmin >= 0.50f;
}

static bool SameCameraIntrinsics(const float a[16], const float b[16])
{
   const float c0ax = a[0], c0ay = a[4], c0az = a[8];
   const float c1ax = a[1], c1ay = a[5], c1az = a[9];
   const float c0bx = b[0], c0by = b[4], c0bz = b[8];
   const float c1bx = b[1], c1by = b[5], c1bz = b[9];

   const float l0a = sqrtf(c0ax * c0ax + c0ay * c0ay + c0az * c0az);
   const float l1a = sqrtf(c1ax * c1ax + c1ay * c1ay + c1az * c1az);
   const float l0b = sqrtf(c0bx * c0bx + c0by * c0by + c0bz * c0bz);
   const float l1b = sqrtf(c1bx * c1bx + c1by * c1by + c1bz * c1bz);

   const float near_a = fabsf(a[14] - a[15]);
   const float near_b = fabsf(b[14] - b[15]);
   return fabsf(l0a - l0b) <= 0.015f * l0b &&
          fabsf(l1a - l1b) <= 0.015f * l1b &&
          fabsf(near_a - near_b) <= 0.03f * near_b;
}

static void RecordJitHist(const float m[16]);

static volatile LONG g_jit_ref_adopt_lock = 0;

// Publishes the candidate unless it is an unconfirmed jump. g_taa_cb window 60 is kept in sync
// for the diagnostics and the ref37/38 sweeps that still print it.
static bool AdoptJitRef(const float* cand, LONG frame)
{
   float ucand[16];
   memcpy(ucand, cand, sizeof(ucand));
   if (!IsValidViewProj(ucand))
      return false;
   float dx_in = 0.0f, dy_in = 0.0f;
   UnjitterViewProj(ucand, &dx_in, &dy_in);
   if (fabsf(dx_in) > 0.01f || fabsf(dy_in) > 0.01f)
      return false;
   if (g_taa_cb_len >= kRefWindow + 16)
   {
      float prev[16];
      SnapshotJitRef(prev);
      if (IsValidViewProj(prev))
      {
         const float d = RefMaxDelta(ucand, prev);
         {
            const int b = (d <= 0.005f) ? 0 : (d <= 0.02f) ? 1 : (d <= 0.05f) ? 2
                        : (d <= 0.20f) ? 3 : (d <= 0.50f) ? 4 : 5;
            InterlockedIncrement(&g_jit_ref_dhist[b]);
         }
         const float jump_pct = (float)g_jit_ref_jump_x1e4 * 1e-4f;
         if (d > jump_pct && !ViewProjContinuous(ucand, prev))
         {
            while (InterlockedCompareExchange(&g_jit_ref_adopt_lock, 1, 0) != 0)
               YieldProcessor();
            const bool have_pending = (g_jit_ref_pending_valid != 0);
            // Confirmation has to come from a later frame: several maps of one frame can all adopt
            // the same wrong block, and those must not count as two independent witnesses.
            const bool later_frame = (frame != (LONG)g_jit_ref_pending_frame);
            const bool confirmed = have_pending && later_frame &&
               (RefMaxDelta(ucand, g_jit_ref_pending) <= jump_pct || ViewProjContinuous(ucand, g_jit_ref_pending));
            if (!confirmed)
            {
               if (have_pending && !later_frame && RefMaxDelta(ucand, g_jit_ref_pending) <= 0.005f)
               {
                  InterlockedExchange(&g_jit_ref_adopt_lock, 0);
                  return false;
               }
               memcpy(g_jit_ref_pending, ucand, 64);
               InterlockedExchange(&g_jit_ref_pending_frame, frame);
               InterlockedExchange(&g_jit_ref_pending_valid, 1);
               MemoryBarrier();
               InterlockedExchange(&g_jit_ref_adopt_lock, 0);
               InterlockedIncrement(&g_jit_ref_refused);
               InterlockedIncrement(&g_shit_rj_f);
               return false;   // keep the live reference; the next frame decides
            }
            InterlockedExchange(&g_jit_ref_pending_valid, 0);
            MemoryBarrier();
            InterlockedExchange(&g_jit_ref_adopt_lock, 0);
            InterlockedIncrement(&g_jit_ref_jumps);
            InterlockedIncrement(&g_shit_jp_f);
         }
         else if (g_jit_ref_pending_valid != 0)
         {
            while (InterlockedCompareExchange(&g_jit_ref_adopt_lock, 1, 0) != 0)
               YieldProcessor();
            InterlockedExchange(&g_jit_ref_pending_valid, 0);
            MemoryBarrier();
            InterlockedExchange(&g_jit_ref_adopt_lock, 0);
         }
         if (d > 1e-4f)
            RecordJitHist(prev);
      }
   }
   InterlockedIncrement(&g_shit_ad_f);
   memcpy(&g_taa_cb[kRefWindow], ucand, 64);
   PublishJitRef(ucand);
   if (g_taa_cb_len < kRefWindow + 16)
      InterlockedExchange(&g_taa_cb_len, kTaaCbMax);
   return true;
}

// ---------------------------------------------------------------------------
// Sticky camera delivery (44-交接).
//
// Until now the jitter patch needed two things a player's machine does not have: the reference
// matrix g_taa_cb, which is only filled while Binaries/camread.txt exists (a blocking GPU copy
// per frame), and a per draw sweep of 14 vertex slots to find the blocks again every frame.
// Both are only needed to *find* the blocks. Once found, (buffer handle, absolute byte offset)
// is stable for the whole scene, so the shift can be applied straight in the unmap hook from
// the bytes the engine has just uploaded - which is exactly the unjittered matrix. That also
// makes the camera's own motion readable for free (matrix changed => camera moved), which the
// jitter needs anyway: a static camera gains nothing from jitter and every residual shimmer in
// 43 was measured with the camera standing still.
//
// states: 0 = empty slot, 1 = identified and live. Identification stages into the array while
// g_sticky_n is still 0 (that is the "not identified yet" marker), then commits.
struct StickyCam
{
   volatile LONG64 handle;     // ID3D11Buffer* address
   volatile LONG64 offset;     // absolute byte offset inside the pool
   volatile LONG   state;      // 0 empty / 1 identified
   volatile LONG   last_frame; // last frame the entry was written
   LONG  transposed;           // the block is stored transposed in this pool
   float last_ref[16];         // last unjittered matrix seen for this block
   float last_written[16];     // last value this code stored
   float prev_ref[16];         // previous frame's unjittered matrix, for the motion gate
   LONG  written_valid;
};
static StickyCam g_sticky[4];
static volatile LONG  g_sticky_n = 0;             // live entries; 0 = identification needed
static volatile LONG  g_sticky_staged = 0;        // entries recorded in the current window
static volatile LONG  g_sticky_ident_frames = 0;  // window frames that produced a record
static volatile LONG  g_sticky_identify = 0;      // 1 = identification window open
static volatile LONG  g_sticky_deadline = 0;      // window closes at this frame
static volatile LONG  g_deadline_extended = 0;    // 86: scan budget extensions of this window
static volatile LONG  g_sticky_attempt_frame = -100000;
static volatile LONG  g_cam_moved_frame = -1000;  // last frame the camera matrix changed
static volatile LONG  g_cam_readback_forced = 0;  // identification needs the reference matrix
static volatile LONG  g_sticky_motion_mode = 1;   // [Luma SR] JitMotion: 0 auto, 1 force on, 2 force off
static volatile LONG  g_sticky_ref_frame = -1;    // frame the reference matrix was refreshed in
static volatile LONG  g_sticky_enable = 2;        // [Luma SR] JitSticky: 0 = off (per frame readback path)
// 55: patch_off.txt. The reference state every A/B needs is "not one byte of the engine's constants
// is touched". jitter_on=0 does not give that (it leaves g_matjit_mode sitting at 38, see 53), so
// this is a separate hard switch checked first thing in every writer.
static volatile LONG  g_patch_off = 0;
static volatile LONG  g_sticky_samples = 0;       // fresh samples this period
// Motion gate input: the frame's reference matrix (g_taa_cb window 60) versus the previous frame's.
static float g_jit_prev_ref[16] = {};
static volatile LONG g_jit_prev_valid = 0;
// 94: recent unjittered camera VP history (>5 s at 60 FPS) so dormant VP(N-k)
// ring-buffer slots during camera rotation are filtered out as zombies in HandleRefreshRef.
// 105: doubled 256 -> 512 and paired with a permanent abnormal-frame blacklist.
static constexpr int kJitHistMax = 512;
static float g_jit_hist[kJitHistMax][16] = {};
static LONG g_jit_hist_count = 0;
static LONG g_jit_hist_head = 0;
static constexpr int kBadJitHistMax = 128;
static float g_bad_vp_hist[kBadJitHistMax][16] = {};
static LONG g_bad_vp_hist_count = 0;
static LONG g_bad_vp_hist_head = 0;
static volatile LONG g_jit_hist_lock = 0;

static void PushJitHist(const float m[16])
{
   while (InterlockedCompareExchange(&g_jit_hist_lock, 1, 0) != 0)
      YieldProcessor();
   bool dup = false;
   if (g_jit_hist_count > 0)
   {
      const LONG last = (g_jit_hist_head + kJitHistMax - 1) % kJitHistMax;
      if (RefMaxDelta(m, g_jit_hist[last]) <= 1e-4f)
         dup = true;
   }
   if (!dup)
   {
      memcpy(g_jit_hist[g_jit_hist_head], m, 64);
      g_jit_hist_head = (g_jit_hist_head + 1) % kJitHistMax;
      if (g_jit_hist_count < kJitHistMax)
         ++g_jit_hist_count;
   }
   MemoryBarrier();
   InterlockedExchange(&g_jit_hist_lock, 0);
}

static void PushBadVpHist(const float m[16])
{
   while (InterlockedCompareExchange(&g_jit_hist_lock, 1, 0) != 0)
      YieldProcessor();
   bool dup = false;
   if (g_bad_vp_hist_count > 0)
   {
      const LONG last = (g_bad_vp_hist_head + kBadJitHistMax - 1) % kBadJitHistMax;
      if (RefMaxDelta(m, g_bad_vp_hist[last]) <= 1e-4f)
         dup = true;
   }
   if (!dup)
   {
      memcpy(g_bad_vp_hist[g_bad_vp_hist_head], m, 64);
      g_bad_vp_hist_head = (g_bad_vp_hist_head + 1) % kBadJitHistMax;
      if (g_bad_vp_hist_count < kBadJitHistMax)
         ++g_bad_vp_hist_count;
   }
   MemoryBarrier();
   InterlockedExchange(&g_jit_hist_lock, 0);
}

static void RecordJitHist(const float m[16])
{
   PushJitHist(m);
}

static bool MatchesJitHist(const float can[16], float eps)
{
   static thread_local float snap[kJitHistMax][16];
   static thread_local float bad_snap[kBadJitHistMax][16];
   LONG count = 0;
   LONG bad_count = 0;
   while (InterlockedCompareExchange(&g_jit_hist_lock, 1, 0) != 0)
      YieldProcessor();
   count = (g_jit_hist_count <= kJitHistMax) ? g_jit_hist_count : kJitHistMax;
   if (count > 0)
      memcpy(snap, g_jit_hist, (size_t)count * 64u);
   bad_count = (g_bad_vp_hist_count <= kBadJitHistMax) ? g_bad_vp_hist_count : kBadJitHistMax;
   if (bad_count > 0)
      memcpy(bad_snap, g_bad_vp_hist, (size_t)bad_count * 64u);
   InterlockedExchange(&g_jit_hist_lock, 0);
   for (LONG k = 0; k < count; ++k)
   {
      if (RefMaxDelta(can, snap[k]) <= eps)
         return true;
   }
   for (LONG k = 0; k < bad_count; ++k)
   {
      if (RefMaxDelta(can, bad_snap[k]) <= eps)
         return true;
   }
   if (g_jit_prev_valid != 0 && RefMaxDelta(can, g_jit_prev_ref) <= eps)
      return true;
   return false;
}
static volatile LONG  g_sticky_moved_events = 0;  // of those, how many reported motion
static volatile LONG  g_sticky_writes = 0;
static volatile LONG  g_sticky_regions = 0;   // unmap calls that saw the sticky path
// Why a steady state write was refused, per entry per map. Three counters so one run says which
// of the three assumptions broke (the pool handle, the region, or the content).
static volatile LONG  g_sticky_miss_handle = 0;   // handle differs from the recorded one
static volatile LONG  g_sticky_miss_region = 0;   // recorded offset outside this map region
static volatile LONG  g_sticky_miss_content = 0;  // unknown handle and the bytes do not match

// ---------------------------------------------------------------------------
// jitsticky=2: hit table delivery (47-命中表投递).
//
// jitsticky=1 delivered through four remembered blocks, which is ~1.5% of the ~260 copies of the
// view projection a frame really holds, so it only ever served as a reference matrix source. What
// is expensive in mode 38 is not the write, it is finding the blocks: every map sweeps all ~2048
// binds and scores each 64 byte block in both orientations, and the pool is mapped thousands of
// times per frame. The fix is to remember the addresses instead of re-matching the content: the
// identification window runs the sweep for a few frames, records every (handle, offset) it hit,
// and from then on the unmap hook writes those offsets straight - no bind sweep, no content match,
// one binary search per map.
//
// Rebuild conditions (all constants below, no config file): no table entry covered for
// kStickyDeadFrames (the pool handles were recycled), a miss rate above kStickyMissPct over one 240
// frame window (the offsets moved inside a live pool), or kStickyRescanFrames passing (fallback).
//
// Threading: the unmap hooks run on the engine's recording threads, the identification runs on the
// frame boundary. So the table is published, never mutated in place: the scan writes g_shit_scan,
// the frame boundary sorts it once, copies it into one of kStickyTableBuffers round-robin buffers
// and then swaps the pointer. A reader takes the pointer once per map, so it sees either the old
// table or the new one, never a half written one, and takes no lock. Three buffers means the buffer
// being written was published two rebuilds ago, so no reader can still be holding it.
constexpr int   kStickyTableMax     = 4096;  // every hit of a scan, capped
constexpr int   kStickyTableBuffers = 3;
constexpr int   kStickyScanFrames   = 4;     // scan frames before the table is committed
constexpr LONG  kStickyDeadFrames   = 120;   // no entry covered for this long => rescan
constexpr LONG  kStickyRescanFrames = 3600;  // fallback rescan period (60: 1200 -> 3600; 2400 measured worse, reason=4 fired every ~50 s anyway)
constexpr LONG  kStickyMissPct      = 20;    // rebuild above this miss rate per window (60: 15 -> 20; two sessions in the same scene drifted to 16-17%, so 15 was firing on noise. Rebuild does not fix content miss, it only costs 4 frames)

constexpr int   kStickyHandlesMax   = 64;    // Build 105: max distinct handles (32 -> 64)

struct StickyHandleInfo
{
   uint64_t handle;
   uint64_t rt0;
   uint8_t  transposed;
   uint8_t  rt_slot; // 0 for g_shit_rt[0], 1 for g_shit_rt[1], 2 for g_shit_rt[2], 3 for other
   uint32_t max_off; // Build 95: max committed offset for this handle
};

struct StickyHit
{
   uint64_t handle;
   uint64_t offset;
   // 56: the render target the bind was drawing into when this entry was recorded. The delivery
   // side cannot see it (it only has the map handle), so it has to travel with the entry or a
   // black frame can never be told apart from a healthy one by which pass it wrote.
   uint64_t rt0;
   LONG     transposed;   // the orientation the sweep voted for at this address
   LONG     frame;        // frame the sweep last wrote these bytes in (52: commit filter)
};
struct StickyTable
{
   volatile LONG n;
   LONG handle_count;
   StickyHandleInfo handles[kStickyHandlesMax];
   StickyHit e[kStickyTableMax];
};
static volatile LONG g_sticky_ref_lock = 0;           // Build 93: serializes ref adoption across worker threads
static volatile LONG g_shit_hdl_rt_wr[4] = {};        // Build 93: per-frame handle-level writes by rt_slot
static volatile LONG64 g_shit_hdl_seen = 0;          // Build 105: per-frame handle liveness bitmask (bits 0..63)
static volatile LONG64 g_shit_hdl_seen_prev = 0;     // Build 105: previous frame's handle liveness bitmask (2-frame parity)
static volatile LONG g_hdl_max_off[kStickyHandlesMax] = {};       // Build 95: monotonic max offset per handle
static volatile LONG g_hdl_logged_commit[kStickyHandlesMax] = {}; // Build 95: one-shot reg_sz log per commit per handle
static volatile LONG g_ref_hdl_frame[kStickyHandlesMax] = {};      // Build 104: per-handle per-frame refresh throttle
static volatile LONG g_ref_hdl_tries[kStickyHandlesMax] = {};      // Build 104: HandleRefreshRef calls this frame
// 101: dynamically allocated overflow CB pool handle discovery (4 MB chunked dynamic CB pool).
struct OverflowHandleCand {
   uint64_t handle;
   uint64_t rt0;
   uint8_t  rt_slot;
   uint8_t  pad[7];
};
static constexpr int kOverflowCandMax = 64;
static OverflowHandleCand g_ovf_cands[kOverflowCandMax] = {};
static volatile LONG g_ovf_cand_count = 0;
static volatile LONG g_ovf_cand_lock = 0;
static volatile LONG g_ovf_append_lock = 0;
static volatile LONG g_ovf_watch_until = 0;
static volatile LONG g_ovf_last_trigger = -1000;
static volatile LONG64 g_ovf_probed_mask = 0;
// 102: base handle count published by StickyTableCommit; handles at idx >= base are delivery-only.
static volatile LONG g_ovf_base_handle_count = 0;
static StickyTable g_shit_scan;                       // scan window only, appended by the sweep
static volatile LONG g_shit_scan_lock = 0;            // guards g_shit_scan dedupe/reset/commit
static StickyTable g_shit_buf[kStickyTableBuffers];   // published tables
static int g_shit_buf_next = 0;                       // frame boundary only
static PVOID volatile g_shit_pub = nullptr;           // the published table, null while scanning
static volatile LONG g_shit_pub_frame = 0;
// 57: a rescan no longer takes the table down. The scan writes g_shit_scan while the published
// table keeps delivering, and only a successful commit swaps the pointer - so the sweep is not the
// only writer for the whole window, which is what turned one failed identification into 116 s at
// 16 fps in 56. g_shit_scanning is the state that replaces "pub == null means scanning".
static volatile LONG g_shit_scanning = 0;              // 1 = scan window open over a live table
static volatile LONG g_shit_scan_fail = 0;             // consecutive scan windows that learned nothing
static volatile LONG g_shit_scan_cooldown = 0;         // no rescan before this frame (after 3 fails)
static volatile LONG g_shit_last_cov_frame = 0;
// Lifetime totals run for hours and a LONG wraps after ~2.1e9 covers (50: cov=-1.13e9 six minutes
// in), which made the very log line the rebuild decision is read from unreadable. 64 bit.
static volatile LONG64 g_shit_covered = 0;            // table entries a map covered (lifetime)
static volatile LONG64 g_shit_miss = 0;               // of those, bytes were neither ref nor ref+shift
static volatile LONG64 g_shit_already = 0;            // of those, already carrying this frame's shift
static volatile LONG64 g_shit_writes = 0;             // blocks written from the table (lifetime)
// 92/95: per-frame ring buffer of geometry jitter writes so OnPresent reset of next_frame never races cur_frame.
static volatile LONG   g_frame_geom_jit_writes[16] = {};
// The rebuild trigger must only look at what the table did since it was published, so the ratio
// gets its own counters, reset by StickyTableCommit. Mixing in the lifetime totals (or the
// reference refresh, which covers entries without ever delivering) is what pinned miss/cov at
// 99.9% while w kept climbing: every later map of a frame re-covers the block this frame already
// shifted, those bytes are ref+shift and match neither orientation of ref, and the content check
// used to run before the already-shifted check - so a healthy table counted as a total miss.
static LONG g_shit_win_cov = 0;                       // covered since the last commit
static LONG g_shit_win_miss = 0;                      // misses since the last commit
// 52: a 37~40% window miss has three very different causes and the counter alone cannot tell them
// apart. Split it, all reset by StickyTableCommit:
//   win_miss  content: the block is there but holds neither ref nor ref+shift (a torn entry);
//   stale:            entries this table published that this frame no map covered (offset dead);
//   handle_gone:      entries of a handle whose run no map touched at all (pool reallocated).
// The last two are per frame snapshots taken at the boundary from the seen bitmap below (one bit
// per published entry, so a block covered by twenty maps still counts once).
static volatile LONG g_shit_stale = 0;                // entries not covered in the last frame
static volatile LONG g_shit_handle_gone = 0;          // entries whose whole handle run was not covered
static volatile LONG g_shit_ref_unconfirmed = 0;      // frames the reference could not be confirmed
static volatile LONG g_shit_miss_tick = 0;            // frame boundary only: 240 frame window clock
#define kShitSeenWords ((kStickyTableMax + 31) / 32)
static volatile LONG g_shit_seen[kShitSeenWords];      // entries covered in the current frame
static volatile LONG g_shit_seen_prev[kShitSeenWords]; // 92: previous frame's seen bitmap (2-frame double-buffered parity)
// 56: tablediag ("what does a black frame write that a healthy one does not"). The delivery runs on
// the recording threads and the frame boundary is one thread, so the per-frame evidence is a bitmap
// (one bit per published entry, set by the delivery that actually wrote the block) plus two
// counters. The boundary walks the table once and turns that into w / h / per pass writes, which is
// exact and needs no per-write bookkeeping: a block covered by twenty maps still counts once, and a
// pass that wrote only half its entries shows as a bucket that is short.
static volatile LONG g_tablediag = 0;                  // tablediag.txt, 1 = one line every 30 frames
static volatile LONG g_shit_frame_cov = 0;             // entries covered since the last boundary
static volatile LONG g_shit_frame_miss = 0;            // of those, content misses
// 68: 67 §5.2 asks for the one number that closes the "half a copy set" story: of the entries this
// frame covered, how many were actually written. cov counts covers with multiplicity (a block
// covered by twenty maps counts twenty times) and wr counts the stores, so the ratio is "what share
// of the covers got a write" - 100% healthy, and a frame that writes half its copies shows here
// before it shows in a screenshot.
static volatile LONG g_shit_frame_wr = 0;              // stores done by the table this frame
static volatile LONG g_shit_wrote[kShitSeenWords];     // entries this frame's delivery wrote
// 72: tablediag=2 only, all reset with g_shit_wrote at the frame boundary. shifted / other: the
// entry was covered by the delivery and found already carrying this frame's shift (SHIFTED) /
// refused as OTHER, at least once in the frame. first_cls: the class of the frame's FIRST delivery
// cover of the entry (1 = written, 2 = SHIFTED, 3 = OTHER); g_shit_first is the "already recorded"
// bit whose test-and-set is the interlocked OR, so exactly one recording thread records the class.
// pre_cov: delivery covers (with multiplicity) that happened before the frame's reference was adopted.
static volatile LONG g_shit_shifted[kShitSeenWords];
static volatile LONG g_shit_other[kShitSeenWords];
static volatile LONG g_shit_first[kShitSeenWords];
static unsigned char g_shit_first_cls[kStickyTableMax];
static volatile LONG g_shit_pre_cov = 0;
// The table's own pass mix, computed once at commit: the three rt values that carry most of its
// entries, so the per-frame "wrts" buckets have names to print. Written by the boundary thread only.
static uint64_t g_shit_rt[3] = {};
static LONG     g_shit_rt_cnt[3] = {};
// 56: the coverage gate. A frame whose delivery finds only a fraction of its entries still holding
// the view projection (the pool rotated mid-frame, see the w=74 of e=775 line) writes that fraction
// and leaves the rest alone - exactly the state in which two copies of the same matrix disagree and
// one pass draws at a different offset than the other. At the 1 pixel jitter the product uses that
// is invisible; at scale 64 it was 55's black lower half. The gate makes one map all-or-nothing:
// below the fraction in tabledeliver_minpct.txt nothing of that map is written. 0 disables it.
static volatile LONG g_tabledeliver_minpct = 0;
static volatile LONG64 g_shit_gated = 0;               // maps the gate refused
// 78: groupall.txt. One handle holds one copy set (a copy per draw over the same 64 bytes), and the
// black frames of 77 are the state in which that set is written only in part: the draws whose copy
// was written jitter, the ones whose copy was refused do not, and the two disagree by a subpixel
// offset instead of by a whole matrix - which is what paints the block. 1 = the delivery decides
// for the whole handle before it stores anything: one refused entry drops every entry of it. The
// per-entry verdict (55/66/68) stays the fallback. Product default is 1: the 78 test (same boot,
// groupall 0/1/0/1 under a continuous yaw) measured 13.54% -> 0.12% dark, heavy 156 -> 1, and 0
// keeps the old behaviour byte for byte for one-boot A/B.
static volatile LONG g_group_all = 1;
static volatile LONG g_shit_group_drop_handles = 0;    // handles dropped whole by groupall
static volatile LONG64 g_shit_group_drop_entries = 0;  // entries those handles withheld
// 66: what the identity test actually saw, per 240 frame report. wd = distance from the reference
// of the blocks that were written (<1e-5 / <1e-3 / <2% / above); band = blocks refused although
// they were within the old 2% tolerance, i.e. exactly the writes the loose gate used to perform.
// A black frame whose band is non-zero says the 2% gate was the channel; band == 0 with black
// frames still present says the identity test is not where they come from.
static volatile LONG g_shit_wd[4] = {};
static volatile LONG g_shit_band = 0;
// 67: the same two buckets over the 30 frame tablediag window, so a dark frame can be paired with
// the kind of write that happened in its own window instead of a 240 frame average.
static volatile LONG g_shit_dw[2] = {};
// 68: magnitude histogram of the entries the identity test refused (see the miss branch).
static volatile LONG g_shit_dref[6] = {};
// 67: separate the two writers. The ref38 sweep writes on every map it scores as the reference, it
// is not limited to the scan window, and until now it shared the blame with the table for every
// artifact. sweepoff.txt = 1 leaves the sweep reading and recording but never storing;
// deliveroff.txt = 1 does the same for the table delivery. One boot can then attribute a black
// frame to one of the two instead of the pair.
static volatile LONG g_sweep_off = 0;
// 80: rescanstore.txt. During a rescan the published table stops delivering (57) and the ref38
// sweep takes over - but a sweep frame only writes a few hundred of the ~30k covers a frame holds,
// so the copy set is written in part, which is the black frame of 67. With this at its default 0
// the sweep only learns while a live table exists and the frames of the window stay unwritten
// (the delivery resumes the moment the new table is committed). 1 restores the old behaviour.
static volatile LONG g_rescan_store = 0;
static volatile LONG g_deliver_off = 0;
// 68: sweepsole.txt. The sweep walks every bind the frame recorded (the publishing build refreshes
// that list on every draw through LearnExactCbBindingSlots), so its write set is complete by
// construction; the table's is not - 67 §0.5 measured that half a copy set is worse than none, and
// w76/w77 showed the three "fill the holes" variants all end up below the baseline. 1 = the sweep
// is the only writer: the delivery is suppressed and the sweep is allowed to run outside the scan
// window. Same 1e-3 identity as the delivery (refeps.txt), and it costs the frame rate of the full
// per map match (~8 fps, 46 §3), so this is a diagnostic, not a product configuration.
static volatile LONG g_sweep_sole = 0;
// 68: sweeptight.txt. The sweep still uses 67's 2e-3 gate whenever it is not the only writer,
// i.e. exactly during the rescan windows - and those are the windows the table dies in. w82
// measured it: with the table healthy (static) coverage is 100%, under yaw the table covers
// nothing (cov=0, w=0), every window ends in a rebuild, and the sweep is the only thing writing -
// with the gate 67 §0.1 proved paints the black geometry (`band=5.7M`). 1 = the sweep uses the
// same 1e-3 identity as the delivery.
static volatile LONG g_sweep_tight = 0;
// 69: scanwin.txt. 68 §3.1 read "every yaw window has cov=0" as "the table is inside the scan
// window most of the time". The log says the window closes after ~4 frames and reopens at the
// 240 frame tick, so the share is small - but that is still an inference until the yaw section
// is measured with the table delivering there too. 1 = while the window is open the table keeps
// refreshing its reference and delivering, and the sweep only learns (it records hits but never
// stores), so the table stays the only writer (57: two writers in one frame was the 40% black).
static volatile LONG g_scan_win = 0;
// 69: refskip.txt. StickyTableRefreshRef takes the first two entries of a map that agree. An
// entry the delivery already shifted holds ref+shift, and two of those agree perfectly - which
// makes them a candidate for the next frame's reference. 1 = a candidate that carries this
// frame's shift is skipped and counted. Diagnostic: whether the reference ever comes from our
// own store.
static volatile LONG g_ref_skip = 0;
// 69: per-frame counters for the tablediag=2 line.
static volatile LONG g_shit_ref_from_shift = 0;   // refresh candidates that carried ref+shift
static volatile LONG g_shit_sweep_wr = 0;         // stores by the ref38 sweep this frame
static volatile LONG g_shit_sf_f = 0;            // refprev corrections this frame
static volatile LONG g_shit_miss_near_f = 0;      // refused covers within 2% of the reference
static volatile LONG g_shit_latch_cov = -1;       // covers seen before the reference latched
// 67: rtmask.txt. 0 = write every entry (product), 1/2/3 = only entries whose rt0 is the table's
// rank 1/2/3 pass, 4 = only entries of none of the three. The two writers are now separate and the
// identity test is exact, yet the artifact survived both, so the remaining question is *which
// pass* the block being patched belongs to: the same matrix copied for two passes, one of which
// must not receive the jitter.
static volatile LONG g_rt_mask = 0;
static volatile LONG g_shit_rt_skip = 0;    // writes refused by rtmask
// 73: tabgate.txt, an experiment switch for the black frame study (w95_run.py steps it inside one
// boot). 0 (and a missing / unreadable file) is the product behaviour: every cover of the delivery
// reaches the identity tests, and nothing below is touched (zero overhead). 1 = only "core" entries
// are written: an entry is allowed when, over the last kGateCovMin frames in which the delivery
// covered it, its block held the reference in at least kGateRateMin of them (decided per entry on
// the frame boundary by StickyGateTick; a refused entry gets the same identity test but nothing is
// stored, so its rate keeps being measured). 2 = a frame whose reference is bit identical to the
// previous frame's (camera not moved) writes nothing. A refused cover counts as covered (seen,
// last_cov_frame, pre) and nothing else: no miss / already / window counter, so it cannot feed a
// rebuild trigger. tdf line: gs = covers refused in the frame, ok = entries currently allowed.
static volatile LONG g_tab_gate = 0;
static volatile LONG g_gate_ok[kShitSeenWords];     // bit i = entry i may be written (set on the boundary)
static volatile LONG g_gate_fc[kShitSeenWords];     // bit i = entry i covered this frame (gate or not)
static volatile LONG g_gate_fw[kShitSeenWords];     // bit i = entry i holds the reference this frame
static volatile LONG g_gate_cov[kStickyTableMax];    // frames covered since the entry's last verdict
static volatile LONG g_gate_wrt[kStickyTableMax];    // ... of which the block held the reference
static volatile LONG g_gate_skipped = 0;            // covers refused this frame (tdf gs=)
static volatile LONG g_gate_ok_cnt = 0;             // allowed entries after the last StickyGateTick (tdf ok=)
static volatile LONG g_gate_tg = -1;                // table generation the counters belong to
static volatile LONG g_gate_rf_valid = 0;            // mode 2: a previous reference is on hand
static float g_gate_rf[2] = {};                     // mode 2: previous reference, elements 1 and 3
#define kGateCovMin 40
#define kGateRateMin 0.8f
// 76: mode 1 judged per entry, so after a table generation change (or a 0 -> 1 switch) the entries of
// one copy set reached the 40 frame threshold one after another and 2~4 s of half written copy sets
// went out (75: 9.44% black in a 4 s window, every 2 min). The verdict is now taken per copy group -
// every entry recorded into the same render target (StickyHit::rt0) is one group - so a group is
// allowed as a whole or not at all. Group keys are the raw rt0 values, at most kGateGroupMax of them
// (this game has 2); anything beyond that shares the last bucket, which can only make a group later.
#define kGateGroupMax 8
static LONG     g_gate_gid[kStickyTableMax];        // entry -> group, written by StickyGateTick only
static uint64_t g_gate_grt[kGateGroupMax];          // group key (rt0)
static LONG     g_gate_gact[kGateGroupMax];         // entries of the group with cov > 0
static LONG     g_gate_gmin[kGateGroupMax];         // B1: smallest cov among those entries
static LONG     g_gate_gscov[kGateGroupMax];        // B2: sum of cov
static LONG     g_gate_gswrt[kGateGroupMax];        // B2: sum of wrt
static unsigned char g_gate_gok[kGateGroupMax];     // current verdict per group (persists between ticks)
static unsigned char g_gate_gnew[kGateGroupMax];    // a fresh verdict was taken this tick
// 76: the first group implementation asked every entry that ever had a cover to reach 40 (B1) and the
// group never came out again - an entry that is covered a handful of times and then culled sits at
// cov = 5 for ever and pins the whole set (measured: 8399 frames with w = 0, 12:50 onwards). B2's
// group average write rate had the same outcome (0.8 is never reached when a fifth of the entries
// score 0). So the verdict only looks at the entries the delivery covers in the frame being judged:
// those are the ones whose write would be half a set. g_gate_lcf holds the last tick an entry was
// covered, g_gate_tick counts boundaries.
static LONG     g_gate_lcf[kStickyTableMax];
static LONG     g_gate_tick = 0;
// 67: tableunion.txt. 1 = a rebuild merges the outgoing table instead of replacing it, so the set of
// addresses written cannot shrink from one table generation to the next (see StickyTableCommit).
static volatile LONG g_table_union = 0;
// 67: sweepmap.txt. 1 = let the ref38 sweep run on every map of the frame instead of only the first
// one. The table delivers every map, so a copy the table does not know about is only ever patched
// by the sweep's first map and then left alone for the rest of the frame - w75 measured what an
// incomplete set costs (16~24% black frames against 0~1% when every entry is written).
static volatile LONG g_force_sweep_map = 0;

static StickyTable* StickyTableLive(void);
static void StickyTableAdd(uint64_t handle, uint64_t offset, uint64_t rt0, int transposed, LONG frame);

// DiagLogF is a stub in release, and this feature has to be verifiable there, so the sticky
// messages go to ReShade.log as well.
static void StickyLog(const char* fmt, ...)
{
   char buffer[256];
   va_list args;
   va_start(args, fmt);
   vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, fmt, args);
   va_end(args);
#if DEVELOPMENT
   DiagLogF("%s", buffer);
#else
   reshade::log::message(reshade::log::level::info, buffer);
#endif
}

// 57: why does an identification window learn nothing? "scan=0" has three candidate causes and the
// existing counters cannot tell them apart: the reference matrix was itself written (nothing can
// match it any more), this generation of the pool holds no unshifted copy at all, or the pass filter
// dropped every block that would have matched. The scorer therefore keeps the five best scores of
// the open window, the reference it scored against, and how many blocks the pass filter threw away
// after they had passed the gate. Nothing here changes what the writer does.
static float g_ident_best[5] = {1e9f, 1e9f, 1e9f, 1e9f, 1e9f};
static volatile LONG g_ident_probe_n = 0;           // entries of g_ident_best in use
static volatile LONG g_ident_probe_blocks = 0;      // blocks scored in the window
static volatile LONG g_ident_probe_p42drop = 0;     // passed the gate, dropped by P42Selected
static volatile LONG64 g_ident_probe_p42drop_rt = 0;  // first non-zero rt0 dropped by P42Selected
static volatile LONG g_ident_peak_binds = 0;
static uint64_t g_p42_big[8] = {};        // every pass the report counts as "heavy"
static int g_p42_big_n = 0;
static volatile LONG g_p42_rescan_reset = 0;
static float g_ident_ref_ok[16] = {};               // reference of the last table a commit accepted
static volatile LONG g_ident_ref_ok_valid = 0;

static void IdentProbeReset(void)
{
   for (int i = 0; i < 5; ++i)
      g_ident_best[i] = 1e9f;
   InterlockedExchange(&g_ident_probe_n, 0);
   InterlockedExchange(&g_ident_probe_blocks, 0);
   InterlockedExchange(&g_ident_probe_p42drop, 0);
   InterlockedExchange64(&g_ident_probe_p42drop_rt, 0);
   InterlockedExchange(&g_ident_peak_binds, 0);
}

static void IdentProbeScore(float good)
{
   if (good >= g_ident_best[4])
      return;
   const LONG n = g_ident_probe_n;
   LONG pos = (n < 5) ? n : 4;
   while (pos > 0 && g_ident_best[pos - 1] > good)
   {
      g_ident_best[pos] = g_ident_best[pos - 1];
      --pos;
   }
   g_ident_best[pos] = good;
   if (n < 5)
      InterlockedIncrement(&g_ident_probe_n);
}

// At most five of these per session: one line carries the whole verdict, and the reference is 16
// floats, so it cannot go through StickyLog's 256 byte buffer.
static void StickyLogIdentFail(LONG scan, LONG fails)
{
   // 57: a window that never scored a block (len=0 during boot) says nothing about the three
   // candidate causes, and five of those used to eat the whole budget before the first real scan.
   static LONG s_logged = 0;
   if (g_ident_probe_blocks <= 0)
      return;
   if (InterlockedIncrement(&s_logged) > 5)
      return;
   // refdev: the largest element-wise move of the reference against the one the last commit
   // accepted, normalised like the scorer does. -1 = no commit has ever succeeded.
   float dev = -1.0f;
   if (g_ident_ref_ok_valid != 0)
   {
      dev = 0.0f;
      for (int i = 0; i < 16; ++i)
      {
         const float a = g_taa_cb[kRefWindow + i];
         const float b = g_ident_ref_ok[i];
         const float scale = (fabsf(b) > 1.0f) ? fabsf(b) : 1.0f;
         const float d = fabsf(a - b) / scale;
         if (d > dev)
            dev = d;
      }
   }
   char line[768];
   sprintf_s(line,
      "[Luma] SR: identfail scan=%ld fails=%ld len=%ld cam=%ld binds=%d blk=%ld p42drop=%ld refdev=%.5f "
      "best=%.5f,%.5f,%.5f,%.5f,%.5f ref=%.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f "
      "drop_rt=%llX big=%d(%llX,%llX)",
      (long)scan, (long)fails, (long)g_taa_cb_len, (long)g_taa_cam_valid, g_scene_bind_count,
      (long)g_ident_probe_blocks, (long)g_ident_probe_p42drop, dev,
      g_ident_best[0], g_ident_best[1], g_ident_best[2], g_ident_best[3], g_ident_best[4],
      g_taa_cb[kRefWindow + 0], g_taa_cb[kRefWindow + 1], g_taa_cb[kRefWindow + 2], g_taa_cb[kRefWindow + 3],
      g_taa_cb[kRefWindow + 4], g_taa_cb[kRefWindow + 5], g_taa_cb[kRefWindow + 6], g_taa_cb[kRefWindow + 7],
      g_taa_cb[kRefWindow + 8], g_taa_cb[kRefWindow + 9], g_taa_cb[kRefWindow + 10], g_taa_cb[kRefWindow + 11],
      g_taa_cb[kRefWindow + 12], g_taa_cb[kRefWindow + 13], g_taa_cb[kRefWindow + 14], g_taa_cb[kRefWindow + 15],
      (unsigned long long)g_ident_probe_p42drop_rt, g_p42_big_n,
      (unsigned long long)g_p42_big[0],
      (unsigned long long)((g_p42_big_n > 1) ? g_p42_big[1] : 0ull));
   reshade::log::message(reshade::log::level::info, line);
}

static float ScoreAgainstRefWindow(const float* block, const float* ref, bool transposed)
{
   float worst = 0.0f;
   for (int i = 0; i < 16; ++i)
   {
      const float r = transposed ? ref[(i % 4) * 4 + (i / 4)] : ref[i];
      const float scale = (fabsf(r) > 1.0f) ? fabsf(r) : 1.0f;
      const float d = fabsf(block[i] - r) / scale;
      if (d > worst)
         worst = d;
   }
   return worst;
}

// Mode 39 is mode 38 with the two axes swapped: mode 38 showed that a px offset on this block
// moved the image vertically, so the block's "x row" is not the clip x row. Mode 41 is the other
// half of the same question: adding dx to row 0 scales it by row 3 (the w row) and that is only a
// translation if the matrix is used as M*v. If the 16 floats are stored for v*M, clip x is
// column 0 and the shift has to be added to the column instead; getting this wrong turns the
// 16 pixel shift into a ~1% shear (invisible to a correlation) and a 1000 pixel one into shredded
// geometry, which is exactly what mode 38 produced.
static bool g_ref_swap_axes = false;
static bool g_ref_column_shift = false;
// Mode 42: only patch binds whose render target is the one the view projection is bound for most
// often (learned by mode 40), to tell "this is the pass that draws the visible geometry" apart
// from "the same pool is reused by seven other passes".
static bool g_ref_only_rt = false;
static uint64_t g_p42_rt = 0;
// Mode 42: two rounds of guessing which element carries the clip x offset have failed, so dump the
// live block once per selected render target instead. The canonical form is the one the shift
// formulas assume, so raw + canonical + TAA reference side by side answers the question directly:
// a w row of (0,0,-1,0) or (0,0,a,b) with nothing in the other rows means M*v and the x offset
// belongs in row 0; if the perspective term sits in a column instead, it is v*M and the offset
// belongs in column 0 (mode 41's convention).
static uint64_t g_p42_dumped_rt = 0;
// -1 = use the pass that carries the view projection most often (mode 42 default). 0..7 selects
// that entry of the mode 40 report instead, so every candidate pass can be tried in one session
// through the fourth field of matjit.txt: "42 400 0 3".
static int g_p42_idx = -1;
// The pass index has to be read while mode 40 is running (that is the only mode whose report
// rewrites g_p42_rt), so it is kept separately from the mode 42 parsing above.
static int g_p42_want_idx = -1;
// Mode 44: patch every pass the report counts more than a couple of thousand times instead of one
// index. The two heavy passes are the only candidates for "the geometry pass", and a frame that
// rasterises into several targets at once (colour + gbuffer, or depth prepass + colour) has to be
// shifted in all of them or the shift shows up as a depth/colour mismatch, not as a translation.
static bool g_p42_pair_big = false;
// Mode 45: same as 44 but without the "heavy" threshold, i.e. every pass that binds the view
// projection. Testing whether the residual shimmer is a pass the 2000-count cut dropped.
static bool g_p42_all = false;
static uint64_t g_p42_sel[8] = {};        // the single selected pass
static int g_p42_sel_n = 0;

static bool P42Selected(uint64_t rt)
{
   if (g_p42_pair_big)
   {
      for (int i = 0; i < g_p42_big_n; ++i)
         if (g_p42_big[i] == rt)
            return true;
      return false;
   }
   for (int i = 0; i < g_p42_sel_n; ++i)
      if (g_p42_sel[i] == rt)
         return true;
   return false;
}

static bool P42HasSelection(void)
{
   return g_p42_pair_big ? (g_p42_big_n > 0) : (g_p42_sel_n > 0);
}

// DLSS is told the jitter in pixels and compensates for it, so the sign of the shift has to match
// its convention exactly; the wrong one turns the accumulation into blur instead of detail. The
// direction is measured, not derived: jitsign.txt = 1 negates both axes, 2 negates x only.
static float g_ref_sign[2] = { 1.0f, 1.0f };

static void ApplyRefSign(float* dx, float* dy)
{
   *dx *= g_ref_sign[0];
   *dy *= g_ref_sign[1];
}

// Writes the shifted copy of canonical "ref" (v*M: col 0 = X, col 1 = Y, col 2 = Z, col 3 = W)
// into "out", in the orientation the pool stores it (transposed or not).
static void BuildShiftedRef(const float* ref, float* out, bool transposed, float dx, float dy)
{
   ApplyRefSign(&dx, &dy);
   if (g_ref_swap_axes)
   {
      const float t = dx;
      dx = dy;
      dy = t;
   }
   // Built from the canonical reference matrix, not from what the pool currently holds. With a
   // constant offset the two are the same, but the jitter changes dx every frame, and
   // "current + dx" would then accumulate last frame's shift on top of this frame's.
   float shifted[16];
   memcpy(shifted, ref, 64);
   if (g_ref_column_shift)
   {
      // v*M: clip x is column 0, w is column 3.
      for (int r = 0; r < 4; ++r)
      {
         shifted[r * 4 + 0] += dx * ref[r * 4 + 3];
         shifted[r * 4 + 1] += dy * ref[r * 4 + 3];
      }
   }
   else
   {
      for (int col = 0; col < 4; ++col)
      {
         shifted[0 * 4 + col] += dx * ref[12 + col];
         shifted[4 + col] += dy * ref[12 + col];
      }
   }
   for (int r = 0; r < 4; ++r)
      for (int col = 0; col < 4; ++col)
         out[r * 4 + col] = transposed ? shifted[col * 4 + r] : shifted[r * 4 + col];
}

static void PatchRefBlock(const float* ref, float* m, bool transposed, float dx, float dy)
{
   float out[16];
   BuildShiftedRef(ref, out, transposed, dx, dy);
   memcpy(m, out, 64);
}


// Identification: remember a block the ref38 writer just patched. Stores the unjittered and
// the written bytes, so the very first steady-state pass recognises "this is still our value"
// even if the engine has not rewritten the block yet.
static void StickyRecord(uint64_t handle, uint64_t offset, const float* pristine,
   const float* written, int transposed)
{
   if (g_sticky_n != 0)
      return;
   LONG staged = g_sticky_staged;
   if (staged >= 4)
      return;
   for (LONG i = 0; i < staged; ++i)
      if (g_sticky[i].handle == (LONG64)handle && g_sticky[i].offset == (LONG64)offset)
         return;
   StickyCam& s = g_sticky[staged];
   memset(&s, 0, sizeof(s));
   s.handle = (LONG64)handle;
   s.offset = (LONG64)offset;
   s.state = 0;
   s.transposed = transposed;
   s.last_frame = -1;
   memcpy(s.last_ref, pristine, 64);
   memcpy(s.last_written, written, 64);
   s.written_valid = 1;
   InterlockedExchange(&g_sticky_staged, staged + 1);
}

// The engine's constant pool is not necessarily the same buffer from frame to frame: the
// identification keeps finding the camera at offset 0 under a different handle every time, which
// reads like a rotating (or per frame) upload buffer. Rejecting those maps would make the sticky
// set useless, so a map whose handle is unknown is accepted when the bytes at the recorded offset
// still look like the recorded matrix - that keeps "same layout, different pool" working and
// still refuses to write into an unrelated object.
static bool StickyLooksLikeRef(const float* m, const float* ref)
{
   for (int i = 0; i < 16; ++i)
   {
      const float scale = (fabsf(ref[i]) > 1.0f) ? fabsf(ref[i]) : 1.0f;
      if (fabsf(m[i] - ref[i]) > 0.02f * scale)
         return false;
   }
   return true;
}

// Steady state: one block, one shift, straight off the bytes the engine just uploaded. Runs on
// every map that covers the block, because the engine maps the pool thousands of times per frame
// and a later upload overwrites an earlier patch.
static void StickyRefreshReference(uint8_t* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, LONG frame)
{
   const LONG n = g_sticky_n;
   if (n <= 0 || base == nullptr || region_size == 0)
      return;
   if (g_sticky_ref_frame == frame)
      return;
   InterlockedIncrement(&g_sticky_regions);
   for (LONG i = 0; i < n && i < 4; ++i)
   {
      StickyCam& s = g_sticky[i];
      if (s.state != 1)
         continue;
      const uint64_t off = (uint64_t)s.offset;
      if (off < region_offset || off + 64ull > region_offset + region_size)
      {
         InterlockedIncrement(&g_sticky_miss_region);
         continue;
      }
      const float* m = (const float*)(base + (off - region_offset));
      if (s.handle != (LONG64)handle)
      {
         // Unknown pool (see StickyLooksLikeRef): only take it over when the content proves it is
         // the same matrix, otherwise this is somebody else's data at the same offset.
         InterlockedIncrement(&g_sticky_miss_handle);
         if (!StickyLooksLikeRef(m, s.last_ref))
         {
            InterlockedIncrement(&g_sticky_miss_content);
            continue;
         }
         InterlockedExchange64(&s.handle, (LONG64)handle);
      }
      // This is the frame's unjittered view projection: the engine has just uploaded it and the
      // writer has not touched this block yet. Handing it to the ref38 writer is what replaces the
      // GPU readback (camread.txt), which a player's install never has.
      float canonical[16];
      for (int r = 0; r < 4; ++r)
         for (int c = 0; c < 4; ++c)
            canonical[r * 4 + c] = s.transposed ? m[c * 4 + r] : m[r * 4 + c];
      memcpy(&g_taa_cb[kRefWindow], canonical, 64);
      PublishJitRef(canonical);   // 65: readers take the seqlock copy, never this array
      if (g_taa_cb_len < kRefWindow + 16)
         InterlockedExchange(&g_taa_cb_len, kTaaCbMax);
      memcpy(s.last_ref, m, 64);
      InterlockedExchange(&s.last_frame, frame);
      InterlockedExchange(&g_sticky_ref_frame, frame);
      InterlockedIncrement(&g_sticky_writes);
      return;
   }
}

// A block that already carries the shift must not be shifted again. The same 64 bytes are covered
// by many bind entries (same memory, different (handle, first, slot) combinations), so remembering
// "what this bind wrote" is not enough: with mode 42 the same matrix was shifted once per alias,
// and at 64 pixels the accumulated offset threw the whole scene off screen. This compares against
// the reference matrix with the shift already applied, so the answer does not depend on which bind
// is asking.
static bool RefAlreadyShifted(const float* ref, const float* m, bool transposed, float dx, float dy)
{
   ApplyRefSign(&dx, &dy);
   if (g_ref_swap_axes)
   {
      const float t = dx;
      dx = dy;
      dy = t;
   }
   float out[16];
   memcpy(out, ref, 64);
   if (g_ref_column_shift)
   {
      for (int r = 0; r < 4; ++r)
      {
         out[r * 4 + 0] += dx * ref[r * 4 + 3];
         out[r * 4 + 1] += dy * ref[r * 4 + 3];
      }
   }
   else
   {
      for (int col = 0; col < 4; ++col)
      {
         out[0 * 4 + col] += dx * ref[12 + col];
         out[4 + col] += dy * ref[12 + col];
      }
   }
   for (int r = 0; r < 4; ++r)
      for (int col = 0; col < 4; ++col)
      {
         const float want = transposed ? out[col * 4 + r] : out[r * 4 + col];
         const float have = m[r * 4 + col];
         const float scale = (fabsf(want) > 1.0f) ? fabsf(want) : 1.0f;
         if (fabsf(have - want) > 1e-5f * scale)
            return false;
      }
   return true;
}
static LONG g_ref37_blocks = 0;
static LONG g_ref37_hits = 0;
static LONG g_ref37_written = 0;

static int PatchSceneCbRef37Window(void* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, float dx, float dy)
{
   if (g_patch_off != 0)   // 55: see g_patch_off
      return 0;
   if (g_taa_cb_len < kRefWindow + 16)
      return 0;
   float ref[16];
   SnapshotJitRef(ref);   // 65: one consistent generation for the whole map
   uint8_t* bytes = (uint8_t*)base;
   int written = 0;
   for (int i = 0; i < g_scene_bind_count; ++i)
   {
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle)
         continue;
      const uint64_t off = (uint64_t)bind.first * 16ull;
      uint32_t count = (bind.num > 0) ? bind.num : 1u;
      if (count > 16u)
         count = 16u;
      const uint64_t end = off + (uint64_t)count * 16ull;
      if (off < region_offset || end > region_offset + region_size)
         continue;

      for (uint32_t k = 0; k < count; ++k)
      {
         float* m = (float*)(bytes + (off - region_offset) + (uint64_t)k * 16ull);
         const float direct = ScoreAgainstRefWindow(m, ref, false);
         const float flipped = ScoreAgainstRefWindow(m, ref, true);
         InterlockedIncrement(&g_ref37_blocks);
         const bool transposed = (flipped < direct);
         if ((transposed ? flipped : direct) > 0.004f)
            continue;
         InterlockedIncrement(&g_ref37_hits);
         if (bind.state == 1 && memcmp(m, bind.value, 64) == 0)
            break;
         PatchRefBlock(ref, m, transposed, dx, dy);
         memcpy(bind.value, m, 64);
         bind.state = 1;
         ++written;
         ++g_ref37_written;
         if (DiagBindLogWanted())
            DiagLogF("MATJIT ref37 slot=%d first=%u k=%u off=%llu transposed=%d rt=%llX",
               bind.slot, bind.first, k, (unsigned long long)(off + (uint64_t)k * 16ull),
               (int)transposed, (unsigned long long)bind.rt0);
         break;
      }
   }
   return written;
}

static void LogRef37Probe(void)
{
   DiagLogF("MATJIT ref37 blocks=%ld hits=%ld wrote=%ld len=%ld",
      (long)g_ref37_blocks, (long)g_ref37_hits, (long)g_ref37_written, (long)g_taa_cb_len);
   g_ref37_blocks = 0;
   g_ref37_hits = 0;
   g_ref37_written = 0;
}

// Mode 38: mode 36/37 located the block (TAA cb window 60, stored transposed) but mode 37 crashed
// because it wrote whenever a block scored close in whichever orientation won the comparison, even
// with a zero offset. One wrong orientation call turns the engine's own matrix into garbage.
// This writer refuses to guess: the orientation is voted on once per frame and is only accepted
// when the two orientations are separated by 100x. A frame without a decision writes nothing, a
// zero offset writes nothing, and a block is only written when it matches in the decided
// orientation. Writes repeat on every map of the frame (idempotent through bind.value), because
// the engine maps the pool thousands of times and an earlier patch is overwritten later.
static LONG g_ref38_blocks = 0;
static LONG g_ref38_direct = 0;
static LONG g_ref38_flipped = 0;
static LONG g_ref38_hits = 0;
static LONG g_ref38_written = 0;

// 86: per frame budget for the mode 38 sweep, and the cheap prefilter (fastskip.txt, on by
// default: it changes no verdict, see ScanPrefilterRejects). One 4K identify window scored
// 1.7e8 blocks - every map of the pool re-scored every bind entry - and blocked the main
// thread for the whole window.
static constexpr LONG   kMaxScanBlkIdentify = 524288;
static constexpr double kMaxScanMsIdentify  = 8.0;
static constexpr LONG   kMaxScanBlkSteady   = 262144;
static constexpr double kMaxScanMsSteady    = 1.5;
static volatile LONG   g_scan_budget_frame = -1;
static volatile LONG   g_scan_blk_frame = 0;
static volatile LONG   g_scan_roll_lock = 0;
static LARGE_INTEGER   s_scan_freq = {};
static volatile LONG   g_scan_budget_stop = 0;
static volatile LONG   g_scan_trunc_frame = -1;
static volatile LONG   g_scan_budget_hits = 0;
static volatile LONG   g_scan_fastskip_drops = 0;
static volatile LONG   g_scan_fastskip = -1;  // fastskip.txt = 0 turns the prefilter off (-1 = not read yet)
static volatile LONG   g_scan_bind_cursor = 0;

// A matching block is within 1e-3 of the reference on every element, and the gate also needs
// the other orientation to be 2e-2 away, so the four diagonal elements - the only ones a
// transpose leaves in place - are a free necessary condition for both orientations. Rejecting
// on them can only drop blocks that would have failed the gate anyway.
static bool ScanPrefilterRejects(const float* m, const float* ref)
{
   for (int i = 0; i < 16; i += 5)
   {
      const float v = m[i];
      if (v != v || fabsf(v) > 1e12f)
         return true;
      const float r = ref[i];
      const float scale = (fabsf(r) > 1.0f) ? fabsf(r) : 1.0f;
      if (fabsf(v - r) / scale > 0.02f)
         return true;
   }
   return false;
}

// 98: Mode 40 hit table, declared before PatchSceneCbRef38Window because mode 38 feeds it for
// instant p42 promotion. g_p40_rt_lock serialises access across unmap threads.
static volatile LONG g_p40_rt_lock = 0;
static uint64_t g_p40_hit_rt[8] = {};
static LONG g_p40_hit_rt_cnt[8] = {};
static int g_p40_hit_rt_n = 0;
static uint8_t g_p40_hit_rt_dsv[8] = {};
static LONG g_p40_warm_frames = 0;

static int PatchSceneCbRef38Window(void* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, float dx, float dy)
{
   // 55: A/B reference state. Checked before the offset so a run with patch_off.txt=1 proves the
   // picture is clean without the jitter also being zero.
   if (g_patch_off != 0)
      return 0;
   if (JitterForcedOff())
      return 0;
   // px == 0 means "leave the image alone". Writing then can only damage engine state.
   if (dx == 0.0f && dy == 0.0f)
      return 0;
   if (g_taa_cb_len < kRefWindow + 16)
      return 0;

   // 86/90: the budget is per frame using each thread's actual CPU time inside
   // PatchSceneCbRef38Window (zero inter-call frame time, zero cross-thread inflation).
   // Stop is sticky for the rest of the frame.
   const LONG scan_frame = g_pass_frame_id;
   const bool scan_ident = (g_sticky_identify != 0);
   const LONG max_blk = scan_ident ? kMaxScanBlkIdentify : kMaxScanBlkSteady;
   const double max_ms = scan_ident ? kMaxScanMsIdentify : kMaxScanMsSteady;
   if (s_scan_freq.QuadPart == 0)
   {
      LARGE_INTEGER freq = {};
      QueryPerformanceFrequency(&freq);
      InterlockedExchange64(&s_scan_freq.QuadPart, freq.QuadPart);
   }
   LARGE_INTEGER scan_t0 = {};
   QueryPerformanceCounter(&scan_t0);
   if (InterlockedCompareExchange(&g_scan_budget_frame, 0, 0) != scan_frame)
   {
      while (InterlockedCompareExchange(&g_scan_roll_lock, 1, 0) != 0)
         YieldProcessor();
      if (g_scan_budget_frame != scan_frame)
      {
         InterlockedExchange(&g_scan_blk_frame, 0);
         InterlockedExchange(&g_scan_budget_stop, 0);
         MemoryBarrier();
         InterlockedExchange(&g_scan_budget_frame, scan_frame);
      }
      InterlockedExchange(&g_scan_roll_lock, 0);
   }
   static thread_local LONG s_tl_scan_frame = -1;
   static thread_local LONGLONG s_tl_scan_qpc = 0;
   if (s_tl_scan_frame != scan_frame)
   {
      s_tl_scan_frame = scan_frame;
      s_tl_scan_qpc = 0;
   }
   if (g_scan_budget_stop != 0)
      return 0;
   if (s_scan_freq.QuadPart > 0)
   {
      const double pre_ms = (double)s_tl_scan_qpc * 1000.0 / (double)s_scan_freq.QuadPart;
      if (pre_ms >= max_ms)
      {
         InterlockedExchange(&g_scan_budget_stop, 1);
         InterlockedExchange(&g_scan_trunc_frame, scan_frame);
         if (InterlockedIncrement(&g_scan_budget_hits) == 1)
            StickyLog("[Luma] SR: scan budget hit (%ld blocks, %.2f ms), sweep deferred",
               (long)g_scan_blk_frame, pre_ms);
         return 0;
      }
   }
   struct ScanCpuGuard
   {
      LONGLONG t0;
      LONGLONG& accum;
      ~ScanCpuGuard()
      {
         LARGE_INTEGER end = {};
         QueryPerformanceCounter(&end);
         const LONGLONG dt = end.QuadPart - t0;
         if (dt > 0)
            accum += dt;
      }
   } scan_cpu_guard{ scan_t0.QuadPart, s_tl_scan_qpc };
   // While the published table delivers a shift, a block that fails the gate may still be the
   // reference plus that shift (the RefAlreadyShifted branch below), so the prefilter is only
   // allowed when no shift is being delivered.
   if (g_scan_fastskip < 0)
   {
      FILE* fastskip_fp = nullptr;
      LONG fastskip_v = 1;
      if (SwitchOpen(&fastskip_fp, "fastskip.txt", "r"))
      {
         int fastskip_tmp = 1;
         if (fscanf_s(fastskip_fp, "%d", &fastskip_tmp) == 1)
            fastskip_v = (fastskip_tmp != 0) ? 1 : 0;
         fclose(fastskip_fp);
      }
      InterlockedExchange(&g_scan_fastskip, fastskip_v);
   }
   const bool scan_fastskip = (g_scan_fastskip != 0) &&
      !(g_sticky_identify != 0 && StickyTableLive() != nullptr);

   // 69: with scanwin.txt the sweep only learns inside the scan window (see g_scan_win).
   // 80: a rescan over a live table leaves the sweep as the only writer, and it writes a couple of
   // hundred blocks out of the ~30k covers a frame holds - a few percent of the copy set, which is
   // the "half a copy set is worse than none" of 67. It learns instead, and the table delivers once
   // the new one is committed. rescanstore.txt = 1 restores the old behaviour for a same boot A/B.
   const bool rescan_learn_only = (g_rescan_store == 0 && g_sticky_identify != 0 &&
      g_sticky_enable == 2 && StickyTableLive() != nullptr);
   const bool sweep_store = (g_sweep_off == 0) &&
      !(g_scan_win != 0 && g_sticky_identify != 0) && !rescan_learn_only;

   float ref[16];
   SnapshotJitRef(ref);   // 65: one consistent generation for the whole map
   uint8_t* bytes = (uint8_t*)base;
   int written = 0;
   uint32_t raw_iter = 0;
   LONG local_fastskip = 0;
   LONG local_blk = 0;
   LONG local_ref38_blocks = 0;
   LONG local_probe_blocks = 0;
   const int n_binds = g_scene_bind_count;
   const int start_i = (n_binds > 0) ? (int)((uint32_t)InterlockedCompareExchange(&g_scan_bind_cursor, 0, 0) % (uint32_t)n_binds) : 0;
   int next_step = 0;
   for (int step = 0; step < n_binds; ++step)
   {
      next_step = step;
      if (g_scan_budget_stop != 0)
         break;
      const int i = (start_i + step) % n_binds;
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle)
         continue;
      const uint64_t off = (uint64_t)bind.first * 16ull;
      uint32_t count = (bind.num > 0) ? bind.num : 1u;
      if (count > 16u)
         count = 16u;
      const uint64_t end = off + (uint64_t)count * 16ull;
      if (off < region_offset || end > region_offset + region_size)
         continue;
      if (g_ref_only_rt && P42HasSelection() && !P42Selected(bind.rt0) &&
          (g_sticky_identify == 0 || g_shit_scan.n > 0 || g_ident_probe_p42drop >= 128))
         continue;

      for (uint32_t k = 0; k < count; ++k)
      {
         if (g_scan_budget_stop != 0)
            break;
         if (((++raw_iter) & 0x7FFu) == 0u && s_scan_freq.QuadPart > 0)
         {
            LARGE_INTEGER scan_now = {};
            QueryPerformanceCounter(&scan_now);
            const LONGLONG dt = scan_now.QuadPart - scan_t0.QuadPart;
            const LONGLONG total_qpc = s_tl_scan_qpc + ((dt > 0) ? dt : 0);
            const double elapsed_ms = (double)total_qpc * 1000.0 / (double)s_scan_freq.QuadPart;
            if (elapsed_ms >= max_ms)
            {
               InterlockedExchange(&g_scan_budget_stop, 1);
               InterlockedExchange(&g_scan_trunc_frame, scan_frame);
               if (InterlockedIncrement(&g_scan_budget_hits) == 1)
                  StickyLog("[Luma] SR: scan budget hit (%ld blocks, %.2f ms), sweep deferred",
                     (long)g_scan_blk_frame, elapsed_ms);
               break;
            }
         }
         float* m = (float*)(bytes + (off - region_offset) + (uint64_t)k * 16ull);
         if (scan_fastskip && ScanPrefilterRejects(m, ref))
         {
            ++local_fastskip;
            continue;
         }
         ++local_blk;
         if ((local_blk & 0xFF) == 0)
         {
            InterlockedExchangeAdd(&g_scan_blk_frame, local_blk);
            const LONG total_blk = InterlockedCompareExchange(&g_scan_blk_frame, 0, 0);
            local_blk = 0;
            double elapsed_ms = 0.0;
            if (s_scan_freq.QuadPart > 0)
            {
               LARGE_INTEGER scan_now = {};
               QueryPerformanceCounter(&scan_now);
               const LONGLONG dt = scan_now.QuadPart - scan_t0.QuadPart;
               const LONGLONG total_qpc = s_tl_scan_qpc + ((dt > 0) ? dt : 0);
               elapsed_ms = (double)total_qpc * 1000.0 / (double)s_scan_freq.QuadPart;
            }
            if (elapsed_ms >= max_ms || total_blk >= max_blk)
            {
               InterlockedExchange(&g_scan_budget_stop, 1);
               InterlockedExchange(&g_scan_trunc_frame, scan_frame);
               if (InterlockedIncrement(&g_scan_budget_hits) == 1)
                  StickyLog("[Luma] SR: scan budget hit (%ld blocks, %.2f ms), sweep deferred",
                     (long)total_blk, elapsed_ms);
               break;
            }
         }
         const float direct = ScoreAgainstRefWindow(m, ref, false);
         const float flipped = ScoreAgainstRefWindow(m, ref, true);
         ++local_ref38_blocks;

         // Both copies of this matrix live in the pool (one as stored, one transposed), so the
         // orientation is only trusted when the other one is 100x worse. A block that scores low
         // in both orientations, or low in one but not clearly better, is left alone.
         const bool is_flipped = (flipped < direct);
         const float good = is_flipped ? flipped : direct;
         const float bad = is_flipped ? direct : flipped;
         // 68: as the only writer the sweep has to hold the same identity the delivery does
         // (1e-3, refeps.txt), otherwise it re-opens the 0.1%~2% channel 67 closed.
         const float sweep_eps = (g_sweep_sole != 0 || g_sweep_tight != 0) ? ((float)g_ref_match_x1e6 * 1e-6f) : 0.002f;
         const bool gate_ok = !(good > sweep_eps || bad < 0.02f || bad < good * 100.0f);
         // 57: sampled before the pass filter so the failure line can tell "the filter dropped it"
         // apart from "no block was anywhere near the reference".
         if (g_sticky_identify != 0)
         {
            ++local_probe_blocks;
            IdentProbeScore(good);
         }
         if (g_ref_only_rt && !P42Selected(bind.rt0))
         {
            if (gate_ok)
            {
               InterlockedIncrement(&g_ident_probe_p42drop);
               if (bind.rt0 != 0 && g_ident_probe_p42drop_rt == 0)
                  InterlockedCompareExchange64(&g_ident_probe_p42drop_rt, (LONG64)bind.rt0, 0);
               // 98: feed the mode 40 hit table from the fresh gate_ok ref so p42 can promote
               // on the first 3D frame instead of waiting for 80 probe frames.
               if (g_p42_big_n == 0 && (bind.p40_frame != scan_frame || bind.p40_vp == 0))
               {
                  bind.p40_frame = scan_frame;
                  bind.p40_vp = 1;
                  while (InterlockedCompareExchange(&g_p40_rt_lock, 1, 0) != 0)
                     YieldProcessor();
                  bool known = false;
                  for (int r = 0; r < g_p40_hit_rt_n; ++r)
                     if (g_p40_hit_rt[r] == bind.rt0)
                     {
                        ++g_p40_hit_rt_cnt[r];
                        if (bind.has_dsv != 0)
                           g_p40_hit_rt_dsv[r] = 1;
                        known = true;
                        break;
                     }
                  if (!known && g_p40_hit_rt_n < 8)
                  {
                     g_p40_hit_rt[g_p40_hit_rt_n] = bind.rt0;
                     g_p40_hit_rt_cnt[g_p40_hit_rt_n] = 1;
                     g_p40_hit_rt_dsv[g_p40_hit_rt_n] = bind.has_dsv;
                     ++g_p40_hit_rt_n;
                  }
                  MemoryBarrier();
                  InterlockedExchange(&g_p40_rt_lock, 0);
               }
            }
            continue;
         }
         if (!gate_ok)
         {
            // 57: a scan now runs while the published table keeps delivering, so this frame's shift
            // has already been written into many blocks and they no longer match the reference.
            // Without this branch a scan over a live table would score every one of them as a miss
            // and learn nothing, which is exactly the FAILED scan=0 of 56. Recognise ref+shift as
            // the address the sweep is after and record it under the orientation it matches.
            if (g_sticky_identify != 0 && g_sticky_enable == 2 && (dx != 0.0f || dy != 0.0f))
            {
               int orient = is_flipped ? 1 : 0;
               bool already = RefAlreadyShifted(ref, m, is_flipped, dx, dy);
               if (!already)
               {
                  already = RefAlreadyShifted(ref, m, !is_flipped, dx, dy);
                  orient = orient ? 0 : 1;
               }
               if (already)
               {
                  StickyTableAdd(handle, off + (uint64_t)k * 16ull, bind.rt0, orient, g_pass_frame_id);
                  InterlockedIncrement(&g_ref38_hits);
                  break;
               }
            }
            continue;
         }
         InterlockedIncrement(is_flipped ? &g_ref38_flipped : &g_ref38_direct);
         InterlockedIncrement(&g_ref38_hits);
         if (g_ref_only_rt && g_p42_dumped_rt != bind.rt0)
         {
            g_p42_dumped_rt = bind.rt0;
            float can[16];
            for (int r = 0; r < 4; ++r)
               for (int col = 0; col < 4; ++col)
                  can[r * 4 + col] = is_flipped ? m[col * 4 + r] : m[r * 4 + col];
            DiagLogF("MATJIT p42 raw=%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f transposed=%d score=%.6f rt=%llX slot=%d first=%u k=%u off=%llu",
               m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7],
               m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15],
               (int)is_flipped, good, (unsigned long long)bind.rt0, bind.slot, bind.first, k,
               (unsigned long long)(off + (uint64_t)k * 16ull));
            DiagLogF("MATJIT p42 can=%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f",
               can[0], can[1], can[2], can[3], can[4], can[5], can[6], can[7],
               can[8], can[9], can[10], can[11], can[12], can[13], can[14], can[15]);
            DiagLogF("MATJIT p42 ref=%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f",
               g_taa_cb[kRefWindow + 0], g_taa_cb[kRefWindow + 1], g_taa_cb[kRefWindow + 2], g_taa_cb[kRefWindow + 3],
               g_taa_cb[kRefWindow + 4], g_taa_cb[kRefWindow + 5], g_taa_cb[kRefWindow + 6], g_taa_cb[kRefWindow + 7],
               g_taa_cb[kRefWindow + 8], g_taa_cb[kRefWindow + 9], g_taa_cb[kRefWindow + 10], g_taa_cb[kRefWindow + 11],
               g_taa_cb[kRefWindow + 12], g_taa_cb[kRefWindow + 13], g_taa_cb[kRefWindow + 14], g_taa_cb[kRefWindow + 15]);
            DiagLogF("MATJIT p42 view=%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f",
               g_taa_cb[4], g_taa_cb[5], g_taa_cb[6], g_taa_cb[7],
               g_taa_cb[8], g_taa_cb[9], g_taa_cb[10], g_taa_cb[11],
               g_taa_cb[12], g_taa_cb[13], g_taa_cb[14], g_taa_cb[15],
               g_taa_cb[16], g_taa_cb[17], g_taa_cb[18], g_taa_cb[19]);
         }
         if (RefAlreadyShifted(ref, m, is_flipped, dx, dy))
         {
            if (g_sticky_identify != 0 && g_sticky_enable == 2)
               StickyTableAdd(handle, off + (uint64_t)k * 16ull, bind.rt0, (int)is_flipped, g_pass_frame_id);
            break;
         }
         float pristine[16];
         memcpy(pristine, m, 64);
         // 67: sweepoff.txt - score, record and commit as usual, but store nothing. The sweep is a
         // full delivery path of its own (it runs on every map, not only in the scan window), so a
         // black frame has to be attributable to exactly one of the two writers.
         if (sweep_store)
            PatchRefBlock(ref, m, is_flipped, dx, dy);
         // Identification window: remember where this pass keeps its view projection, so the
         // steady state can skip the per draw sweep and the camera readback entirely.
         if (g_sticky_identify != 0)
         {
            // jitsticky=2 records every hit into the table (the frame it was written in goes with
            // it: StickyTableCommit keeps only the newest frame, see 52); jitsticky=1 keeps the
            // four slots it uses as a reference matrix source.
            if (g_sticky_enable == 2)
               StickyTableAdd(handle, off + (uint64_t)k * 16ull, bind.rt0, (int)is_flipped, g_pass_frame_id);
            else if (g_sticky_n == 0)
               StickyRecord(handle, off + (uint64_t)k * 16ull, pristine, m, (int)is_flipped);
         }
         memcpy(bind.value, m, 64);
         bind.state = 1;
        if (sweep_store)
        {
            ++written;
            ++g_ref38_written;
            InterlockedIncrement(&g_shit_sweep_wr);
            InterlockedIncrement(&g_frame_geom_jit_writes[(uint32_t)scan_frame & 15u]);
        }
         if (DiagBindLogWanted())
            DiagLogF("MATJIT ref38 slot=%d first=%u k=%u off=%llu score=%.6f transposed=%d rt=%llX",
               bind.slot, bind.first, k, (unsigned long long)(off + (uint64_t)k * 16ull),
               good, (int)is_flipped, (unsigned long long)bind.rt0);
         break;
      }
   }
   if (g_scan_budget_stop != 0 && n_binds > 0)
      InterlockedExchange(&g_scan_bind_cursor, (LONG)((start_i + next_step) % n_binds));
   if (local_fastskip != 0)
      InterlockedExchangeAdd(&g_scan_fastskip_drops, local_fastskip);
   if (local_blk != 0)
      InterlockedExchangeAdd(&g_scan_blk_frame, local_blk);
   if (local_ref38_blocks != 0)
      InterlockedExchangeAdd(&g_ref38_blocks, local_ref38_blocks);
   if (local_probe_blocks != 0)
      InterlockedExchangeAdd(&g_ident_probe_blocks, local_probe_blocks);
   return written;
}

static void LogRef38Probe(void)
{
   DiagLogF("MATJIT ref38 blocks=%ld hits=%ld wrote=%ld direct=%ld flipped=%ld len=%ld",
      (long)g_ref38_blocks, (long)g_ref38_hits, (long)g_ref38_written,
      (long)g_ref38_direct, (long)g_ref38_flipped, (long)g_taa_cb_len);
   g_ref38_blocks = 0;
   g_ref38_hits = 0;
   g_ref38_written = 0;
   g_ref38_direct = 0;
   g_ref38_flipped = 0;
}

// ---------------------------------------------------------------------------
// jitsticky=2 hit table: scan, commit, publish, deliver.
// ---------------------------------------------------------------------------
static StickyTable* StickyTableLive(void)
{
   return (StickyTable*)InterlockedCompareExchangePointer((PVOID volatile*)&g_shit_pub, nullptr, nullptr);
}

// Called from the ref38 writer for every block it hits while the scan window is open. Deduplicates
// in-place on (handle, offset) under a lightweight spinlock so repeated alias binds and multi-frame
// scans never exhaust kStickyTableMax (4096) and mid-frame-truncate the table.
static void StickyTableAdd(uint64_t handle, uint64_t offset, uint64_t rt0, int transposed, LONG frame)
{
   while (InterlockedCompareExchange(&g_shit_scan_lock, 1, 0) != 0)
      YieldProcessor();
   LONG n = g_shit_scan.n;
   if (n > kStickyTableMax)
      n = kStickyTableMax;
   for (LONG k = 0; k < n; ++k)
   {
      if (g_shit_scan.e[k].handle == handle && g_shit_scan.e[k].offset == offset)
      {
         g_shit_scan.e[k].rt0 = rt0;
         g_shit_scan.e[k].transposed = transposed;
         if (frame > g_shit_scan.e[k].frame)
            g_shit_scan.e[k].frame = frame;
         MemoryBarrier();
         InterlockedExchange(&g_shit_scan_lock, 0);
         return;
      }
   }
   if (n < kStickyTableMax)
   {
      g_shit_scan.e[n].handle = handle;
      g_shit_scan.e[n].offset = offset;
      g_shit_scan.e[n].rt0 = rt0;
      g_shit_scan.e[n].transposed = transposed;
      g_shit_scan.e[n].frame = frame;
      InterlockedExchange(&g_shit_scan.n, n + 1);
   }
   MemoryBarrier();
   InterlockedExchange(&g_shit_scan_lock, 0);
}

// First entry whose handle is >= the one asked for. The table is sorted by (handle, offset), so
// every map's blocks are one contiguous run that starts here.
static int StickyLowerBound(const StickyTable* t, LONG n, uint64_t handle)
{
   int lo = 0;
   int hi = (int)n;
   while (lo < hi)
   {
      const int mid = (lo + hi) / 2;
      if (t->e[mid].handle < handle)
         lo = mid + 1;
      else
         hi = mid;
   }
   return lo;
}

// The table stores the pool's orientation, the reference window is canonical. Comparing in both
// orientations afterwards is what lets one entry serve whichever alias reports it.
//
// 66 / 65 §5.2: the tolerance is the identity test's whole discriminating power, so it is not a
// "close enough" number any more. The old 2% accepted any block whose canonical form sat within 2%
// of the reference, and two different draws of the same scene routinely differ by ~1.5% (a cascade
// projection, a slightly different fov, the previous frame's camera while it is turning 5~20% a
// frame). When a recycled table entry pointed at one of those, the gate answered "this is the
// reference", PatchRefBlock replaced that pass's matrix with ours, and the geometry it draws came
// out as the hard edged black shape of 63/64/66. 1e-3 still swallows everything the same matrix
// can differ by - ~1e-7 between two uploads of one VP, and up to 6e-4 between two consecutive
// jitter offsets - while nothing else in the pool lives in that band.
static float StickyCanonDelta(const float* ref, const float* m, bool transposed)
{
   float worst = 0.0f;
   for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c)
      {
         const float have = transposed ? m[c * 4 + r] : m[r * 4 + c];
         const float want = ref[r * 4 + c];
         const float scale = (fabsf(want) > 1.0f) ? fabsf(want) : 1.0f;
         const float d = fabsf(have - want) / scale;
         if (d > worst)
            worst = d;
      }
   return worst;
}

// Only the all-or-nothing pre-gate still asks the loose question ("could this be decided at all");
// the delivery decision below uses StickyCanonDelta against kRefMatchEps.
static bool StickyCanonLooksLikeRef(const float* ref, const float* m, bool transposed)
{
   return StickyCanonDelta(ref, m, transposed) <= 0.02f;
}

// Sorts the scan, drops the duplicates, publishes into the next round-robin buffer.
static LONG StickyTableCommit(LONG frame)
{
   while (InterlockedCompareExchange(&g_shit_scan_lock, 1, 0) != 0)
      YieldProcessor();
   struct ScanLockGuard
   {
      ~ScanLockGuard()
      {
         MemoryBarrier();
         InterlockedExchange(&g_shit_scan_lock, 0);
      }
   } scan_lock_guard;
   LONG n = g_shit_scan.n;
   if (n > kStickyTableMax)
      n = kStickyTableMax;
   if (n <= 0)
   {
      // 57: a scan that learned nothing must not take the published table down. Whatever the old
      // table still covers is the only jitter source at that moment, and dropping it here is what
      // handed the picture to the sweep for the rest of the session (56: 39% of the run).
      return 0;
   }
   StickyHit* e = g_shit_scan.e;
   // 52: only the LAST scan frame's writes describe where the pool is now. The engine uploads each
   // frame into a different run of the upload ring, so four scan frames are four frames of
   // addresses and on any live frame three quarters of them hold some other draw's constants.
   // Publishing that union is what made n=1621 (four frames of ~405) and what the delivery loop
   // then charged as must-miss content. Keep one frame: the addresses the full pool sweep really
   // wrote, which is the same set mode 38 patched through.
   // 92: keep the newest even AND newest odd scan frames so both double-buffered CB pool
   // parities are retained (~550 entries, well under kStickyTableMax=4096) instead of leaving
   // alternating frames uncovered.
   // 97: track them per handle so a scan continued across frames keeps every handle's own
   // newest even/odd pair instead of dropping an earlier handle's frame.
   struct HandleParity
   {
      uint64_t handle;
      LONG newest_even;
      LONG newest_odd;
      bool has_even;
      bool has_odd;
   };
   HandleParity hp[kStickyHandlesMax] = {};
   int hp_n = 0;
   bool hp_overflow = false;
   LONG newest_even = 0;
   LONG newest_odd = 0;
   bool have_even = false;
   bool have_odd = false;
   for (LONG i = 0; i < n; ++i)
   {
      const uint64_t h = e[i].handle;
      HandleParity* slot = nullptr;
      for (int j = 0; j < hp_n; ++j)
         if (hp[j].handle == h)
         {
            slot = &hp[j];
            break;
         }
      if (slot == nullptr)
      {
         if (hp_n < kStickyHandlesMax)
         {
            slot = &hp[hp_n++];
            slot->handle = h;
         }
         else
            hp_overflow = true;
      }
      if (slot != nullptr)
      {
         if ((e[i].frame & 1) == 0)
         {
            if (!slot->has_even || e[i].frame > slot->newest_even)
            {
               slot->newest_even = e[i].frame;
               slot->has_even = true;
            }
         }
         else
         {
            if (!slot->has_odd || e[i].frame > slot->newest_odd)
            {
               slot->newest_odd = e[i].frame;
               slot->has_odd = true;
            }
         }
      }
      if ((e[i].frame & 1) == 0)
      {
         if (!have_even || e[i].frame > newest_even)
         {
            newest_even = e[i].frame;
            have_even = true;
         }
      }
      else
      {
         if (!have_odd || e[i].frame > newest_odd)
         {
            newest_odd = e[i].frame;
            have_odd = true;
         }
      }
   }
   LONG keep = 0;
   for (LONG i = 0; i < n; ++i)
   {
      bool keep_entry = false;
      if (hp_overflow)
      {
         keep_entry = (have_even && e[i].frame == newest_even) ||
            (have_odd && e[i].frame == newest_odd);
      }
      else
      {
         const HandleParity* slot = nullptr;
         for (int j = 0; j < hp_n; ++j)
            if (hp[j].handle == e[i].handle)
            {
               slot = &hp[j];
               break;
            }
         if (slot != nullptr)
            keep_entry = (slot->has_even && e[i].frame == slot->newest_even) ||
               (slot->has_odd && e[i].frame == slot->newest_odd);
      }
      if (keep_entry)
         e[keep++] = e[i];
   }
   n = keep;
   if (n <= 0)
   {
      // 57: same as above - keep the previous table published.
      return 0;
   }
   // 67: coverage consistency (tableunion.txt). w75 showed what an incomplete set costs: restricting
   // the delivery to one rt0 rank left half of the copies of the same view projection unshifted and
   // produced 16~24% black frames against 0~1% when every entry was written. Keeping only the newest
   // scan frame (52) means a rebuild can come back with fewer entries than the table it replaces, and
   // every copy that loses its entry then stays unpatched while its siblings are shifted. Merging the
   // outgoing table back in makes the coverage monotone; an entry whose bytes no longer hold the
   // reference fails the delivery's identity test and costs one comparison.
   if (g_table_union != 0)
   {
      StickyTable* prev = StickyTableLive();
      if (prev != nullptr && prev->n > 0)
      {
         const LONG room = kStickyTableMax - n;
         LONG take = prev->n;
         if (take > room)
            take = room;
         for (LONG i = 0; i < take; ++i)
            e[n + i] = prev->e[i];
         n += take;
      }
   }
   // Shell sort: no allocator and no <algorithm> dependency, and 4096 entries cost a few ms once
   // per rebuild, on a frame that is already running the expensive sweep.
   for (LONG gap = n / 2; gap > 0; gap /= 2)
      for (LONG i = gap; i < n; ++i)
      {
         const StickyHit tmp = e[i];
         LONG j = i;
         while (j >= gap && (e[j - gap].handle > tmp.handle ||
            (e[j - gap].handle == tmp.handle && e[j - gap].offset > tmp.offset)))
         {
            e[j] = e[j - gap];
            j -= gap;
         }
         e[j] = tmp;
      }
   LONG out = 0;
   for (LONG i = 0; i < n; ++i)
   {
      if (out > 0 && e[out - 1].handle == e[i].handle && e[out - 1].offset == e[i].offset)
         continue;
      e[out++] = e[i];
   }
   // 56: this table's pass mix, as the three render targets that carry most of its entries. Picked
   // here rather than at the diag line because it never changes while the table lives, and because
   // the delivery side only needs to know which bucket an entry falls in.
   {
      uint64_t v[8] = {};
      LONG vc[8] = {};
      int nv = 0;
      for (LONG i = 0; i < out; ++i)
      {
         int slot = -1;
         for (int r = 0; r < nv; ++r)
            if (v[r] == e[i].rt0)
            {
               slot = r;
               break;
            }
         if (slot < 0 && nv < 8)
         {
            slot = nv;
            v[nv] = e[i].rt0;
            vc[nv] = 0;
            ++nv;
         }
         if (slot >= 0)
            ++vc[slot];
      }
      for (int r = 0; r < 3; ++r)
      {
         int best = -1;
         for (int q = 0; q < nv; ++q)
            if (vc[q] > 0 && (best < 0 || vc[q] > vc[best]))
               best = q;
         if (best < 0)
         {
            g_shit_rt[r] = 0;
            g_shit_rt_cnt[r] = 0;
            continue;
         }
         g_shit_rt[r] = v[best];
         g_shit_rt_cnt[r] = vc[best];
         vc[best] = 0;
      }
   }
   // 93: build deduplicated handle table directly inside the atomically published StickyTable.
   LONG hcnt = 0;
   StickyHandleInfo htmp[kStickyHandlesMax] = {};
   for (LONG i = 0; i < out; )
   {
      const uint64_t cur_h = e[i].handle;
      LONG j = i + 1;
      while (j < out && e[j].handle == cur_h)
         ++j;
      if (hcnt < kStickyHandlesMax)
      {
         LONG tr_votes = 0;
         uint64_t h_max_off = 0;
         for (LONG k = i; k < j; ++k)
         {
            if (e[k].transposed != 0)
               ++tr_votes;
            if (e[k].offset > h_max_off)
               h_max_off = e[k].offset;
         }
         uint8_t slot = 3;
         for (int r = 0; r < 3; ++r)
         {
            if (g_shit_rt_cnt[r] != 0 && e[i].rt0 == g_shit_rt[r])
            {
               slot = (uint8_t)r;
               break;
            }
         }
         htmp[hcnt].handle = cur_h;
         htmp[hcnt].rt0 = e[i].rt0;
         htmp[hcnt].transposed = (tr_votes * 2 >= (j - i)) ? 1 : 0;
         htmp[hcnt].rt_slot = slot;
         htmp[hcnt].max_off = (h_max_off <= 0xFFFFFFFFull) ? (uint32_t)h_max_off : 0xFFFFFFFFu;
         ++hcnt;
      }
      i = j;
   }
   StickyTable* dst = &g_shit_buf[g_shit_buf_next];
   memcpy(dst->e, e, sizeof(StickyHit) * (size_t)out);
   memcpy(dst->handles, htmp, sizeof(StickyHandleInfo) * (size_t)hcnt);
   dst->handle_count = hcnt;
   InterlockedExchange(&g_ovf_base_handle_count, hcnt);
   for (int h = 0; h < kStickyHandlesMax; ++h)
   {
      InterlockedExchange(&g_hdl_max_off[h],
         (h < hcnt && htmp[h].max_off <= (uint32_t)LONG_MAX) ? (LONG)htmp[h].max_off : 0);
      InterlockedExchange(&g_hdl_logged_commit[h], 0);
      InterlockedExchange(&g_ref_hdl_frame[h], 0);
      InterlockedExchange(&g_ref_hdl_tries[h], 0);
   }
   InterlockedExchange(&dst->n, out);
   InterlockedExchangePointer((PVOID volatile*)&g_shit_pub, (PVOID)dst);
   g_shit_buf_next = (g_shit_buf_next + 1) % kStickyTableBuffers;
   InterlockedExchange(&g_shit_pub_frame, frame);
   InterlockedExchange64(&g_shit_hdl_seen, 0);
   InterlockedExchange64(&g_shit_hdl_seen_prev, 0);
   InterlockedExchange(&g_ovf_cand_count, 0);
   InterlockedExchange64(&g_ovf_probed_mask, 0);
   InterlockedExchange(&g_ovf_watch_until, frame + 12);
   InterlockedExchange(&g_ovf_last_trigger, -1000);
   for (int r = 0; r < 4; ++r)
      InterlockedExchange(&g_shit_hdl_rt_wr[r], 0);
   // 72: tablediag=2 only, one line per entry of the published table (runs once per rebuild, on the
   // frame boundary thread): k = table index the tdf bitmaps use, h = pool handle (low 32 bits),
   // off = byte offset in that pool, rt0 = render target the bind drew into when the sweep recorded
   // it, tr = orientation the sweep voted for, sf = frame the sweep last wrote these bytes.
   if (g_tablediag == 2)
   {
      for (LONG i = 0; i < out; ++i)
      {
         char ent_line[256];
         sprintf_s(ent_line, "[Luma] SR: ent tg=%ld k=%ld h=%08llX off=%llu rt0=%08llX tr=%ld sf=%ld",
            (long)frame, (long)i, (unsigned long long)(e[i].handle & 0xFFFFFFFFull),
            (unsigned long long)e[i].offset, (unsigned long long)(e[i].rt0 & 0xFFFFFFFFull),
            (long)e[i].transposed, (long)e[i].frame);
         reshade::log::message(reshade::log::level::info, ent_line);
      }
   }
   InterlockedExchange(&g_shit_last_cov_frame, frame);
   // A new table starts a new window: the ratio the rebuild trigger reads must describe this table
   // and nothing before it.
   InterlockedExchange(&g_shit_win_cov, 0);
   InterlockedExchange(&g_shit_win_miss, 0);
   InterlockedExchange(&g_shit_stale, 0);
   InterlockedExchange(&g_shit_ref_unconfirmed, 0);
   InterlockedExchange(&g_shit_miss_tick, 0);
   for (int i = 0; i < kShitSeenWords; ++i)
   {
      InterlockedExchange(&g_shit_seen[i], 0);
      InterlockedExchange(&g_shit_seen_prev[i], 0);
   }
   // Clear stale scene binds once the table is published so steady-state unmaps skip them.
   g_scene_bind_count = 0;
   return out;
}

static bool StickyShiftCached(const float* m, LONG frame, float dx, float dy);

// The frame's unjittered view projection, taken from the first table block this frame's maps still
// hold unmodified - the same job StickyRefreshReference does for the four slot path, without
// needing a live four slot entry. Runs before the delivery of the same map and regardless of dx,
// because the camera motion gate reads this reference on frames where nothing is written.
static void StickyTableRefreshRef(uint8_t* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, LONG frame)
{
   if (g_sticky_ref_frame == frame || base == nullptr || region_size == 0)
      return;
   StickyTable* t = StickyTableLive();
   if (t == nullptr)
      return;
   const LONG n = t->n;
   const uint64_t region_end = region_offset + region_size;
   float rdx = 0.0f, rdy = 0.0f;
   const bool have_shift = ComputeFrameMatJitDelta(frame, &rdx, &rdy);
   float cur_ref[16];
   const bool have_cur = (g_taa_cb_len >= kRefWindow + 16) &&
      SnapshotJitRef(cur_ref) && IsValidViewProj(cur_ref);

   // Track up to 8 distinct valid VP candidates in this map so a stray non-main VP at offset 0
   // cannot block 2+ copies of the real main-camera VP later in the same map.
   float cands[8][16];
   int   counts[8] = {};
   int   ncands = 0;
   for (LONG i = StickyLowerBound(t, n, handle); i < n; ++i)
   {
      const StickyHit& h = t->e[i];
      if (h.handle != handle)
         break;
      if (h.offset < region_offset)
         continue;
      if (h.offset + 64ull > region_end)
         break;
      // Liveness only: taking the reference is not a delivery, so it must not enter the ratio.
      InterlockedExchange(&g_shit_last_cov_frame, frame);
      if (i < kStickyTableMax)
         InterlockedOr(&g_shit_seen[i >> 5], (LONG)(1u << (i & 31)));
      const float* m = (const float*)(base + (h.offset - region_offset));
      bool uploaded = false;
      for (int k = 0; k < 16; ++k)
         if (m[k] != 0.0f)
         {
            uploaded = true;
            break;
         }
      if (!uploaded)
         continue;   // nothing uploaded in this slot yet; a later map of this frame will have it
      // Always skip our own shifted stores so we never re-adopt ref+shift.
      if (have_shift && StickyShiftCached(m, frame, rdx, rdy))
      {
         InterlockedIncrement(&g_shit_ref_from_shift);
         continue;
      }
      float can[16];
      for (int r = 0; r < 4; ++r)
         for (int c = 0; c < 4; ++c)
            can[r * 4 + c] = h.transposed ? m[c * 4 + r] : m[r * 4 + c];
      if (!IsValidViewProj(can))
         continue;
      float dx_in = 0.0f, dy_in = 0.0f;
      UnjitterViewProj(can, &dx_in, &dy_in);
      if (fabsf(dx_in) > 0.01f || fabsf(dy_in) > 0.01f)
         continue;

      int match = -1;
      for (int ci = 0; ci < ncands; ++ci)
      {
         bool agree = true;
         for (int k = 0; k < 16; ++k)
         {
            const float scale = (fabsf(cands[ci][k]) > 1.0f) ? fabsf(cands[ci][k]) : 1.0f;
            if (fabsf(can[k] - cands[ci][k]) > 0.002f * scale)
            {
               agree = false;
               break;
            }
         }
         if (agree)
         {
            match = ci;
            break;
         }
      }
      if (match >= 0)
      {
         ++counts[match];
      }
      else if (ncands < 8)
      {
         memcpy(cands[ncands], can, sizeof(can));
         counts[ncands] = 1;
         ++ncands;
      }
   }
   // 92: full-map anti-zombie candidate selection across priority tiers so dormant past-frame
   // VP(N-k) slots in the CB ring cannot beat the current frame's live VP(N).
   int best_k = -1;
   int best_tier = 99;
   for (int ci = 0; ci < ncands; ++ci)
   {
      if (counts[ci] < 2)
         continue;
      const bool is_cur = have_cur && RefMaxDelta(cands[ci], cur_ref) <= 0.001f;
      const bool is_zombie = !is_cur && MatchesJitHist(cands[ci], 0.002f);
      const bool is_cont = !have_cur || ViewProjContinuous(cands[ci], cur_ref);
      int tier = 0;
      if (!is_zombie && is_cont)
         tier = 1;
      else if (!is_zombie && have_cur && SameCameraIntrinsics(cands[ci], cur_ref))
         tier = 2;
      else if (!is_zombie)
         tier = 3;
      else if (counts[ci] >= 8)
         tier = 4;
      else
         continue;
      if (best_k < 0 || tier < best_tier || (tier == best_tier && counts[ci] > counts[best_k]))
      {
         best_k = ci;
         best_tier = tier;
      }
   }
   if (best_k >= 0 && AdoptJitRef(cands[best_k], frame))
   {
      InterlockedExchange(&g_shit_latch_cov, (LONG)g_shit_frame_cov);
      InterlockedExchange(&g_sticky_ref_frame, frame);
      return;
   }
   if (ncands > 0)
      InterlockedIncrement(&g_shit_ref_unconfirmed);
}

// 93: O(handle_count) lookup into the atomically published handle table (typically 8 handles = 1 cache line).
static inline int StickyFindHandleIndex(const StickyTable* t, uint64_t handle)
{
   if (t == nullptr)
      return -1;
   const LONG hc = t->handle_count;
   for (LONG i = 0; i < hc; ++i)
      if (t->handles[i].handle == handle)
         return (int)i;
   return -1;
}

// 94: Anti-zombie priority-tiered handle-level reference refresh. Scans 256B-aligned slots in
// the first 256 KB of a known handle, strictly rejects any previously jittered slot
// (|dx_in| >= 1e-5 or |dy_in| >= 1e-5), collects up to 16 distinct candidates, exits early ONLY
// when an unmistakable Tier-1 live moving camera reaches count >= 4, and otherwise ranks
// candidates across Tiers 1..4 using 256-frame g_jit_hist zombie filtering.
static void HandleRefreshRef(uint8_t* base, uint64_t region_offset, uint64_t region_size,
   const StickyHandleInfo& H, LONG frame, int hidx)
{
   if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame || base == nullptr || region_size < 64ull)
      return;
   // 104: per-handle per-frame call throttle (the pool maps ~1678 times a frame; scanning the
   // first 256 KB for every map is a 206 ms/frame storm). Allow a few late retries in case an
   // uncached handle's first unmap was a non-VP upload.
   LONG tries = 0;
   if (hidx >= 0 && hidx < kStickyHandlesMax)
   {
      const LONG prev_f = InterlockedCompareExchange(&g_ref_hdl_frame[hidx], frame, frame);
      if (prev_f != frame)
      {
         if (InterlockedCompareExchange(&g_ref_hdl_frame[hidx], frame, prev_f) == prev_f)
            InterlockedExchange(&g_ref_hdl_tries[hidx], 1);
         tries = 1;
      }
      else
      {
         tries = InterlockedIncrement(&g_ref_hdl_tries[hidx]);
      }
      if (tries > 8 && tries != 12 && tries != 16 && tries != 24 && tries != 32)
         return;
   }
   const LONG last_ref_f = InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0);
   // 105: rt=1 first-call yield. When the previous frame's reference was latched, let this
   // frame's rt=0 depth pre-pass upload the new camera before rt=1 tries to refresh.
   if (H.rt_slot != 0 && tries == 1 && (last_ref_f > 0 && frame <= last_ref_f + 1))
      return;
   const size_t start_off = (size_t)(((region_offset + 255ull) & ~255ull) - region_offset);
   const size_t reg_sz = (size_t)region_size;
   const size_t cap_end = start_off + (size_t)262144;
   const size_t scan_end = (reg_sz < cap_end) ? reg_sz : cap_end;
   const bool tr = (H.transposed != 0);

   // 104: lazy per-call snapshot of g_jit_hist; taken at most once per call, so the zombie check
   // no longer locks and copies 16 KB inside the candidate loop.
   static thread_local float hist_snap[kJitHistMax][16];
   static thread_local float bad_hist_snap[kBadJitHistMax][16];
   LONG hist_snap_count = 0;
   LONG bad_hist_snap_count = 0;
   bool hist_snap_loaded = false;
   auto matches_hist_local = [&](const float can[16], float eps) -> bool
   {
      if (!hist_snap_loaded)
      {
         while (InterlockedCompareExchange(&g_jit_hist_lock, 1, 0) != 0)
            YieldProcessor();
         hist_snap_count = (g_jit_hist_count <= kJitHistMax) ? g_jit_hist_count : kJitHistMax;
         if (hist_snap_count > 0)
            memcpy(hist_snap, g_jit_hist, (size_t)hist_snap_count * 64u);
         bad_hist_snap_count = (g_bad_vp_hist_count <= kBadJitHistMax) ? g_bad_vp_hist_count : kBadJitHistMax;
         if (bad_hist_snap_count > 0)
            memcpy(bad_hist_snap, g_bad_vp_hist, (size_t)bad_hist_snap_count * 64u);
         InterlockedExchange(&g_jit_hist_lock, 0);
         hist_snap_loaded = true;
      }
      for (LONG k = 0; k < hist_snap_count; ++k)
      {
         if (RefMaxDelta(can, hist_snap[k]) <= eps)
            return true;
      }
      for (LONG k = 0; k < bad_hist_snap_count; ++k)
      {
         if (RefMaxDelta(can, bad_hist_snap[k]) <= eps)
            return true;
      }
      if (g_jit_prev_valid != 0 && RefMaxDelta(can, g_jit_prev_ref) <= eps)
         return true;
      return false;
   };

   float cur_ref[16];
   const bool cur_ok = (g_taa_cb_len >= kRefWindow + 16) &&
      SnapshotJitRef(cur_ref) && IsValidViewProj(cur_ref);

   float  cands[16][16];
   int    counts[16] = {};
   size_t first_off[16] = {};
   int    ncands = 0;

   for (size_t off = start_off; off + 64 <= scan_end; off += 256)
   {
      if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame)
         return;
      const float* m = reinterpret_cast<const float*>(base + off);
      if (m[0] == 0.0f && m[1] == 0.0f && m[2] == 0.0f && m[3] == 0.0f)
         continue;
      float can[16];
      for (int r = 0; r < 4; ++r)
         for (int c = 0; c < 4; ++c)
            can[r * 4 + c] = tr ? m[c * 4 + r] : m[r * 4 + c];
      if (!IsValidViewProj(can))
         continue;
      float dx_in = 0.0f, dy_in = 0.0f;
      UnjitterViewProj(can, &dx_in, &dy_in);
      // STRICT FRESH FILTER: any previously patched slot has max(|dx_in|, |dy_in|) >= 3.26e-5.
      if (fabsf(dx_in) >= 1e-5f || fabsf(dy_in) >= 1e-5f)
         continue;

      int match = -1;
      for (int ci = 0; ci < ncands; ++ci)
      {
         if (RefMaxDelta(can, cands[ci]) <= 0.001f)
         {
            match = ci;
            break;
         }
      }
      if (match >= 0)
      {
         if (counts[match] < 0)
            continue;
         ++counts[match];
         // Fast-path exit early ONLY for an unmistakable Tier-1 brand-new continuous moving camera.
         // 101: never lock onto a residue candidate behind the head of the ring (match > 0).
         // 105: only allow from the second try of the frame (tries >= 2) so the first unmap of a
         // recycled pool cannot latch a zombie on refresh_cnt=1 with a 1 KB scan.
         if (tries >= 2 && match == 0 && counts[match] == 4 && cur_ok &&
             RefMaxDelta(cands[match], cur_ref) > 0.001f &&
             SameCameraIntrinsics(cands[match], cur_ref) &&
             ViewProjContinuous(cands[match], cur_ref) &&
             !matches_hist_local(cands[match], 0.0005f))
         {
            while (InterlockedCompareExchange(&g_sticky_ref_lock, 1, 0) != 0)
               YieldProcessor();
            if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame)
            {
               InterlockedExchange(&g_sticky_ref_lock, 0);
               return;
            }
            const bool adopted = AdoptJitRef(cands[match], frame);
            if (adopted)
            {
               InterlockedExchange(&g_shit_latch_cov, (LONG)g_shit_frame_cov);
               InterlockedExchange(&g_sticky_ref_frame, frame);
            }
            MemoryBarrier();
            InterlockedExchange(&g_sticky_ref_lock, 0);
            if (adopted)
               return;
            counts[match] = -10000;
         }
      }
      else if (ncands < 16)
      {
         memcpy(cands[ncands], can, sizeof(can));
         counts[ncands] = 1;
         first_off[ncands] = off;
         ++ncands;
      }
   }

   // 101: zombie tail-chain guard. If the head of the buffer (Unmap #1) has just written a
   // single fresh VP(N) while later candidates are stale residues, wait for Unmap #2
   // (counts[0] == 2 wins Tier 1 with the smallest first_off) instead of latching a
   // tail zombie VP(N-k).
   // 105: universal head guard - also yields when the head candidate is the static camera
   // (is_cur), covering the stationary-camera zombie tail case as well.
   if (ncands >= 2 && first_off[0] <= 4096 && counts[0] == 1 && cur_ok &&
       (RefMaxDelta(cands[0], cur_ref) <= 0.001f ||
        (RefMaxDelta(cands[0], cur_ref) > 0.001f &&
         SameCameraIntrinsics(cands[0], cur_ref) &&
         ViewProjContinuous(cands[0], cur_ref) &&
         !matches_hist_local(cands[0], 0.0005f))))
   {
      return;
   }

   // Classify all candidates with count >= 2 across Tiers 1..4 and adopt the highest-priority winner.
   for (int attempt = 0; attempt < ncands; ++attempt)
   {
      if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame)
         return;
      int best_k = -1;
      int best_tier = 99;
      for (int ci = 0; ci < ncands; ++ci)
      {
         if (counts[ci] < 2)
            continue;
         const bool is_cur = cur_ok && RefMaxDelta(cands[ci], cur_ref) <= 0.001f;
         const bool is_old_hist = !is_cur && matches_hist_local(cands[ci], 0.0005f);
         int tier = 0;
         if (!is_cur && !is_old_hist && cur_ok &&
             SameCameraIntrinsics(cands[ci], cur_ref) &&
             ViewProjContinuous(cands[ci], cur_ref))
            tier = 1;
         else if (is_cur)
            tier = 2;
         // 105: only accept a non-history Tier-3 candidate when it is a true cut at the head of
         // the pool (offset <= 4096) or has strong repeated support outside the last 2 frames.
         // Deep-pool stale zombies can no longer hijack a normal frame.
         else if (!is_old_hist &&
            (first_off[ci] <= 4096 || (counts[ci] >= 16 && (last_ref_f <= 0 || frame > last_ref_f + 2))))
            tier = 3;
         else if (is_old_hist && counts[ci] >= 16 && (last_ref_f <= 0 || frame > last_ref_f + 2))
            tier = 4;
         else
            continue;

         bool better = false;
         if (best_k < 0 || tier < best_tier)
            better = true;
         else if (tier == best_tier)
         {
            if (tier <= 3)
               better = (first_off[ci] < first_off[best_k]);
            else
               better = (counts[ci] > counts[best_k]) ||
                        (counts[ci] == counts[best_k] && first_off[ci] < first_off[best_k]);
         }
         if (better)
         {
            best_k = ci;
            best_tier = tier;
         }
      }
      if (best_k < 0)
         break;

      while (InterlockedCompareExchange(&g_sticky_ref_lock, 1, 0) != 0)
         YieldProcessor();
      if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame)
      {
         InterlockedExchange(&g_sticky_ref_lock, 0);
         return;
      }
      const bool adopted = AdoptJitRef(cands[best_k], frame);
      if (adopted)
      {
         InterlockedExchange(&g_shit_latch_cov, (LONG)g_shit_frame_cov);
         InterlockedExchange(&g_sticky_ref_frame, frame);
      }
      MemoryBarrier();
      InterlockedExchange(&g_sticky_ref_lock, 0);
      if (adopted)
         return;
      counts[best_k] = -10000;
   }
}

// ref+shift in both orientations, built once per frame. The delivery loop asks ~1e5 times a frame
// and "already carries this frame's shift" is the common case, not the exception, so rebuilding the
// shifted reference per entry would cost more than the sweep it replaced. Identical arithmetic to
// RefAlreadyShifted, which is what keeps the two agreeing on the same bytes.
static bool StickyShiftCached(const float* m, LONG frame, float dx, float dy)
{
   // 65: per thread. The four recording threads all call this for the same frame, and a shared
   // cache would let one rebuild the pair while another compares against it.
   static thread_local float s_ash[2][16];
   static thread_local LONG  s_ash_frame = -1;
   static thread_local float s_ash_dx = 0.0f;
   static thread_local float s_ash_dy = 0.0f;
   static thread_local LONG  s_ash_seq = -1;
   const LONG ref_seq = InterlockedCompareExchange(&g_jit_ref_seq, 0, 0);
   if (s_ash_frame != frame || s_ash_dx != dx || s_ash_dy != dy || s_ash_seq != ref_seq)
   {
      float ref[16];
      SnapshotJitRef(ref);   // 65: both orientations from one generation
      const LONG snap_seq = InterlockedCompareExchange(&g_jit_ref_seq, 0, 0);
      BuildShiftedRef(ref, s_ash[0], false, dx, dy);
      BuildShiftedRef(ref, s_ash[1], true, dx, dy);
      s_ash_dx = dx;
      s_ash_dy = dy;
      s_ash_seq = ((snap_seq & 1) == 0) ? snap_seq : -1;
      s_ash_frame = frame;   // last, so a half built pair is rebuilt instead of trusted
   }
   for (int t = 0; t < 2; ++t)
   {
      bool same = true;
      for (int i = 0; i < 16; ++i)
      {
         const float want = s_ash[t][i];
         const float scale = (fabsf(want) > 1.0f) ? fabsf(want) : 1.0f;
         if (fabsf(m[i] - want) > 1e-5f * scale)
         {
            same = false;
            break;
         }
      }
      if (same)
         return true;
   }
   return false;
}

// 101: light-weight per-draw probe for dynamically allocated overflow CB pool handles. Only
// runs while g_ovf_watch_until covers the current frame (triggered by proximity to the end of
// the 4 MB pool or by a per-pass write-count skew). Records untracked VS cb handles whose draw
// renders into a P42Selected(rt0) pass so OnUnmapBufferRegion can promote them atomically.
static void WatchOverflowCbBindings(ID3D11DeviceContext* ctx, const StickyTable* live_tbl)
{
   if (ctx == nullptr || live_tbl == nullptr || g_graph_width <= 0 || g_graph_height <= 0)
      return;
   UINT vp_count = 1;
   D3D11_VIEWPORT vp = {};
   ctx->RSGetViewports(&vp_count, &vp);
   if (vp_count != 1 ||
      (unsigned int)vp.Width != (unsigned int)g_graph_width ||
      (unsigned int)vp.Height != (unsigned int)g_graph_height)
      return;

   uint64_t rt0 = 0;
   {
      ID3D11RenderTargetView* rtv = nullptr;
      ctx->OMGetRenderTargets(1, &rtv, nullptr);
      if (rtv != nullptr)
      {
         ID3D11Resource* res = nullptr;
         rtv->GetResource(&res);
         if (res != nullptr)
         {
            rt0 = (uint64_t)(uintptr_t)res;
            res->Release();
         }
         rtv->Release();
      }
   }
   if (rt0 == 0 || !P42Selected(rt0))
      return;

   uint8_t rt_slot = 3;
   bool slot_found = false;
   for (LONG i = 0; i < live_tbl->handle_count; ++i)
      if (live_tbl->handles[i].rt0 == rt0)
      {
         rt_slot = live_tbl->handles[i].rt_slot;
         slot_found = true;
         break;
      }
   if (!slot_found)
   {
      for (int r = 0; r < 3; ++r)
         if (g_shit_rt_cnt[r] != 0 && rt0 == g_shit_rt[r])
         {
            rt_slot = (uint8_t)r;
            slot_found = true;
            break;
         }
   }
   if (!slot_found)
   {
      for (int i = 0; i < g_p42_big_n; ++i)
         if (g_p42_big[i] == rt0)
         {
            rt_slot = (uint8_t)((i < 3) ? i : 3);
            break;
         }
   }

   if (g_scene_bind_ctx.ctx != ctx)
   {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() == nullptr)
      return;

   ID3D11Buffer* cbs[8] = {};
   UINT firsts[8] = {};
   UINT nums[8] = {};
   g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, 8, cbs, firsts, nums);
   for (int s = 0; s < 8; ++s)
   {
      ID3D11Buffer* cb = cbs[s];
      if (cb == nullptr)
         continue;
      if (nums[s] != 0)
      {
         D3D11_BUFFER_DESC bdesc = {};
         cb->GetDesc(&bdesc);
         if (bdesc.ByteWidth != 4194304u)
         {
            cb->Release();
            continue;
         }
         const uint64_t h = (uint64_t)(uintptr_t)cb;
         if (StickyFindHandleIndex(live_tbl, h) < 0)
         {
            while (InterlockedCompareExchange(&g_ovf_cand_lock, 1, 0) != 0)
               YieldProcessor();
            const LONG cnt = InterlockedCompareExchange(&g_ovf_cand_count, 0, 0);
            bool dup = false;
            for (LONG ci = 0; ci < cnt && ci < kOverflowCandMax; ++ci)
               if (g_ovf_cands[ci].handle == h)
               {
                  dup = true;
                  break;
               }
            if (!dup && cnt < kOverflowCandMax)
            {
               OverflowHandleCand& c = g_ovf_cands[cnt];
               c.handle = h;
               c.rt0 = rt0;
               c.rt_slot = rt_slot;
               MemoryBarrier();
               InterlockedIncrement(&g_ovf_cand_count);
            }
            MemoryBarrier();
            InterlockedExchange(&g_ovf_cand_lock, 0);
         }
      }
      cb->Release();
   }
}

// 67: rtmask predicate. 0 = everything allowed (product). Ranks come from StickyTableCommit, which
// keeps the three rt0 values that carry most of the table, so 1/2/3 select one pass's copies and 4
// selects the long tail. g_rt_mask is read once per entry on purpose: the switch may flip mid frame.
static bool StickyRtAllowed(uint64_t rt0)
{
   const LONG m = g_rt_mask;
   if (m == 0)
      return true;
   bool ranked = false;
   for (int r = 0; r < 3; ++r)
      if (g_shit_rt_cnt[r] != 0 && rt0 == g_shit_rt[r])
      {
         if (m == (r + 1))
            return true;
         ranked = true;
      }
   return (m == 4) ? !ranked : false;
}

// 72: tablediag=2 bookkeeping for one delivery cover of entry i. Sets the "seen at least once" bit
// in bm (shifted / other) and, on the frame's first cover of the entry, the class. cls: 1 W, 2 S, 3 O.
static inline void StickyDiagCover(LONG i, unsigned char cls, volatile LONG* bm)
{
   if (i >= kStickyTableMax)
      return;
   const LONG bit = (LONG)(1u << (i & 31));
   if (bm != nullptr)
      InterlockedOr(&bm[i >> 5], bit);
   if ((InterlockedOr(&g_shit_first[i >> 5], bit) & bit) == 0)
      g_shit_first_cls[i] = cls;
}

// Steady state: one binary search finds this pool's blocks inside the map, and each of them gets
// the shift the sweep would have given it. No bind is inspected and nothing is scored against the
// whole pool. The two checks are the safety net for a table that is one rebuild behind: bytes that
// are not this frame's view projection (a recycled pool, a torn table entry) are never written.
// 68: refprev.txt = 1 lets the delivery accept a block that holds the *previous* frame's reference
// and rewrite it to this frame's (see the stale_fix branch below). 0 restores the exact 67 gate.
static volatile LONG g_ref_prev_ok = 0;
static volatile LONG g_shit_stale_fix = 0;   // blocks corrected from ref(frame-1) to ref(frame)
// 68: structid.txt. Identity by shape + camera position instead of by value, with the shift applied
// to the block's own matrix. The reference is published by the TAA readback, i.e. at the end of a
// frame, so every block the engine uploads earlier in the frame holds a *newer* view projection and
// the 1e-3 value test refuses it - 68 measured 43-90% of covers refused under yaw and a write/covers
// ratio of 0.2%, which is the split copy set of 67 §0.5. Here the block only has to be an affine
// camera matrix whose translation matches the reference's (the camera does not teleport within a
// frame), and what gets written is block+shift, never ref+shift, so a stale reference cannot drag
// the geometry back a frame.
static volatile LONG g_struct_id = 0;
static volatile LONG g_shit_struct_wr = 0;   // writes through the structural path
static volatile LONG g_shit_struct_rej = 0;  // entries the structural test refused
#define kStickyBaseSlots kStickyTableMax
static float g_shit_base[kStickyBaseSlots][16];       // the block's unjittered value, per entry
static volatile LONG g_shit_base_frame[kStickyBaseSlots];

// Canonical column 3 is the translation for the v*M layout this game uses (see BuildShiftedRef).
static float StickyCanonCol3(const float* m, bool transposed, int row)
{
   return transposed ? m[12 + row] : m[row * 4 + 3];
}

static bool StickyStructLooksLikeRef(const float* m, const float* ref, bool transposed_in,
   bool* transposed_out)
{
   bool tr = transposed_in;
   if (!IsAffineCameraV2(m, &tr))
      return false;
   for (int r = 0; r < 3; ++r)
   {
      const float a = StickyCanonCol3(m, tr, r);
      const float b = ref[r * 4 + 3];
      const float scale = (fabsf(b) > 1.0f) ? fabsf(b) : 1.0f;
      if (fabsf(a - b) > 0.10f * scale)
         return false;
   }
   if (transposed_out != nullptr)
      *transposed_out = tr;
   return true;
}


// One frame old copy of the published reference. Frame boundary writes g_jit_prev_ref, the
// recording threads read it, so each thread keeps its own copy for the whole frame: a tear inside
// a 64 byte memcpy can only make the comparison stricter (it fails), never looser.
static bool StickyPrevRef(float* out, LONG frame)
{
   if (g_ref_prev_ok == 0 || g_jit_prev_valid == 0)
      return false;
   static thread_local float s_prev[16];
   static thread_local LONG  s_prev_frame = -1;
   if (s_prev_frame != frame)
   {
      memcpy(s_prev, g_jit_prev_ref, 64);
      s_prev_frame = frame;
   }
   memcpy(out, s_prev, 64);
   return true;
}

// 70: tabrestore.txt. Diagnostic for the A/B ring residual hypothesis: remember the engine bytes
// before every table store, then restore them at the frame boundary through a fresh native map.
// The ledger is indexed by the immutable published-table slot; a global diagnostic lock makes the
// first capture and the following store atomic across recording threads. Default 0 is the old path.
static volatile LONG g_table_restore = 0;
static volatile LONG g_shit_restore_lock = 0;
static volatile LONG g_shit_restore_pending = 0;
static volatile LONG g_shit_restore_cap = 0;
static volatile LONG g_shit_restore_rewr = 0;
static volatile LONG g_shit_restore_refresh = 0;
static volatile LONG g_shit_restore_mapok = 0;
static volatile LONG g_shit_restore_mapfail = 0;
static volatile LONG g_shit_restore_done = 0;
static volatile LONG g_shit_restore_changed = 0;
struct StickyRestoreSlot
{
   uint64_t handle = 0;
   uint64_t offset = 0;
   LONG frame = -1;
   ID3D11Buffer* held = nullptr;   // the pool can be destroyed before OnPresent without this
   float before[16];
   float after[16];
};
static StickyRestoreSlot g_shit_restore[kStickyTableMax];

static void StickyPatchTracked(const float* ref, float* m, bool transposed, float dx, float dy,
   LONG frame, LONG slot, uint64_t handle, uint64_t offset)
{
   const bool track = (g_table_restore != 0 && g_shit_scanning == 0 && g_sticky_identify == 0 &&
      g_sweep_sole == 0 && slot >= 0 && slot < kStickyTableMax);
   if (!track)
   {
      PatchRefBlock(ref, m, transposed, dx, dy);
      return;
   }
   while (InterlockedCompareExchange(&g_shit_restore_lock, 1, 0) != 0)
      YieldProcessor();
   StickyRestoreSlot& r = g_shit_restore[slot];
   if (r.frame != frame || r.handle != handle || r.offset != offset || r.held == nullptr)
   {
      if (r.held != nullptr)
         r.held->Release();
      r.handle = handle;
      r.offset = offset;
      r.frame = frame;
      r.held = reinterpret_cast<ID3D11Buffer*>(handle);
      r.held->AddRef();
      memcpy(r.before, m, 64);
      InterlockedIncrement(&g_shit_restore_pending);
      InterlockedIncrement(&g_shit_restore_cap);
   }
   else
   {
      InterlockedIncrement(&g_shit_restore_rewr);
      // A later engine upload inside this frame is the value that must survive the restore.
      if (memcmp(m, r.after, 64) != 0)
      {
         memcpy(r.before, m, 64);
         InterlockedIncrement(&g_shit_restore_refresh);
      }
   }
   PatchRefBlock(ref, m, transposed, dx, dy);
   memcpy(r.after, m, 64);
   MemoryBarrier();
   InterlockedExchange(&g_shit_restore_lock, 0);
}

static int StickyDeliverTable(uint8_t* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, LONG frame, float dx, float dy)
{
   if (g_patch_off != 0)   // 55: see g_patch_off
      return 0;
   if (g_deliver_off != 0)   // 67: attribution switch, see g_deliver_off
      return 0;
   if (g_sweep_sole != 0)    // 68: the sweep owns every write, see g_sweep_sole
      return 0;
   if (!ComputeFrameMatJitDelta(frame, &dx, &dy))
      return 0;
   if ((dx == 0.0f && dy == 0.0f) || g_taa_cb_len < kRefWindow + 16 ||
      base == nullptr || region_size == 0)
      return 0;
   StickyTable* t = StickyTableLive();
   if (t == nullptr)
      return 0;
   float ref[16];
   SnapshotJitRef(ref);   // 65: what gets written is built from this copy, never from the array
   const LONG n = t->n;
   const uint64_t region_end = region_offset + region_size;
   // 56: coverage gate, pass 1 - decide for the whole map before a byte is written. A map that can
   // only reach part of its entries (the pool rotated, the upload ring moved) used to write that
   // part and leave the rest, which is how one copy of the view projection ends up shifted and its
   // neighbour not. Delivery is therefore all-or-nothing per map: if the entries this map can
   // actually write are less than tabledeliver_minpct percent of the entries it can decide on,
   // nothing of this map is written. Entries already carrying this frame's shift are settled and
   // do not enter the ratio. Cost is one extra read of the same blocks, and only when it is on.
   if (g_tabledeliver_minpct > 0)
   {
      LONG cand = 0;
      LONG miss = 0;
      for (LONG i = StickyLowerBound(t, n, handle); i < n; ++i)
      {
         const StickyHit& h = t->e[i];
         if (h.handle != handle)
            break;
         if (h.offset < region_offset)
            continue;
         if (h.offset + 64ull > region_end)
            break;
         const float* p = (const float*)(base + (h.offset - region_offset));
         if (StickyShiftCached(p, frame, dx, dy))
            continue;
         const bool tr = (h.transposed != 0);
         if (StickyCanonLooksLikeRef(ref, p, tr) || StickyCanonLooksLikeRef(ref, p, !tr))
            ++cand;
         else
            ++miss;
      }
      if (cand > 0 && (long long)cand * 100 < (long long)(cand + miss) * g_tabledeliver_minpct)
      {
         InterlockedIncrement64(&g_shit_gated);
         return 0;
      }
   }
   int written = 0;
   // 78: groupall.txt - the handle's copy set is all or nothing. This pass classifies every entry
   // the execution pass below would store and counts the ones it would refuse; a single refusal
   // drops the whole handle. It stores nothing (so StickyShiftCached cannot move between the two
   // passes) and increments no existing counter - the w/e ratio has to stay comparable with
   // groupall=0. Entries the gate does not release are not part of the verdict (they are skipped
   // either way), and neither are the ones rtmask excludes, which is a diagnostic.
   LONG ga_drop = 0;
   if (g_group_all != 0)
   {
      LONG refused = 0;
      const float ga_eps = (float)g_ref_match_x1e6 * 1e-6f;
      for (LONG i = StickyLowerBound(t, n, handle); i < n; ++i)
      {
         const StickyHit& h = t->e[i];
         if (h.handle != handle)
            break;
         if (h.offset < region_offset)
            continue;
         if (h.offset + 64ull > region_end)
            break;
         if (g_tab_gate != 0 && i < kStickyTableMax)
         {
            const LONG gbit = (LONG)(1u << (i & 31));
            if (!(InterlockedOr(&g_gate_ok[i >> 5], 0) & gbit))
               continue;
         }
         const float* gp = (const float*)(base + (h.offset - region_offset));
         if (StickyShiftCached(gp, frame, dx, dy))
            continue;   // already carries this frame's shift; settled, like in the write path
         const bool gtr = (h.transposed != 0);
         if (g_struct_id != 0)
         {
            // structid stores the block's own matrix, so its identity test is the structural one.
            bool gtr2 = false;
            if (!StickyStructLooksLikeRef(gp, ref, gtr, &gtr2))
               ++refused;
            continue;
         }
         if (!StickyRtAllowed(h.rt0))
            continue;   // rtmask skips it in the write path too, so it is no part of the verdict
         float gd = StickyCanonDelta(ref, gp, gtr);
         if (gd > ga_eps)
         {
            const float gother = StickyCanonDelta(ref, gp, !gtr);
            if (gother < gd)
               gd = gother;
         }
         if (gd <= ga_eps)
            continue;   // REF - this frame's unjittered view projection
         bool gstale = false;
         float gprev[16];
         const bool have_gprev = StickyPrevRef(gprev, frame);
         if (have_gprev)
         {
            float gdp = StickyCanonDelta(gprev, gp, gtr);
            if (gdp > ga_eps)
            {
               const float gother = StickyCanonDelta(gprev, gp, !gtr);
               if (gother < gdp)
                  gdp = gother;
            }
            gstale = (gdp <= ga_eps);
         }
         if (!gstale)
         {
            // Only count a genuinely conflicting camera VP as a groupall split; unrelated recycled
            // CB pool slots (non-VP data) and previous-frame-shifted copies of ref must not drop
            // valid camera writes in the same handle.
            bool matched_unjit = false;
            bool conflict_vp = false;
            for (int oi = 0; oi < 2; ++oi)
            {
               const bool use_tr = (oi == 0) ? gtr : !gtr;
               float gcan[16];
               for (int r = 0; r < 4; ++r)
                  for (int c = 0; c < 4; ++c)
                     gcan[r * 4 + c] = use_tr ? gp[c * 4 + r] : gp[r * 4 + c];
               if (!IsValidViewProj(gcan))
                  continue;
               float udx = 0.0f, udy = 0.0f;
               UnjitterViewProj(gcan, &udx, &udy);
               if (fabsf(udx) <= 0.01f && fabsf(udy) <= 0.01f)
               {
                  const float du = RefMaxDelta(gcan, ref);
                  if (du <= ga_eps ||
                      (have_gprev && RefMaxDelta(gcan, gprev) <= ga_eps) ||
                      MatchesJitHist(gcan, ga_eps) ||
                      SameCameraIntrinsics(gcan, ref))
                  {
                     matched_unjit = true;
                     break;
                  }
               }
               conflict_vp = true;
            }
            if (!matched_unjit && conflict_vp)
               ++refused;   // genuinely conflicting camera VP - the set would split
         }
      }
      if (refused > 0)
      {
         ga_drop = 1;
         InterlockedIncrement(&g_shit_group_drop_handles);
         InterlockedAdd64(&g_shit_group_drop_entries, (LONG64)refused);
      }
   }
   for (LONG i = StickyLowerBound(t, n, handle); i < n; ++i)
   {
      const StickyHit& h = t->e[i];
      if (h.handle != handle)
         break;
      if (h.offset < region_offset)
         continue;
      if (h.offset + 64ull > region_end)
         break;
      InterlockedIncrement64(&g_shit_covered);
      InterlockedIncrement(&g_shit_win_cov);
      InterlockedIncrement(&g_shit_frame_cov);
      InterlockedExchange(&g_shit_last_cov_frame, frame);
      if (i < kStickyTableMax)
         InterlockedOr(&g_shit_seen[i >> 5], (LONG)(1u << (i & 31)));
      if (g_tablediag == 2 && g_sticky_ref_frame != frame)   // 72: cover before this frame's reference was adopted
         InterlockedIncrement(&g_shit_pre_cov);
      // 73: tabgate experiment (see g_tab_gate). Everything above still happens for a refused cover
      // (counted as covered), everything below does not, so no counter the rebuild triggers read
      // moves. Mode 1 keeps rating a refused entry: on its first cover of the frame the block gets
      // the delivery's exact identity test and only sets a bit, nothing is stored.
      if (g_tab_gate != 0 && i < kStickyTableMax)
      {
         const LONG gbit = (LONG)(1u << (i & 31));
         if (!(InterlockedOr(&g_gate_ok[i >> 5], 0) & gbit))
         {
            InterlockedIncrement(&g_gate_skipped);
            if (g_tab_gate == 1 && !(InterlockedOr(&g_gate_fc[i >> 5], gbit) & gbit))
            {
               const float* gm = (const float*)(base + (h.offset - region_offset));
               bool gheld = StickyShiftCached(gm, frame, dx, dy);
               if (!gheld)
               {
                  const float geps = (float)g_ref_match_x1e6 * 1e-6f;
                  const float gd1 = StickyCanonDelta(ref, gm, (h.transposed != 0));
                  const float gd2 = StickyCanonDelta(ref, gm, (h.transposed == 0));
                  gheld = (gd1 <= geps || gd2 <= geps);
               }
               if (gheld)
                  InterlockedOr(&g_gate_fw[i >> 5], gbit);
            }
            else
               InterlockedOr(&g_gate_fc[i >> 5], gbit);
            continue;
         }
         InterlockedOr(&g_gate_fc[i >> 5], gbit);
      }
      float* m = (float*)(base + (h.offset - region_offset));
      bool transposed = (h.transposed != 0);
      // The same 64 bytes are covered by several entries (the pool holds one copy per draw) and by
      // every later map of the frame, and the first of those maps already wrote ref+shift into them.
      // Those bytes therefore match neither orientation of ref, so this test has to come first:
      // running it after the content check turned every healthy re-cover into a miss and made the
      // table rebuild on every window while it was in fact delivering.
      if (StickyShiftCached(m, frame, dx, dy))
      {
         InterlockedIncrement64(&g_shit_already);
         if (g_tablediag == 2)
            StickyDiagCover(i, 2, g_shit_shifted);
         continue;
      }
      // 68: structural delivery (structid.txt, see g_struct_id). The value written is the block's
      // own matrix plus the shift, kept idempotent by remembering the unjittered bytes per entry:
      // two maps of one frame, or two recording threads, then produce the same 64 bytes.
      if (g_struct_id != 0)
      {
         bool tr = false;
         if (!StickyStructLooksLikeRef(m, ref, transposed, &tr))
         {
            InterlockedIncrement(&g_shit_struct_rej);
            InterlockedIncrement(&g_sticky_miss_content);
            if (ga_drop == 0)
            {
               InterlockedIncrement64(&g_shit_miss);
               InterlockedIncrement(&g_shit_win_miss);
               InterlockedIncrement(&g_shit_frame_miss);
            }
            if (g_tablediag == 2)
               StickyDiagCover(i, 3, g_shit_other);
            continue;
         }
         float base[16];
         if (i < kStickyBaseSlots && g_shit_base_frame[i] == frame)
         {
            memcpy(base, g_shit_base[i], 64);
            float base_can[16];
            for (int r = 0; r < 4; ++r)
               for (int col = 0; col < 4; ++col)
                  base_can[r * 4 + col] = tr ? base[col * 4 + r] : base[r * 4 + col];
            float sh[16];
            BuildShiftedRef(base_can, sh, tr, dx, dy);
            // Bytes that are neither the base nor base+shift came from a later upload, so they are
            // the new base. Our own store matches sh and leaves the base alone.
            if (memcmp(m, base, 64) != 0 && memcmp(m, sh, 64) != 0)
               memcpy(base, m, 64);
         }
         else
         {
            memcpy(base, m, 64);
            if (i < kStickyBaseSlots)
            {
               memcpy(g_shit_base[i], base, 64);
               InterlockedExchange(&g_shit_base_frame[i], frame);
            }
         }
         if (ga_drop == 0)
         {
            if (i < kStickyTableMax)
               InterlockedOr(&g_shit_wrote[i >> 5], (LONG)(1u << (i & 31)));
            if (g_tab_gate != 0 && i < kStickyTableMax)
               InterlockedOr(&g_gate_fw[i >> 5], (LONG)(1u << (i & 31)));   // 73: rate of mode 1
            if (g_tablediag == 2)
               StickyDiagCover(i, 1, nullptr);
            float base_can[16];
            for (int r = 0; r < 4; ++r)
               for (int col = 0; col < 4; ++col)
                  base_can[r * 4 + col] = tr ? base[col * 4 + r] : base[r * 4 + col];
            StickyPatchTracked(base_can, m, tr, dx, dy, frame, i, handle, h.offset);
            ++written;
            InterlockedIncrement(&g_frame_geom_jit_writes[(uint32_t)frame & 15u]);
            InterlockedIncrement(&g_shit_struct_wr);
            InterlockedIncrement(&g_shit_frame_wr);
            InterlockedIncrement64(&g_shit_writes);
            InterlockedIncrement(&g_ref38_written);
         }
         continue;
      }
      // 66 / 65 §5.2: three state identity, in this order.
      //   SHIFTED (the check above) - already carries this frame's shift, leave it alone
      //   REF                        - this frame's unjittered view projection, patch it
      //   OTHER                      - anything else, never write it
      // 64 §5 wrote this down as "ref / ref+shift(correct orientation) / 其它", with the note that
      // the 2% content tolerance could not tell ref from ref+shift in the first place (a 1 pixel
      // shift is ~3e-4). The shift test above already separates them at 1e-5, so what is left is
      // to make the REF test an identity and not a neighbourhood: anything between 1e-3 and the
      // old 2% is a different matrix, and writing our shift into it is what painted the black
      // geometry. Orientation is still taken from whichever side wins, and a winning flipped side
      // updates the entry for this write (the sweep's vote is per alias, not per block).
      float dref = StickyCanonDelta(ref, m, transposed);
      // 67: rtmask - write only the entries that belong to the pass(es) the caller allows.
      if (!StickyRtAllowed(h.rt0))
      {
         InterlockedIncrement(&g_shit_rt_skip);
         continue;
      }
      const float ref_eps = (float)g_ref_match_x1e6 * 1e-6f;
      bool flipped = false;
      bool stale_fix = false;   // 68: matched ref(frame-1), see below
      if (dref > ref_eps)
      {
         const float other = StickyCanonDelta(ref, m, !transposed);
         if (other < dref)
         {
            dref = other;
            flipped = true;
         }
      }
      if (dref > ref_eps)
      {
         // Recognize previous-frame-jittered copies of ref (ref + old_shift) as a valid match
         // so persistent CB slots refresh cleanly to ref + shift(N) instead of counting as a miss.
         for (int oi = 0; oi < 2; ++oi)
         {
            const bool tr_used = (oi == 0) ? transposed : !transposed;
            float ucan[16];
            for (int r = 0; r < 4; ++r)
               for (int c = 0; c < 4; ++c)
                  ucan[r * 4 + c] = tr_used ? m[c * 4 + r] : m[r * 4 + c];
            if (!IsValidViewProj(ucan))
               continue;
            float udx = 0.0f, udy = 0.0f;
            UnjitterViewProj(ucan, &udx, &udy);
            if (fabsf(udx) <= 0.01f && fabsf(udy) <= 0.01f)
            {
               const float du = RefMaxDelta(ucan, ref);
               if (du <= ref_eps)
               {
                  dref = du;
                  flipped = (tr_used != transposed);
                  break;
               }
            }
         }
      }
      if (dref > ref_eps)
      {
         // 68: one frame of staleness is still our matrix. The reference moves at most once per
         // frame and is taken from the table's own bytes, so a block uploaded before that adoption
         // holds ref(frame-1); under the exact identity test it then fails until the engine
         // re-uploads it - which is the w=14 e=156 window of 67 §3.3, most entries never written
         // and one copy set split between two projections. Correcting such a block to this frame's
         // reference closes the set without opening the gate towards foreign matrices: a block of
         // another draw sits 5%+ from the current *and* the previous reference.
         float prev[16];
         if (StickyPrevRef(prev, frame))
         {
            float dp = StickyCanonDelta(prev, m, transposed);
            bool flip2 = false;
            if (dp > ref_eps)
            {
               const float other = StickyCanonDelta(prev, m, !transposed);
               if (other < dp)
               {
                  dp = other;
                  flip2 = true;
               }
            }
            if (dp > ref_eps)
            {
               // 89: also accept 1-frame-stale persistent CB slots that still hold prev + old_shift
               // during camera rotation.
               for (int oi = 0; oi < 2; ++oi)
               {
                  const bool tr_used = (oi == 0) ? transposed : !transposed;
                  float ucan[16];
                  for (int r = 0; r < 4; ++r)
                     for (int c = 0; c < 4; ++c)
                        ucan[r * 4 + c] = tr_used ? m[c * 4 + r] : m[r * 4 + c];
                  if (!IsValidViewProj(ucan))
                     continue;
                  float udx = 0.0f, udy = 0.0f;
                  UnjitterViewProj(ucan, &udx, &udy);
                  if (fabsf(udx) <= 0.01f && fabsf(udy) <= 0.01f)
                  {
                     const float du = RefMaxDelta(ucan, prev);
                     if (du <= ref_eps)
                     {
                        dp = du;
                        flip2 = (tr_used != transposed);
                        break;
                     }
                  }
               }
            }
            if (dp <= ref_eps)
            {
               stale_fix = true;
               InterlockedIncrement(&g_shit_sf_f);
               flipped = flip2;
               dref = dp;   // diagnostics only from here on
            }
         }
      }
      if (dref > ref_eps)
      {
         // 91: dormant past-frame VP(N-k) (or VP(N-k)+old_shift) slot in the ring buffer.
         // Leave untouched (do not overwrite with ref(N)+shift) and do not charge as a miss.
         bool dormant_hist = false;
         for (int oi = 0; oi < 2; ++oi)
         {
            const bool tr_used = (oi == 0) ? transposed : !transposed;
            float ucan[16];
            for (int r = 0; r < 4; ++r)
               for (int c = 0; c < 4; ++c)
                  ucan[r * 4 + c] = tr_used ? m[c * 4 + r] : m[r * 4 + c];
            if (!IsValidViewProj(ucan))
               continue;
            float udx = 0.0f, udy = 0.0f;
            UnjitterViewProj(ucan, &udx, &udy);
            if (fabsf(udx) <= 0.01f && fabsf(udy) <= 0.01f)
            {
               if (MatchesJitHist(ucan, ref_eps) || SameCameraIntrinsics(ucan, ref))
               {
                  dormant_hist = true;
                  break;
               }
            }
         }
         if (dormant_hist)
            continue;
         InterlockedIncrement(&g_sticky_miss_content);
         if (ga_drop == 0)
         {
            InterlockedIncrement64(&g_shit_miss);
            InterlockedIncrement(&g_shit_win_miss);
            InterlockedIncrement(&g_shit_frame_miss);
         }
         // 69: how far the refused block sat from the reference: "near" (within 2%) is the same
         // camera a frame off or one of its sibling projections, anything further is foreign.
         if (dref <= 0.02f)
            InterlockedIncrement(&g_shit_miss_near_f);
         // 66: how many of the refusals the old gate would have written. If this is 0 for a whole
         // run, the 2% tolerance was never the channel and the artifact has another source.
         const int wb = (dref <= 0.02f) ? 2 : 3;
         InterlockedIncrement(&g_shit_wd[wb]);
         // 68: the magnitude, not just "refused". 67 left two stories open - "the reference is a
         // frame behind" (the block is our matrix, 2~20% away) and "the table points at another
         // draw" (50%+) - and they call for opposite fixes. Six buckets, same edges as the refjump
         // histogram so the two can be read against each other.
         {
            const int db = (dref <= 1e-5f) ? 0 : (dref <= 1e-3f) ? 1 : (dref <= 0.02f) ? 2
                       : (dref <= 0.05f) ? 3 : (dref <= 0.20f) ? 4 : 5;
            InterlockedIncrement(&g_shit_dref[db]);
         }
         if (wb == 2)
            InterlockedIncrement(&g_shit_band);
         if (g_tablediag == 2)
            StickyDiagCover(i, 3, g_shit_other);   // 72
         // 55: the window is 40-46% content misses with stale=0 gone=0, so the bytes are the
         // only evidence left. Three dumps a run (one frame in 245, counted, not per miss):
         // the value found in the block, the reference it failed against, and ref+shift as
         // BuildShiftedRef would write it. Read side by side, that says whether the table
         // points at another copy of the ref, at the ref already carrying an older shift, or
         // at some third matrix entirely. DiagLogF is a stub in Publishing-Release, so this
         // goes to ReShade.log like the heartbeats.
         static LONG s_miss_dump = 0;
         if (frame % 245 == 0 && InterlockedIncrement(&s_miss_dump) <= 3)
         {
               char dump[3][300];
               sprintf_s(dump[0], "[Luma] SR: missdump act f=%ld h=%llX off=%llu tr=%d %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f",
                  (long)frame, (unsigned long long)handle, (unsigned long long)h.offset,
                  (int)h.transposed, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7]);
               sprintf_s(dump[1], "[Luma] SR: missdump act2 %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f",
                  m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
               sprintf_s(dump[2], "[Luma] SR: missdump ref %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f",
                  ref[0], ref[1], ref[2],
                  ref[3], ref[4], ref[5],
                  ref[6], ref[7]);
               reshade::log::message(reshade::log::level::info, dump[0]);
               reshade::log::message(reshade::log::level::info, dump[1]);
               reshade::log::message(reshade::log::level::info, dump[2]);
               float sh[16];
               BuildShiftedRef(ref, sh, transposed, dx, dy);
               char dumps[300];
               sprintf_s(dumps, "[Luma] SR: missdump refsh %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f",
                  sh[0], sh[1], sh[2], sh[3], sh[4], sh[5], sh[6], sh[7]);
               reshade::log::message(reshade::log::level::info, dumps);
         }
         continue;
      }
      // 66: the identity test decided REF in this orientation; a flipped win means the entry's
      // recorded orientation is stale for this alias, so correct it for this write.
      if (flipped)
         transposed = !transposed;
      if (stale_fix)
      {
         // 68: not a tolerance write - it is the previous reference, corrected. Keep it out of
         // the wd/dw histograms so "how far from this frame's ref" stays a clean number.
         InterlockedIncrement(&g_shit_stale_fix);
      }
      else
      {
         InterlockedIncrement(&g_shit_wd[(dref <= 1e-5f) ? 0 : 1]);
         InterlockedIncrement(&g_shit_dw[(dref <= 1e-5f) ? 0 : 1]);
      }
      // 56: the entries this frame really wrote, for tablediag. Set before the store so a block
      // written by a later map of the same frame is still one bit.
      if (ga_drop == 0)
      {
         if (i < kStickyTableMax)
            InterlockedOr(&g_shit_wrote[i >> 5], (LONG)(1u << (i & 31)));
         if (g_tab_gate != 0 && i < kStickyTableMax)
            InterlockedOr(&g_gate_fw[i >> 5], (LONG)(1u << (i & 31)));   // 73: rate of mode 1
         if (g_tablediag == 2)
            StickyDiagCover(i, 1, nullptr);   // 72
         StickyPatchTracked(ref, m, transposed, dx, dy, frame, i, handle, h.offset);
         ++written;
         InterlockedIncrement(&g_frame_geom_jit_writes[(uint32_t)frame & 15u]);
         InterlockedIncrement(&g_shit_frame_wr);   // 68: see g_shit_frame_wr
         InterlockedIncrement64(&g_shit_writes);
         InterlockedIncrement(&g_ref38_written);   // keeps the "jit writes=" log line meaningful
      }
   }
   return written;
}

// 93: Handle-level dynamic bump-cursor delivery. Scans 256B-aligned slots starting from a
// thread-local bump cursor per handle, riding already-shifted breadcrumbs across worker threads
// and strictly patching only fresh unjittered VP(N) slots (|dx_in| < 1e-5 && |dy_in| < 1e-5).
struct TlHandleCursor
{
   uint64_t    handle = 0;
   uint64_t    region_offset = 0;
   const void* data = nullptr;
   size_t      cursor = 0;
   LONG        frame = -1;
};

static int DeliverHandle(uint8_t* base, uint64_t region_offset, uint64_t region_size,
   const StickyHandleInfo& H, int hidx, bool write_discard, LONG frame, float dx, float dy)
{
   if (g_patch_off != 0 || g_deliver_off != 0 || g_sweep_sole != 0)
      return 0;
   // 94: always source per-frame jitter atomically from g_frame_jitter[frame & 15] so every
   // worker thread patching frame uses the exact same (dx, dy) as DLSS.
   if (!ComputeFrameMatJitDelta(frame, &dx, &dy))
      return 0;
   if ((dx == 0.0f && dy == 0.0f) || g_taa_cb_len < kRefWindow + 16 ||
      base == nullptr || region_size < 64ull)
      return 0;
   if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) != frame)
      return 0;
   if (!StickyRtAllowed(H.rt0))
   {
      InterlockedIncrement(&g_shit_rt_skip);
      return 0;
   }

   float ref[16];
   SnapshotJitRef(ref);
   const float ax = fabsf(dx) * 1.5f + 0.001f;
   const float ay = fabsf(dy) * 1.5f + 0.001f;
   const float diag_tol_x = (ax > 0.002f) ? ax : 0.002f;
   const float diag_tol_y = (ay > 0.002f) ? ay : 0.002f;
   const float ref0  = ref[0];
   const float ref5  = ref[5];
   const float ref10 = ref[10];
   const float ref15 = ref[15];
   const float ref0_tol  = diag_tol_x * ((fabsf(ref0)  > 1.0f) ? fabsf(ref0)  : 1.0f);
   const float ref5_tol  = diag_tol_y * ((fabsf(ref5)  > 1.0f) ? fabsf(ref5)  : 1.0f);
   const float ref10_tol = 0.002f     * ((fabsf(ref10) > 1.0f) ? fabsf(ref10) : 1.0f);
   const float ref15_tol = 0.002f     * ((fabsf(ref15) > 1.0f) ? fabsf(ref15) : 1.0f);
   const float ref0_lo  = ref0  - ref0_tol;
   const float ref0_hi  = ref0  + ref0_tol;
   const float ref5_lo  = ref5  - ref5_tol;
   const float ref5_hi  = ref5  + ref5_tol;
   const float ref10_lo = ref10 - ref10_tol;
   const float ref10_hi = ref10 + ref10_tol;
   const float ref15_lo = ref15 - ref15_tol;
   const float ref15_hi = ref15 + ref15_tol;
   const float ref_eps = (float)g_ref_match_x1e6 * 1e-6f;
   const bool tr = (H.transposed != 0);
   // 105 v3: precompute both orientations (256 B on stack) so a pool mixing tr=0/tr=1 VP
   // matrices, or a promoted overflow handle whose tr vote points to the other side, still
   // matches and writes without any extra memory access inside the 256 B scan.
   float shifted[2][16];
   float shifted_tol[2][16];
   BuildShiftedRef(ref, shifted[0], false, dx, dy);
   BuildShiftedRef(ref, shifted[1], true, dx, dy);
   for (int t = 0; t < 2; ++t)
      for (int i = 0; i < 16; ++i)
      {
         const float a = fabsf(shifted[t][i]);
         shifted_tol[t][i] = 1e-5f * ((a > 1.0f) ? a : 1.0f);
      }
   const int pref_t = tr ? 1 : 0;
   const int alt_t = 1 - pref_t;

   static thread_local TlHandleCursor tl_cursors[64] = {};
   static thread_local int tl_cursor_next = 0;
   TlHandleCursor* c = nullptr;
   for (int i = 0; i < 64; ++i)
   {
      if (tl_cursors[i].handle == H.handle)
      {
         c = &tl_cursors[i];
         break;
      }
      if (tl_cursors[i].handle == 0 && c == nullptr)
         c = &tl_cursors[i];
   }
   if (c == nullptr)
   {
      c = &tl_cursors[tl_cursor_next & 63];
      ++tl_cursor_next;
   }
   if (c->handle != H.handle)
   {
      c->handle = H.handle;
      c->frame = -1;
      c->data = nullptr;
      c->region_offset = 0;
      c->cursor = 0;
   }

   const size_t start_align = (size_t)(((region_offset + 255ull) & ~255ull) - region_offset);
   const size_t reg_sz = (size_t)region_size;
   if (c->frame != frame || c->data != (const void*)base || c->region_offset != region_offset || write_discard)
   {
      c->frame = frame;
      c->data = (const void*)base;
      c->region_offset = region_offset;
      c->cursor = start_align;
   }

   // 96: Strictly size-based cursor-free bounded scan (local_max <= 256 KB or pub_frame+4 warmup),
   // invariant to rt_slot rank swaps. Small handles (23-170 KB) use scan_cap = min(reg_sz,
   // max(256 KB, align256(local_max + 128 KB))). Large handles (584 KB..1.53 MB) after warmup
   // advance a tentative cand_cursor on breadcrumbs and commit it to c->cursor ONLY when seen_fresh
   // is true, preventing non-VP unmaps from advancing c->cursor past valid slots without full scans.
   const LONG pub_frame = InterlockedCompareExchange(&g_shit_pub_frame, 0, 0);
   if (hidx >= 0 && hidx < kStickyHandlesMax &&
       InterlockedCompareExchange(&g_hdl_logged_commit[hidx], 1, 0) == 0)
   {
      char hmsg[192];
      sprintf_s(hmsg, "[Luma] SR: hdl tg=%ld idx=%d h=%08llX reg_sz=%llu rt=%u tr=%u max_off=%u",
         (long)pub_frame, hidx, (unsigned long long)(H.handle & 0xFFFFFFFFull),
         (unsigned long long)reg_sz, (unsigned)H.rt_slot, (unsigned)H.transposed,
         (unsigned)H.max_off);
      reshade::log::message(reshade::log::level::info, hmsg);
   }
   const LONG dyn_max = (hidx >= 0 && hidx < kStickyHandlesMax)
      ? InterlockedCompareExchange(&g_hdl_max_off[hidx], 0, 0) : 0;
   const size_t h_max_off = ((size_t)H.max_off > (size_t)dyn_max) ? (size_t)H.max_off : (size_t)dyn_max;
   const size_t local_max = (h_max_off > (size_t)region_offset) ? (h_max_off - (size_t)region_offset) : 0;
   const bool no_cursor = (local_max <= (size_t)262144) ||
      (frame <= pub_frame + 4 && h_max_off <= (size_t)262144);
   // 105 v2: complete 512 KB pre-lookahead bridge for both rt slots and a 128 KB post-fresh tail
   // after the first fresh matrix is found (4x tighter than 512 KB with zero missed writes).
   const size_t pre_lookahead = (size_t)524288;
   const size_t post_fresh_tail = (size_t)65536;
   size_t start = start_align;
   size_t end = reg_sz;
   if (no_cursor)
   {
      const size_t min_cap = (size_t)262144;
      const size_t dyn_cap = (local_max + (size_t)131072 + (size_t)255) & ~(size_t)255;
      const size_t raw_cap = (min_cap > dyn_cap) ? min_cap : dyn_cap;
      end = (reg_sz < raw_cap) ? reg_sz : raw_cap;
      c->cursor = start_align;
   }
   else
   {
      start = (c->cursor < reg_sz) ? c->cursor : start_align;
      const size_t pre_end = start + pre_lookahead;
      end = (pre_end < reg_sz) ? pre_end : reg_sz;
   }

   bool seen_fresh = false;
   size_t cand_cursor = start;
   int written = 0;
   LONG64 local_already = 0;
   size_t off = start;
   for (; off + 64 <= end; off += 256)
   {
      _mm_prefetch(reinterpret_cast<const char*>(base + off + 1024), _MM_HINT_T0);
      float* m = reinterpret_cast<float*>(base + off);
      // 1-float prefilter (also rejects NaN via !(<=))
      const float m0 = m[0];
      if (!(m0 >= ref0_lo && m0 <= ref0_hi))
         continue;
      // 4-diagonal prefilter (diagonal elements are transpose-invariant)
      const float m5 = m[5];
      if (!(m5 >= ref5_lo && m5 <= ref5_hi))
         continue;
      const float m10 = m[10];
      if (!(m10 >= ref10_lo && m10 <= ref10_hi))
         continue;
      const float m15 = m[15];
      if (!(m15 >= ref15_lo && m15 <= ref15_hi))
         continue;
      // Already-shifted check first so ref+shift(frame) always rides breadcrumbs even when
      // |dy * ref[15]| exceeds ref_eps. Check preferred orientation then the other one; each
      // uses its own 2-element fast reject (transposed: 8,9; plain: 2,6).
      bool is_shifted = false;
      for (int t = pref_t; ; t = alt_t)
      {
         const int fi0 = t ? 8 : 2;
         const int fi1 = t ? 9 : 6;
         if (fabsf(m[fi0] - shifted[t][fi0]) <= shifted_tol[t][fi0] &&
             fabsf(m[fi1] - shifted[t][fi1]) <= shifted_tol[t][fi1])
         {
            bool all = true;
            for (int i = 0; i < 16; ++i)
            {
               if (i == fi0 || i == fi1)
                  continue;
               if (!(fabsf(m[i] - shifted[t][i]) <= shifted_tol[t][i]))
               {
                  all = false;
                  break;
               }
            }
            if (all)
            {
               is_shifted = true;
               break;
            }
         }
         if (t == alt_t)
            break;
      }
      if (is_shifted)
      {
         ++local_already;
         if (!no_cursor && !seen_fresh && local_already <= 24)
         {
            cand_cursor = off + 256;
            const size_t next_end = cand_cursor + pre_lookahead;
            if (next_end > end)
               end = (next_end < reg_sz) ? next_end : reg_sz;
         }
         continue;
      }
      // 105 v4: no-division unjittered prefilter ahead of the 16-float canonical compare;
      // rejects stale VP + shift(N-k) matrices in ~3 cycles instead of two StickyCanonDelta calls.
      auto is_unjit_fast = [](const float* mm, bool t) -> bool {
         const float l3sq = t
            ? (mm[12] * mm[12] + mm[13] * mm[13] + mm[14] * mm[14])
            : (mm[3] * mm[3] + mm[7] * mm[7] + mm[11] * mm[11]);
         if (l3sq < 0.5f)
            return true;
         const float dx_dot = t
            ? (mm[0] * mm[12] + mm[1] * mm[13] + mm[2] * mm[14])
            : (mm[0] * mm[3] + mm[4] * mm[7] + mm[8] * mm[11]);
         const float dy_dot = t
            ? (mm[4] * mm[12] + mm[5] * mm[13] + mm[6] * mm[14])
            : (mm[1] * mm[3] + mm[5] * mm[7] + mm[9] * mm[11]);
         const float lim = 1e-5f * l3sq;
         return (fabsf(dx_dot) < lim) && (fabsf(dy_dot) < lim);
      };
      float dref = 1.0f;
      int use_t = pref_t;
      bool matched = false;
      if (is_unjit_fast(m, pref_t != 0))
      {
         dref = StickyCanonDelta(ref, m, pref_t != 0);
         if (dref <= ref_eps)
         {
            matched = true;
            use_t = pref_t;
         }
      }
      if (!matched && is_unjit_fast(m, alt_t != 0))
      {
         dref = StickyCanonDelta(ref, m, alt_t != 0);
         if (dref <= ref_eps)
         {
            matched = true;
            use_t = alt_t;
         }
      }
      if (!matched)
         continue;
      // Matched only unjittered canonicals, so the fresh check has already passed.
      {
         InterlockedIncrement64(&g_shit_covered);
         InterlockedIncrement(&g_shit_win_cov);
         InterlockedIncrement(&g_shit_frame_cov);
         InterlockedIncrement(&g_shit_wd[(dref <= 1e-5f) ? 0 : 1]);
         InterlockedIncrement(&g_shit_dw[(dref <= 1e-5f) ? 0 : 1]);
         memcpy(m, shifted[use_t], 64);
         ++written;
         InterlockedIncrement(&g_frame_geom_jit_writes[(uint32_t)frame & 15u]);
         InterlockedIncrement(&g_shit_frame_wr);
         InterlockedIncrement64(&g_shit_writes);
         InterlockedIncrement(&g_ref38_written);
         InterlockedIncrement(&g_shit_hdl_rt_wr[H.rt_slot & 3]);
         // 101: trigger overflow CB pool handle discovery before a known handle's writes reach
         // the last 384 KB of a >= 1 MB pool.
         const size_t abs_off_chk = (size_t)region_offset + off;
         if (hidx >= 0 && hidx < 63 && reg_sz >= (size_t)1048576 &&
             abs_off_chk >= reg_sz - (size_t)393216)
         {
            const LONG64 bit = (LONG64)(1ULL << hidx);
            if ((InterlockedCompareExchange64(&g_ovf_probed_mask, 0, 0) & bit) == 0)
            {
               InterlockedOr64(&g_ovf_probed_mask, bit);
               const LONG want_until = frame + 8;
               LONG cur_u = InterlockedCompareExchange(&g_ovf_watch_until, 0, 0);
               while (cur_u < want_until)
               {
                  const LONG prev_u = InterlockedCompareExchange(&g_ovf_watch_until, want_until, cur_u);
                  if (prev_u == cur_u)
                     break;
                  cur_u = prev_u;
               }
               InterlockedExchange(&g_ovf_last_trigger, frame);
            }
         }
         const bool first_fresh = !seen_fresh;
         seen_fresh = true;
         if (no_cursor)
         {
            if (off + (size_t)65536 >= end && end < reg_sz)
            {
               const size_t next_end = off + (size_t)131072;
               end = (next_end < reg_sz) ? next_end : reg_sz;
            }
            const size_t abs_off = (size_t)region_offset + off;
            if (hidx >= 0 && hidx < kStickyHandlesMax && abs_off <= (size_t)0x7FFFFFFFull)
            {
               LONG cur_max = InterlockedCompareExchange(&g_hdl_max_off[hidx], 0, 0);
               while ((LONG)abs_off > cur_max)
               {
                  const LONG prev_max = InterlockedCompareExchange(&g_hdl_max_off[hidx], (LONG)abs_off, cur_max);
                  if (prev_max == cur_max)
                     break;
                  cur_max = prev_max;
               }
            }
         }
         else
         {
            // 105: tighten the window to the post-fresh tail once the first fresh matrix is found,
            // and only extend forward for subsequent fresh writes of the same Unmap batch.
            const size_t want_end = off + 256 + post_fresh_tail;
            const size_t clamped = (want_end < reg_sz) ? want_end : reg_sz;
            if (first_fresh)
               end = clamped;
            else if (clamped > end)
               end = clamped;
         }
      }
   }
   if (local_already > 0)
   {
      InterlockedAdd64(&g_shit_covered, local_already);
      InterlockedExchangeAdd(&g_shit_win_cov, (LONG)local_already);
      InterlockedExchangeAdd(&g_shit_frame_cov, (LONG)local_already);
      InterlockedAdd64(&g_shit_already, local_already);
   }
   if (!no_cursor && seen_fresh)
      c->cursor = cand_cursor;
   return written;
}

// Runs before ++g_pass_frame_id / StickyTick, while the published table generation is unchanged.
// Native device/context deliberately bypass ReShade's map hooks. NO_OVERWRITE is mandatory here:
// DISCARD would replace the whole pool and turn the diagnostic into a different experiment.
static void StickyRestoreTouched(ID3D11Device* native_device)
{
   if (InterlockedCompareExchange(&g_shit_restore_pending, 0, 0) == 0)
      return;
   while (InterlockedCompareExchange(&g_shit_restore_lock, 1, 0) != 0)
      YieldProcessor();
   const LONG pending = InterlockedExchange(&g_shit_restore_pending, 0);
   const LONG frame = g_pass_frame_id;
   com_ptr<ID3D11DeviceContext> ctx;
   if (native_device != nullptr)
      native_device->GetImmediateContext(&ctx);
   if (ctx.get() == nullptr)
   {
      for (int i = 0; i < kStickyTableMax; ++i)
      {
         StickyRestoreSlot& r = g_shit_restore[i];
         if (r.held != nullptr)
            r.held->Release();
         r.held = nullptr;
         r.frame = -1;
      }
      InterlockedExchangeAdd(&g_shit_restore_mapfail, pending);
      MemoryBarrier();
      InterlockedExchange(&g_shit_restore_lock, 0);
      return;
   }

   uint64_t run_handle = 0;
   ID3D11Buffer* run_buf = nullptr;   // own reference keeps a mapped run alive after slot releases
   bool run_mapped = false;
   D3D11_BUFFER_DESC run_desc = {};
   D3D11_MAPPED_SUBRESOURCE mapped = {};
   for (int i = 0; i < kStickyTableMax; ++i)
   {
      StickyRestoreSlot& r = g_shit_restore[i];
      if (r.held == nullptr)
         continue;
      if (r.frame != frame)
      {
         r.held->Release();
         r.held = nullptr;
         r.frame = -1;
         continue;
      }
      if (r.handle != run_handle)
      {
         if (run_mapped)
         {
            ctx->Unmap(run_buf, 0);
            run_buf->Release();
            run_buf = nullptr;
            run_mapped = false;
         }
         run_handle = r.handle;
         run_desc = {};
         r.held->GetDesc(&run_desc);
         const bool mappable = (run_desc.Usage == D3D11_USAGE_DYNAMIC &&
            (run_desc.CPUAccessFlags & D3D11_CPU_ACCESS_WRITE) != 0);
         if (mappable && SUCCEEDED(ctx->Map(r.held, 0, D3D11_MAP_WRITE_NO_OVERWRITE, 0, &mapped)))
         {
            run_buf = r.held;
            run_buf->AddRef();
            run_mapped = true;
            InterlockedIncrement(&g_shit_restore_mapok);
         }
         else
         {
            InterlockedIncrement(&g_shit_restore_mapfail);
         }
      }
      if (run_mapped)
      {
         if (r.offset + 64ull > run_desc.ByteWidth)
         {
            InterlockedIncrement(&g_shit_restore_mapfail);
         }
         else
         {
            uint8_t* p = (uint8_t*)mapped.pData + r.offset;
            if (memcmp(p, r.after, 64) == 0)
            {
               memcpy(p, r.before, 64);
               InterlockedIncrement(&g_shit_restore_done);
            }
            else
            {
               // A late engine/other-writer store wins; never roll it back to our saved bytes.
               InterlockedIncrement(&g_shit_restore_changed);
            }
         }
      }
      r.held->Release();
      r.held = nullptr;
      r.frame = -1;
   }
   if (run_mapped)
   {
      ctx->Unmap(run_buf, 0);
      run_buf->Release();
   }
   MemoryBarrier();
   InterlockedExchange(&g_shit_restore_lock, 0);
}

// Mode 40: mode 38 proved the pool holds blocks equal to the TAA cb's view projection (window
// 60), that they can be written, and that a huge shift wrecks the picture - yet a 16 pixel shift
// moves nothing, and neither mode 24 nor mode 15 moves anything in this scene any more. That
// leaves exactly one question: does the pass that draws the visible geometry bind a window that
// holds that matrix? The draw hook knows (slot, handle, first, rt0), the unmap hook knows the
// bytes, so this mode only asks and never writes: every bind's window is scored against both
// reference matrices (view = TAA cb 4..19, view projection = TAA cb 60..75) and the answer is
// reported per vertex slot and per render target.
static LONG g_p40_binds = 0;
static LONG g_p40_view = 0;
static LONG g_p40_vp = 0;
static LONG g_p40_slot_binds[kSlotProbeMax] = {};
static LONG g_p40_slot_view[kSlotProbeMax] = {};
static LONG g_p40_slot_vp[kSlotProbeMax] = {};
// g_p42_rt (declared with the mode 38 switches) is filled by the mode 40 report: the pass that
// carries the view projection most often.

static float ScoreAgainstRef16(const float* block, const float* ref, bool transposed)
{
   float worst = 0.0f;
   for (int i = 0; i < 16; ++i)
   {
      const float r = transposed ? ref[(i % 4) * 4 + (i / 4)] : ref[i];
      const float scale = (fabsf(r) > 1.0f) ? fabsf(r) : 1.0f;
      const float d = fabsf(block[i] - r) / scale;
      if (d > worst)
         worst = d;
   }
   return worst;
}

static void ProbeSceneCbRef40Window(void* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle)
{
   if (g_taa_cam_valid == 0 || g_taa_cb_len < kRefWindow + 16)
      return;
   uint8_t* bytes = (uint8_t*)base;
   for (int i = 0; i < g_scene_bind_count; ++i)
   {
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle)
         continue;
      const uint64_t off = (uint64_t)bind.first * 16ull;
      uint32_t count = (bind.num > 0) ? bind.num : 1u;
      if (count > 16u)
         count = 16u;
      const uint64_t end = off + (uint64_t)count * 16ull;
      if (off < region_offset || end > region_offset + region_size)
         continue;
      if (bind.p40_frame == g_pass_frame_id)
         continue;
      bind.p40_frame = g_pass_frame_id;

      bind.p40_view = 0;
      bind.p40_vp = 0;
      for (uint32_t k = 0; k < count && bind.p40_vp == 0; ++k)
      {
         const float* m = (const float*)(bytes + (off - region_offset) + (uint64_t)k * 16ull);
         if (ScoreAgainstRef16(m, g_taa_cb + kRefWindow, false) <= 0.004f ||
            ScoreAgainstRef16(m, g_taa_cb + kRefWindow, true) <= 0.004f)
            bind.p40_vp = 1;
         if (ScoreAgainstRef16(m, g_taa_cam, false) <= 0.004f ||
            ScoreAgainstRef16(m, g_taa_cam, true) <= 0.004f)
            bind.p40_view = 1;
      }

      const int slot = (bind.slot >= 0 && bind.slot < kSlotProbeMax) ? bind.slot : 0;
      ++g_p40_binds;
      ++g_p40_slot_binds[slot];
      if (bind.p40_view != 0)
      {
         ++g_p40_view;
         ++g_p40_slot_view[slot];
      }
      if (bind.p40_vp != 0)
      {
         ++g_p40_vp;
         ++g_p40_slot_vp[slot];
         {
            while (InterlockedCompareExchange(&g_p40_rt_lock, 1, 0) != 0)
               YieldProcessor();
            bool known = false;
            for (int r = 0; r < g_p40_hit_rt_n; ++r)
               if (g_p40_hit_rt[r] == bind.rt0)
               {
                  ++g_p40_hit_rt_cnt[r];
                  if (bind.has_dsv != 0)
                     g_p40_hit_rt_dsv[r] = 1;
                  known = true;
               }
            if (!known && g_p40_hit_rt_n < 8)
            {
               g_p40_hit_rt[g_p40_hit_rt_n] = bind.rt0;
               g_p40_hit_rt_cnt[g_p40_hit_rt_n] = 1;
               g_p40_hit_rt_dsv[g_p40_hit_rt_n] = bind.has_dsv;
               ++g_p40_hit_rt_n;
            }
            MemoryBarrier();
            InterlockedExchange(&g_p40_rt_lock, 0);
         }
      }
   }
}

static void LogP40Probe(void)
{
   DiagLogF("MATJIT p40 binds=%ld view=%ld vp=%ld camlen=%ld cblen=%ld",
      (long)g_p40_binds, (long)g_p40_view, (long)g_p40_vp, (long)g_taa_cam_valid,
      (long)g_taa_cb_len);
   for (int s = 0; s < kSlotProbeMax; ++s)
      if (g_p40_slot_binds[s] != 0)
         DiagLogF("MATJIT p40 slot=%d binds=%ld view=%ld vp=%ld", s,
            (long)g_p40_slot_binds[s], (long)g_p40_slot_view[s], (long)g_p40_slot_vp[s]);
   int loc_n = 0;
   uint64_t loc_rt[8] = {};
   LONG loc_cnt[8] = {};
   uint8_t loc_dsv[8] = {};
   while (InterlockedCompareExchange(&g_p40_rt_lock, 1, 0) != 0)
      YieldProcessor();
   loc_n = g_p40_hit_rt_n;
   for (int r = 0; r < loc_n; ++r)
   {
      loc_rt[r] = g_p40_hit_rt[r];
      loc_cnt[r] = g_p40_hit_rt_cnt[r];
      loc_dsv[r] = g_p40_hit_rt_dsv[r];
   }
   InterlockedExchange(&g_p40_rt_lock, 0);

   int best = -1;
   for (int r = 0; r < loc_n; ++r)
   {
      DiagLogF("MATJIT p40 vp feeds idx=%d rt=%llX n=%ld", r, (unsigned long long)loc_rt[r],
         (long)loc_cnt[r]);
      if (best < 0 || loc_cnt[r] > loc_cnt[best])
         best = r;
   }
   g_p42_sel_n = 0;
   if (g_p42_want_idx >= 0 && g_p42_want_idx < loc_n)
      g_p42_rt = loc_rt[g_p42_want_idx];
   else if (best >= 0)
      g_p42_rt = loc_rt[best];
   if (g_p42_rt != 0)
      g_p42_sel[g_p42_sel_n++] = g_p42_rt;
   int new_big_n = 0;
   const LONG p42_min = g_p42_all ? 1 : 2000;
   for (int r = 0; r < loc_n && new_big_n < 8; ++r)
      if (loc_cnt[r] >= p42_min)
         g_p42_big[new_big_n++] = loc_rt[r];
   if (new_big_n > 0)
   {
      for (int r = 0; r < loc_n && new_big_n < 8; ++r)
         if (loc_cnt[r] < p42_min && loc_dsv[r] != 0)
            g_p42_big[new_big_n++] = loc_rt[r];
   }
   MemoryBarrier();
   g_p42_big_n = new_big_n;
   g_p40_binds = 0;
   g_p40_view = 0;
   g_p40_vp = 0;
   // 93: keep accumulating p40 RT hits until g_p42_big is actually promoted so slow/partial
   // frames don't wipe counters right before promotion.
   if (new_big_n > 0)
   {
      while (InterlockedCompareExchange(&g_p40_rt_lock, 1, 0) != 0)
         YieldProcessor();
      g_p40_hit_rt_n = 0;
      for (int r = 0; r < 8; ++r)
      {
         g_p40_hit_rt_cnt[r] = 0;
         g_p40_hit_rt_dsv[r] = 0;
      }
      g_p40_warm_frames = 0;
      MemoryBarrier();
      InterlockedExchange(&g_p40_rt_lock, 0);
   }
   for (int s = 0; s < kSlotProbeMax; ++s)
   {
      g_p40_slot_binds[s] = 0;
      g_p40_slot_view[s] = 0;
      g_p40_slot_vp[s] = 0;
   }
}

static int g_v2_require_pos = 0;     // mode 35: also require the camera position
static LONG g_v2_blocks = 0;
static LONG g_v2_hits = 0;
static LONG g_v2_written = 0;
static volatile LONG g_v2_best_micro = 1000000000;
static float g_v2_dump[16] = {};
static volatile LONG g_v2_dump_ready = 0;

static int PatchSceneCbV2Window(void* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, float dx, float dy)
{
   if (g_taa_cam_valid == 0)
      return 0;
   uint8_t* bytes = (uint8_t*)base;
   int written = 0;
   for (int i = 0; i < g_scene_bind_count; ++i)
   {
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle)
         continue;

      const uint64_t off = (uint64_t)bind.first * 16ull;
      uint32_t count = (bind.num > 0) ? bind.num : 1u;
      if (count > 64u)
         count = 64u;
      const uint64_t end = off + (uint64_t)count * 16ull;
      if (off < region_offset || end > region_offset + region_size)
         continue;

      // The search runs once per bind per frame and the answer is cached: this function is
      // called on every map of the handle in mode 34, and rescanning 64 constants thousands of
      // times per frame is what makes the every map variant unaffordable.
      if (bind.cam_found == 0)
      {
         bind.cam_found = 2;
         for (uint32_t k = 0; k < count; ++k)
         {
            float* m = (float*)(bytes + (off - region_offset) + (uint64_t)k * 16ull);
            bool transposed = false;
            if (!IsAffineCameraV2(m, &transposed))
               continue;
            const float score = CameraBasisSimilarity(m, g_taa_cam);
            InterlockedIncrement(&g_v2_blocks);
            const LONG micro = (LONG)(score * 1000000.0f);
            if (micro < g_v2_best_micro)
            {
               const LONG previous = InterlockedCompareExchange(&g_v2_best_micro, micro,
                  g_v2_best_micro);
               if (micro < previous && g_v2_dump_ready == 0)
               {
                  memcpy(g_v2_dump, m, 64);
                  InterlockedExchange(&g_v2_dump_ready, 1);
               }
            }
            if (score > 0.02f)
               continue;
            if (g_v2_require_pos != 0 && !TranslationMatchesCamera(m))
               continue;
            InterlockedIncrement(&g_v2_hits);
            bind.cam_found = 1;
            bind.cam_off = (uint32_t)(off + (uint64_t)k * 16ull);
            if (DiagBindLogWanted())
               DiagLogF("MATJIT v2 slot=%d first=%u k=%u off=%llu score=%.5f transposed=%d rt=%llX",
                  bind.slot, bind.first, k, (unsigned long long)bind.cam_off,
                  score, (int)transposed, (unsigned long long)bind.rt0);
            break;
         }
      }
      if (bind.cam_found != 1)
         continue;
      if (bind.cam_off < region_offset || (uint64_t)bind.cam_off + 64 > region_offset + region_size)
         continue;

      float* m = (float*)(bytes + (bind.cam_off - region_offset));
      if (bind.state == 1 && memcmp(m, bind.value, 64) == 0)
         continue;                  // still holds what we wrote, so this map needs nothing
      if (!PatchCameraMatrixBlockV2(m, dx, dy, nullptr))
         continue;
      memcpy(bind.value, m, 64);
      bind.state = 1;
      ++written;
      ++g_v2_written;
   }
   return written;
}

static void LogV2Probe(void)
{
   DiagLogF("MATJIT v2 best=%ld.%06ld blocks=%ld hits=%ld wrote=%ld",
      (long)(g_v2_best_micro / 1000000), (long)(g_v2_best_micro % 1000000),
      (long)g_v2_blocks, (long)g_v2_hits, (long)g_v2_written);
   if (g_v2_dump_ready != 0)
   {
      DiagLogF("MATJIT v2 blk=%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f",
         g_v2_dump[0], g_v2_dump[1], g_v2_dump[2], g_v2_dump[3],
         g_v2_dump[4], g_v2_dump[5], g_v2_dump[6], g_v2_dump[7],
         g_v2_dump[8], g_v2_dump[9], g_v2_dump[10], g_v2_dump[11],
         g_v2_dump[12], g_v2_dump[13], g_v2_dump[14], g_v2_dump[15]);
      InterlockedExchange(&g_v2_dump_ready, 0);
   }
   g_v2_best_micro = 1000000000;
   g_v2_blocks = 0;
   g_v2_hits = 0;
   g_v2_written = 0;
}

static LONG g_match_blocks = 0;      // blocks that passed the camera test
static LONG g_match_hits = 0;        // ... and matched the TAA camera
static LONG g_match_written = 0;     // ... and were written

static int PatchSceneCbMatchedWindow(void* base, uint64_t region_offset, uint64_t region_size,
   uint64_t handle, float dx, float dy)
{
   if (g_taa_cam_valid == 0)
      return 0;
   uint8_t* bytes = (uint8_t*)base;
   int written = 0;
   for (int i = 0; i < g_scene_bind_count; ++i)
   {
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle)
         continue;

      const uint64_t off = (uint64_t)bind.first * 16ull;
      uint32_t count = (bind.num > 0) ? bind.num : 1u;
      if (count > 64u)
         count = 64u;
      const uint64_t end = off + (uint64_t)count * 16ull;
      if (off < region_offset || end > region_offset + region_size)
         continue;

      for (uint32_t k = 0; k < count; ++k)
      {
         float norm[16];
         bool transposed = false;
         if (!NormaliseCameraMatrix((const float*)(bytes + (off - region_offset) + (uint64_t)k * 16ull),
            norm, &transposed))
            continue;
         const float score = MatrixMatchScore(norm, g_taa_cam);
         NoteMatchScore(score, bind.slot, bind.first, k);
         InterlockedIncrement(&g_match_blocks);
         if (score > 0.002f)
            continue;
         InterlockedIncrement(&g_match_hits);

         float* m = (float*)(bytes + (off - region_offset) + (uint64_t)k * 16ull);
         if (bind.state == 1 && memcmp(m, bind.value, 64) == 0)
            break;
         if (!PatchCameraMatrixBlock(m, dx, dy, nullptr))
            break;
         memcpy(bind.value, m, 64);
         bind.state = 1;
         ++written;
         ++g_match_written;
         if (DiagBindLogWanted())
            DiagLogF("MATJIT match slot=%d first=%u k=%u off=%llu score=%.6f rt=%llX",
               bind.slot, bind.first, k, (unsigned long long)(off + (uint64_t)k * 16ull),
               score, (unsigned long long)bind.rt0);
         break;
      }
   }
   return written;
}

static void LogMatchProbe(void)
{
   DiagLogF("MATJIT match best=%ld.%06ld at slot=%ld first=%ld k=%ld | blocks=%ld hits=%ld wrote=%ld",
      (long)(g_match_best_micro / 1000000), (long)(g_match_best_micro % 1000000),
      (long)g_match_best_slot, (long)g_match_best_first, (long)g_match_best_k,
      (long)g_match_blocks, (long)g_match_hits, (long)g_match_written);
   g_match_best_micro = 1000000000;
   g_match_best_slot = -1;
   g_match_blocks = 0;
   g_match_hits = 0;
   g_match_written = 0;
}

static void LogSlotProbe(void)
{
   for (int s = 0; s < kSlotProbeMax; ++s)
   {
      SlotProbe& st = g_slot_probe[s];
      if (st.binds == 0)
         continue;
      DiagLogF("MATJIT probe slot=%d binds=%ld d0=%ld dk=%ld dsum=%ld none=%ld oob=%ld",
         s, (long)st.binds, (long)st.d0, (long)st.dk, (long)st.dsum, (long)st.none, (long)st.oob);
      st.binds = st.d0 = st.dk = st.dsum = st.none = st.oob = 0;
   }
   for (int i = 0; i < 8; ++i)
   {
      const LONG64 rt = InterlockedCompareExchange64(&g_probe_rt[i].rt, 0, 0);
      if (rt == 0)
         continue;
      DiagLogF("MATJIT probe rt=%llX binds=%ld cams=%ld", (unsigned long long)rt,
         (long)g_probe_rt[i].binds, (long)g_probe_rt[i].cams);
      InterlockedExchange64(&g_probe_rt[i].rt, 0);
      InterlockedExchange(&g_probe_rt[i].binds, 0);
      InterlockedExchange(&g_probe_rt[i].cams, 0);
   }
   DiagLogF("MATJIT probe total binds=%ld", (long)g_probe_binds);
   g_probe_binds = 0;
}

// Second route to the same bytes: if the engine uploads the bound constant buffer with
// UpdateSubresource instead of Map, the source array is what the GPU receives. dest_offset
// is where it lands inside the buffer, so the block sits at data + off - dest_offset.
static void PatchSceneCbUpdate(const void* data, uint64_t dest_offset, uint64_t size, uint64_t handle, float dx, float dy)
{
   if (data == nullptr || handle == 0)
      return;
   for (int i = 0; i < g_scene_bind_count; ++i)
   {
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle)
         continue;

      const uint64_t off = (uint64_t)bind.first * 16ull;
      if (off < dest_offset || off + 64 > dest_offset + size)
         continue;

      float* m = (float*)((uint8_t*)(uintptr_t)data + (off - dest_offset));
      if (bind.state == 1 && memcmp(m, bind.value, 64) == 0)
         return;

      bool transposed = false;
      if (!PatchCameraMatrixBlock(m, dx, dy, &transposed))
      {
         if (bind.state == 0)
         {
            bind.state = 2;
            DiagLogF("MATJIT bind miss (update) off=%llu first=%u dest_off=%llu size=%llu",
               (unsigned long long)off, bind.first, (unsigned long long)dest_offset,
               (unsigned long long)size);
         }
         return;
      }
      memcpy(bind.value, m, 64);
      if (bind.state != 1)
      {
         bind.state = 1;
         DiagLogF("MATJIT bind hit (update) off=%llu first=%u dest_off=%llu size=%llu transposed=%d",
            (unsigned long long)off, bind.first, (unsigned long long)dest_offset,
            (unsigned long long)size, (int)transposed);
      }
      return;
   }
}

// Mode 13: never write into the engine's pool at all.
//
// Writing the mapped pool measured ~50 us per 64 byte store (see 13-阶段四-A4-绑定定位.md), which
// turns a 12 ms frame into 57 ms. The same shift can be delivered without touching it: copy the
// bound constants out of the pool while it is mapped (reads are free), shift the copy, upload it
// into a small constant buffer of our own, and bind that one for the draws that read the pool.
// The copy happens once per frame per block; the draw side only sets state.
static int g_rebind_block_diff = 0;
static LONG g_rebind_binds = 0;

static void CaptureSceneCbBlocks(void* base, uint64_t region_offset, uint64_t region_size, uint64_t handle, float dx, float dy)
{
   for (int i = 0; i < g_scene_bind_count; ++i)
   {
      SceneCbBinding& bind = g_scene_binds[i];
      if (bind.handle != handle)
         continue;
      const uint64_t off = (uint64_t)bind.first * 16ull;
      if (off < region_offset || off + 256 > region_offset + region_size)
         continue;

      memcpy(bind.block, (const uint8_t*)base + (off - region_offset), 256);
      PatchCameraMatrixBlock((float*)bind.block, dx, dy, nullptr);
      bind.captured = true;
      bind.block_dirty = true;
   }

   // All copies of the camera block in a frame are identical today; if that ever stops being
   // true, the single shared constant buffer below would be wrong, so it is counted.
   const SceneCbBinding* first = nullptr;
   int diff = 0;
   for (int i = 0; i < g_scene_bind_count; ++i)
   {
      if (g_scene_binds[i].handle != handle || !g_scene_binds[i].captured)
         continue;
      if (first == nullptr)
      {
         first = &g_scene_binds[i];
         continue;
      }
      if (memcmp(first->block, g_scene_binds[i].block, 256) != 0)
         ++diff;
   }
   g_rebind_block_diff = diff;
}

static LONG g_rebind_created = 0;   // how many of our constant buffers exist (mode 17/19)

static ID3D11Buffer* GetRebindCb(ID3D11Device* device, SceneCbBinding& bind, bool cpu_writable)
{
   if (bind.rebind_cb == nullptr && device != nullptr)
   {
      D3D11_BUFFER_DESC desc = {};
      // Deliberately bigger than the 16 constants that get bound: a constant buffer that is
      // smaller than what the shader declares is rejected by some drivers, and the shader here
      // may well declare more than the per draw window.
      desc.ByteWidth = 4096;
      desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
      if (cpu_writable)
      {
         desc.Usage = D3D11_USAGE_DYNAMIC;
         desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
      }
      else
         desc.Usage = D3D11_USAGE_DEFAULT;   // mode 20: written by UpdateSubresource only
      ID3D11Buffer* buffer = nullptr;
      if (SUCCEEDED(device->CreateBuffer(&desc, nullptr, &buffer)))
      {
         bind.rebind_cb = buffer;
         ++g_rebind_created;
      }
   }
   return (ID3D11Buffer*)bind.rebind_cb;
}

// Called for every draw while mode 13 is on: ask for b0 (cheap, measured at ~1 ms/frame for all
// 4900 draws), and if it is one of the pools, point it at our copy for this draw only.
static void ApplyRebindCb(ID3D11Device* device, ID3D11DeviceContext* ctx)
{
   if (g_scene_bind_ctx.ctx != ctx)
   {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() == nullptr)
      return;

   ID3D11Buffer* cb = nullptr;
   UINT first = 0;
   UINT num = 0;
   g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, 1, &cb, &first, &num);
   if (cb == nullptr)
      return;
   const uint64_t handle = (uint64_t)(uintptr_t)cb;
   cb->Release();

   SceneCbBinding* bind = nullptr;
   for (int i = 0; i < g_scene_bind_count; ++i)
      if (g_scene_binds[i].handle == handle && g_scene_binds[i].first == first)
      {
         bind = &g_scene_binds[i];
         break;
      }
   if (bind == nullptr || !bind->captured)
      return;
   if (num == 0 || num > 16)      // one camera block is all we hold
      return;

   ID3D11Buffer* ours = GetRebindCb(device, *bind, true);
   if (ours == nullptr)
      return;

   if (bind->block_dirty)
   {
      D3D11_MAPPED_SUBRESOURCE mapped = {};
      if (FAILED(ctx->Map(ours, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
         return;
      memset(mapped.pData, 0, 4096);
      memcpy(mapped.pData, bind->block, 256);
      ctx->Unmap(ours, 0);
      bind->block_dirty = false;

      static int s_log = 0;
      if ((++s_log % 400) == 1)
         DiagLogF("MATJIT rebind upload binds=%d differing=%d", g_scene_bind_count, g_rebind_block_diff);
   }

   const UINT zero = 0;
   g_scene_bind_ctx.ctx1->VSSetConstantBuffers1(0, 1, &ours, &zero, &num);
   ++g_rebind_binds;
}

// Mode 13/16: deliver the shift from a constant buffer of our own, wrapped around the draw
// itself so the engine's binding is restored the moment it returns. This has no timing
// question at all: the value is in our buffer before the draw and gone after it, so it cannot
// be overwritten by the next Map(DISCARD) of the pool (see 15-交接-阶段四A5后.md §5).
//
//   13 = rebind at most one eligible draw per frame (the crash bisect: is rebinding legal at all)
//   16 = rebind every eligible draw (the real thing)
static LONG g_cur_draw_index = -1;      // draw index of the draw the hook is inside of
static LONG g_rebind_this_frame = 0;
static LONG g_rebind_draws = 0;
static LONG g_rebind_uploads = 0;

static bool WrapRebindDraw(ID3D11Device* device, ID3D11DeviceContext* ctx, LONG draw_index,
   std::function<void()>* draw)
{
   if (draw == nullptr || draw_index < 0 || draw_index >= kScenePlanMax)
      return false;
   // 13/17 stay capped at one draw per frame so the bisect cannot be hidden by a burst; 19 is
   // deliberately uncapped, it has to reach all 512 creates in a single frame.
   if ((g_matjit_mode == 13 || g_matjit_mode == 17) && g_rebind_this_frame >= 1)
      return false;

   const SceneDrawPlan& plan = g_scene_plan[draw_index];
   if (!plan.valid || !plan.with_b0)
      return false;

   SceneCbBinding* bind = nullptr;
   for (int i = 0; i < g_scene_bind_count; ++i)
      if (g_scene_binds[i].handle == plan.handle && g_scene_binds[i].first == plan.first)
      {
         bind = &g_scene_binds[i];
         break;
      }
   if (bind == nullptr || !bind->captured)
      return false;

   if (g_scene_bind_ctx.ctx != ctx)
   {
      g_scene_bind_ctx.ctx1.reset();
      ctx->QueryInterface(&g_scene_bind_ctx.ctx1);
      g_scene_bind_ctx.ctx = ctx;
   }
   if (g_scene_bind_ctx.ctx1.get() == nullptr)
      return false;

   // Nothing to restore means we would leave our buffer bound for the rest of the frame.
   ID3D11Buffer* original = nullptr;
   UINT original_first = 0;
   UINT original_num = 0;
   g_scene_bind_ctx.ctx1->VSGetConstantBuffers1(0, 1, &original, &original_first, &original_num);
   if (original == nullptr)
      return false;

   ID3D11Buffer* ours = GetRebindCb(device, *bind, g_matjit_mode != 20 && g_matjit_mode != 21);
   if (ours == nullptr)
   {
      original->Release();
      return false;
   }

   // Mode 19 splits mode 17 in half: the constant buffer is created, but nothing is mapped,
   // nothing is uploaded and nothing is bound. Stable here but not in 17 means Map(ours) is
   // the killer; a crash here means CreateBuffer at draw time is already fatal.
   if (g_matjit_mode == 19)
   {
      original->Release();
      ++g_rebind_this_frame;
      return false;
   }

   static int s_trace = 0;
   const bool trace = (s_trace < 6);

   if (trace)
      DiagLogF("REBIND step1 handle=%llX first=%u num=%u dirty=%d trace=%d",
         (unsigned long long)plan.handle, plan.first, bind->num, (int)bind->block_dirty, s_trace);

   // Mode 20: exactly what mode 16 does, except the upload never goes through Map. Map on our
   // own buffer from inside a draw is the only call modes 13 and 17 both died on (17 crashed
   // while mode 19, which creates the same buffer and never maps it, ran for minutes), so the
   // bytes go in with UpdateSubresource into a DEFAULT resource instead.
   if (g_matjit_mode == 20 || g_matjit_mode == 21)
   {
      // Mode 21 is mode 20 with the upload removed: the buffer exists, the engine's slot is
      // replaced by it, but nothing is written. If that dies, binding at draw time is fatal on
      // its own; if it lives, the per frame write is the fatal half.
      if (g_matjit_mode == 20 && (bind->block_dirty || bind->rebind_num != bind->num))
      {
         // UpdateSubresource reads ByteWidth bytes from the pointer, and block is only 256, so
         // the copy is staged in a zeroed scratch buffer of the buffer's real size.
         static uint8_t s_scratch[4096];
         memset(s_scratch, 0, sizeof(s_scratch));
         memcpy(s_scratch, bind->block, 256);
         ctx->UpdateSubresource(ours, 0, nullptr, s_scratch, 0, 0);
         bind->block_dirty = false;
         bind->rebind_num = bind->num;
         ++g_rebind_uploads;
      }
   }
   else if (bind->block_dirty || bind->rebind_num != bind->num)
   {
      D3D11_MAPPED_SUBRESOURCE mapped = {};
      if (FAILED(ctx->Map(ours, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
      {
         original->Release();
         return false;
      }
      memcpy(mapped.pData, bind->block, 256);
      ctx->Unmap(ours, 0);
      bind->block_dirty = false;
      bind->rebind_num = bind->num;
      ++g_rebind_uploads;
      if (trace)
         DiagLogF("REBIND step2 uploaded");
      // Mode 17 is the bisect of the bisect: create and upload, never bind and never wrap.
      if (g_matjit_mode == 17)
      {
         original->Release();
         ++g_rebind_this_frame;
         return false;
      }
   }

      const UINT zero = 0;
   if (trace)
      DiagLogF("REBIND step3 bind ours=%p num=%u", (void*)ours, bind->num);
   g_scene_bind_ctx.ctx1->VSSetConstantBuffers1(0, 1, &ours, &zero, &bind->num);
   if (trace)
      DiagLogF("REBIND step4 draw");
   (*draw)();
   if (trace)
      DiagLogF("REBIND step5 restore orig=%p first=%u num=%u", (void*)original, original_first, original_num);
   g_scene_bind_ctx.ctx1->VSSetConstantBuffers1(0, 1, &original, &original_first, &original_num);
   if (trace)
      DiagLogF("REBIND step6 ok");
   if (trace)
      ++s_trace;
   original->Release();
   ++g_rebind_this_frame;
   ++g_rebind_draws;
   return true;
}

static void ProbeUnmapBufferRegion(reshade::api::device* device, reshade::api::resource resource)
{
   BigBufferMap* map = nullptr;
   for (int i = 0; i < 8; ++i)
   {
      if (g_big_maps[i].handle == resource.handle)
      {
         map = &g_big_maps[i];
         break;
      }
   }
   // Mode 8: the scene VS b0 lives in a buffer that never shows up in g_big_maps (measured:
   // every scene bind logged pooled=0), so the lookup runs on the full mapped table and does
   // not need a pool match. The pointer dies with the unmap, so it is cleared either way.
   if ((g_matjit_mode == 8 || g_matjit_mode == 10 || g_matjit_mode == 13 || g_matjit_mode == 15 ||
      g_matjit_mode == 16 || g_matjit_mode == 17 || g_matjit_mode == 18 || g_matjit_mode == 19 ||
      g_matjit_mode == 20 || g_matjit_mode == 21 || g_matjit_mode == 22 || g_matjit_mode == 23 ||
      g_matjit_mode == 24 || g_matjit_mode == 25 || g_matjit_mode == 26 ||
      g_matjit_mode == 27 || g_matjit_mode == 28 || g_matjit_mode == 29 ||
      g_matjit_mode == 30 || g_matjit_mode == 32 || g_matjit_mode == 33 ||
      g_matjit_mode == 34 || g_matjit_mode == 35 || g_matjit_mode == 36 ||
      g_matjit_mode == 37 || g_matjit_mode == 38 || g_matjit_mode == 40) && resource.handle != 0)
   {
      NoteDiagThread(g_diag_unmap_threads);
      for (int i = 0; i < kTlMappedMax; ++i)
      {
         if (tl_mapped[i].handle != resource.handle)
            continue;
         void* bytes = tl_mapped[i].data;
         const uint64_t region_offset = tl_mapped[i].offset;
         const uint64_t region_size = tl_mapped[i].size;
         const bool write_discard = tl_mapped[i].write_discard;
         tl_mapped[i].data = nullptr;
         tl_mapped[i].write_discard = false;
         InterlockedIncrement(&g_bind_unmap_events);
         if (bytes != nullptr && region_size != 0)
         {
            const LONG frame = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
            const LONG bp_gen = g_bind_progress_gen;
            int slot = -1;
            for (int h = 0; h < 8; ++h)
               if (g_bind_progress[h].handle == resource.handle)
               {
                  slot = h;
                  break;
               }
            BindHandleProgress& prog = g_bind_progress[(slot >= 0) ? slot : 0];
            const bool fresh = (prog.handle != resource.handle || prog.frame != frame || prog.gen != bp_gen);
            if (fresh)
            {
               prog.handle = resource.handle;
               prog.frame = frame;
               prog.gen = bp_gen;
               prog.total = 0;
               prog.written = 0;
               for (int b = 0; b < g_scene_bind_count; ++b)
                  if (g_scene_binds[b].handle == resource.handle)
                  {
                     ++prog.total;
                     if (!g_scene_binds[b].mapseen)
                     {
                        g_scene_binds[b].mapseen = true;
                        if (DiagBindLogWanted())
                           DiagLogF("MATJIT bind mapseen handle=%llX first=%u region=%llu+%llu n_binds=%d",
                              (unsigned long long)resource.handle, g_scene_binds[b].first,
                              (unsigned long long)region_offset, (unsigned long long)region_size,
                              g_scene_bind_count);
                     }
                  }
            }

            // All blocks of this pool are written in the first map cycle of the frame: the
            // camera is constant for the whole frame, and spreading the writes over ~9k
            // separate map cycles is what made each 64 byte store cost tens of microseconds.
            // Sticky delivery: the blocks are known, so the shift goes straight onto the bytes
            // the engine has just uploaded and neither the per draw slot sweep nor the camera
            // readback is needed any more. Runs on every map that covers a block, because a later
            // upload in the same frame overwrites an earlier patch.
            // Sticky is a reference source, not the delivery: the pool holds one copy of the
            // view projection per draw (~260 per frame measured in dev), so writing only the few
            // identified blocks moves nothing visible. The ref38 writer below already patches
            // every copy; all it lacks on a player's machine is the reference matrix, and that is
            // exactly what the identified block provides - read once per frame, before the writer
            // has touched it.
            if (g_sticky_enable == 1 && g_sticky_n > 0 && g_sticky_identify == 0)
               StickyRefreshReference((uint8_t*)bytes, region_offset, region_size, resource.handle, frame);
            // jitsticky=2: the table replaces the sweep. The reference is refreshed first (these are
            // the bytes the engine has just uploaded and the table has not written them yet), then
            // the table's blocks are shifted. Runs on every map of the frame, because a later
            // upload in the same frame overwrites an earlier patch.
            // 57: delivery stays off while the sweep is scanning, one writer at a time. Letting both
            // run was tried and reverted: with the table delivering and the sweep sweeping in the
            // same frames the two disagree on which blocks are the view projection, and 40% of the
            // 0.667-rate screenshots came back with the ground collapsed to black (t2.bmp).
            // 69: scanwin.txt keeps both running inside the scan window as well; the sweep only
            // learns there (see g_scan_win).
            // 98: When a live table is published and g_rescan_store == 0, PatchSceneCbRef38Window is
            // learn-only (sweep_store == false), so keeping HandleRefreshRef + DeliverHandle active
            // preserves single-writer delivery (zero w=0 gap) and supplies 0-frame-lag VP(frame) to
            // RefAlreadyShifted during camera motion instead of 1-frame-stale TAA GPU readback.
            const bool live_rescan_delivery = (g_rescan_store == 0 && g_sticky_enable == 2 &&
               g_matjit_mode == 38 && StickyTableLive() != nullptr);
            const bool scan_delivery = (g_scan_win != 0 && g_sticky_enable == 2 && g_matjit_mode == 38) ||
               live_rescan_delivery;
            if (g_sticky_enable == 2 && (g_sticky_identify == 0 || scan_delivery) &&
               g_matjit_mode == 38 && !JitterForcedOff())
            {
               StickyTable* live_tbl = StickyTableLive();
               if (live_tbl != nullptr && live_tbl->handle_count > 0)
               {
                  int hidx = StickyFindHandleIndex(live_tbl, resource.handle);
                  // 101: atomically promote a dynamically allocated overflow CB pool handle whose
                  // candidate was observed bound to a P42Selected(rt0) draw during the watch window.
                  if (hidx < 0 && region_size == 4194304ull &&
                      frame <= InterlockedCompareExchange(&g_ovf_watch_until, 0, 0) + 8 &&
                      InterlockedCompareExchange(&g_ovf_cand_count, 0, 0) > 0 &&
                      InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame)
                  {
                     OverflowHandleCand cand = {};
                     bool cand_hit = false;
                     const LONG cnt = InterlockedCompareExchange(&g_ovf_cand_count, 0, 0);
                     for (LONG ci = 0; ci < cnt && ci < kOverflowCandMax; ++ci)
                        if (g_ovf_cands[ci].handle == resource.handle)
                        {
                           cand = g_ovf_cands[ci];
                           cand_hit = true;
                           break;
                        }
                     if (cand_hit)
                     {
                        float ref[16];
                        float sdx = 0.0f, sdy = 0.0f;
                        if (g_taa_cb_len >= kRefWindow + 16 && SnapshotJitRef(ref) &&
                            ComputeFrameMatJitDelta(frame, &sdx, &sdy))
                        {
                           const float ref_eps = (float)g_ref_match_x1e6 * 1e-6f;
                           const float ax = fabsf(sdx) * 1.5f + 0.001f;
                           const float ay = fabsf(sdy) * 1.5f + 0.001f;
                           const float diag_tol_x = (ax > 0.002f) ? ax : 0.002f;
                           const float diag_tol_y = (ay > 0.002f) ? ay : 0.002f;
                           const float r0 = ref[0], r5 = ref[5], r10 = ref[10], r15 = ref[15];
                           const float r0_tol = diag_tol_x * ((fabsf(r0) > 1.0f) ? fabsf(r0) : 1.0f);
                           const float r5_tol = diag_tol_y * ((fabsf(r5) > 1.0f) ? fabsf(r5) : 1.0f);
                           const float r10_tol = 0.002f * ((fabsf(r10) > 1.0f) ? fabsf(r10) : 1.0f);
                           const float r15_tol = 0.002f * ((fabsf(r15) > 1.0f) ? fabsf(r15) : 1.0f);
                           const size_t start_align = (size_t)(((region_offset + 255ull) & ~255ull) - region_offset);
                           const size_t reg_sz = (size_t)region_size;
                           const size_t scan_end = (reg_sz < (size_t)1048576) ? reg_sz : (size_t)1048576;
                           const uint8_t* ubytes = reinterpret_cast<const uint8_t*>(bytes);
                           int tr0_hits = 0, tr1_hits = 0;
                           for (size_t off = start_align; off + 64 <= scan_end &&
                                tr0_hits < 2 && tr1_hits < 2; off += 256)
                           {
                              const float* m = reinterpret_cast<const float*>(ubytes + off);
                              if (!(fabsf(m[0] - r0) <= r0_tol))
                                 continue;
                              if (!(fabsf(m[5] - r5) <= r5_tol) ||
                                  !(fabsf(m[10] - r10) <= r10_tol) ||
                                  !(fabsf(m[15] - r15) <= r15_tol))
                                 continue;
                              if (StickyShiftCached(m, frame, sdx, sdy))
                                 continue;
                              for (int t = 0; t < 2; ++t)
                              {
                                 const bool tr = (t != 0);
                                 if (StickyCanonDelta(ref, m, tr) > ref_eps)
                                    continue;
                                 float can[16];
                                 for (int r = 0; r < 4; ++r)
                                    for (int col = 0; col < 4; ++col)
                                       can[r * 4 + col] = tr ? m[col * 4 + r] : m[r * 4 + col];
                                 float ux = 0.0f, uy = 0.0f;
                                 UnjitterViewProj(can, &ux, &uy);
                                 if (fabsf(ux) < 1e-5f && fabsf(uy) < 1e-5f)
                                 {
                                    if (tr)
                                       ++tr1_hits;
                                    else
                                       ++tr0_hits;
                                 }
                              }
                           }
                           if (tr0_hits > 0 || tr1_hits > 0)
                           {
                              while (InterlockedCompareExchange(&g_ovf_append_lock, 1, 0) != 0)
                                 YieldProcessor();
                              int new_idx = -1;
                              if (StickyFindHandleIndex(live_tbl, resource.handle) < 0 &&
                                  live_tbl->handle_count < kStickyHandlesMax)
                              {
                                 new_idx = (int)live_tbl->handle_count;
                                 StickyHandleInfo& nh = live_tbl->handles[new_idx];
                                 memset(&nh, 0, sizeof(nh));
                                 nh.handle = cand.handle;
                                 nh.rt0 = cand.rt0;
                                 nh.rt_slot = cand.rt_slot;
                                 nh.transposed = (tr1_hits > tr0_hits) ? 1 : 0;
                                 nh.max_off = 4194304u;
                                 InterlockedExchange(&g_hdl_max_off[new_idx], 4194304);
                                 InterlockedExchange(&g_hdl_logged_commit[new_idx], 0);
                                 MemoryBarrier();
                                 InterlockedIncrement(&live_tbl->handle_count);
                              }
                              MemoryBarrier();
                              InterlockedExchange(&g_ovf_append_lock, 0);
                              if (new_idx >= 0)
                              {
                                 // 105: remove the promoted handle from the candidate pool (swap-pop).
                                 while (InterlockedCompareExchange(&g_ovf_cand_lock, 1, 0) != 0)
                                    YieldProcessor();
                                 const LONG pcnt = InterlockedCompareExchange(&g_ovf_cand_count, 0, 0);
                                 const LONG pclamped = (pcnt < kOverflowCandMax) ? pcnt : kOverflowCandMax;
                                 for (LONG ci = 0; ci < pclamped; ++ci)
                                 {
                                    if (g_ovf_cands[ci].handle == cand.handle)
                                    {
                                       const LONG last = pclamped - 1;
                                       if (ci != last)
                                          g_ovf_cands[ci] = g_ovf_cands[last];
                                       InterlockedExchange(&g_ovf_cand_count, last);
                                       break;
                                    }
                                 }
                                 MemoryBarrier();
                                 InterlockedExchange(&g_ovf_cand_lock, 0);
                                 char omsg[192];
                                 sprintf_s(omsg, "[Luma] SR: overflow handle promoted idx=%d h=%08llX rt=%u tr=%u reg_sz=%llu f=%ld",
                                    new_idx, (unsigned long long)(cand.handle & 0xFFFFFFFFull),
                                    (unsigned)cand.rt_slot,
                                    (unsigned)((tr1_hits > tr0_hits) ? 1 : 0),
                                    (unsigned long long)reg_sz, (long)frame);
                                 reshade::log::message(reshade::log::level::info, omsg);
                                 hidx = new_idx;
                              }
                           }
                        }
                     }
                  }
                  if (hidx >= 0)
                  {
                     InterlockedExchange(&g_shit_last_cov_frame, frame);
                     if (hidx < 63)
                        InterlockedOr64(&g_shit_hdl_seen, (LONG64)(1ULL << hidx));
                     const StickyHandleInfo& hi = live_tbl->handles[hidx];
                     // 102/110: overflow-promoted handles and secondary depth-bound passes (rt_slot >= 2) are
                     // delivery-only; never let them latch the global reference matrix (HandleRefreshRef).
                     const LONG base_hc = InterlockedCompareExchange(&g_ovf_base_handle_count, 0, 0);
                     if ((base_hc <= 0 || hidx < base_hc) && hi.rt_slot <= 1)
                        HandleRefreshRef((uint8_t*)bytes, region_offset, region_size, hi, frame, hidx);
                     float table_dx = 0.0f, table_dy = 0.0f;
                     const bool ref_latched = (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame);
                     if (ref_latched && ComputeFrameMatJitDelta(frame, &table_dx, &table_dy))
                        DeliverHandle((uint8_t*)bytes, region_offset, region_size,
                           hi, hidx, write_discard, frame, table_dx, table_dy);
                  }
               }
               else
               {
                  StickyTableRefreshRef((uint8_t*)bytes, region_offset, region_size, resource.handle, frame);
                  float table_dx = 0.0f, table_dy = 0.0f;
                  if (InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == frame &&
                      ComputeFrameMatJitDelta(frame, &table_dx, &table_dy))
                     StickyDeliverTable((uint8_t*)bytes, region_offset, region_size,
                        resource.handle, frame, table_dx, table_dy);
               }
            }
            if (g_patch_every_map || g_force_sweep_map != 0 || (fresh && prog.written < prog.total))
            {
               float dx = 0.0f, dy = 0.0f;
               if (ComputeFrameMatJitDelta(frame, &dx, &dy))
               {
                  if (g_matjit_mode == 13 || g_matjit_mode == 16 || g_matjit_mode == 17 ||
                     g_matjit_mode == 18 || g_matjit_mode == 19 || g_matjit_mode == 20 ||
                     g_matjit_mode == 21)
                  {
                     CaptureSceneCbBlocks(bytes, region_offset, region_size, resource.handle, dx, dy);
                     prog.written = prog.total;
                  }
                  else if (g_matjit_mode == 25)
                     prog.written += ProbeSceneCbWindow(bytes, region_offset, region_size,
                        resource.handle);
                  else if (g_matjit_mode == 28)
                     prog.written += PatchSceneCbScanWindow(bytes, region_offset, region_size,
                        resource.handle, dx, dy);
                  else if (g_matjit_mode == 29)
                     prog.written += PatchSceneCbMatchedWindow(bytes, region_offset, region_size,
                        resource.handle, dx, dy);
                  else if (g_matjit_mode == 30)
                     prog.written += PatchSceneCbRotationWindow(bytes, region_offset, region_size,
                        resource.handle, dx, dy);
                  else if (g_matjit_mode == 32)
                     prog.written += PatchSceneCbScanWindow(bytes, region_offset, region_size,
                        resource.handle, dx, dy);
                  else if (g_matjit_mode == 36)
                     prog.written += PatchSceneCbRefWindow(bytes, region_offset, region_size,
                        resource.handle, dx, dy);
                  else if (g_matjit_mode == 37)
                     prog.written += PatchSceneCbRef37Window(bytes, region_offset, region_size,
                        resource.handle, dx, dy);
                  else if (g_matjit_mode == 38)
                  {
                     // A pass restricted writer needs the pass table first. Learning it on the fly
                     // means a fresh start only has to say "44" in matjit.txt instead of running
                     // mode 40 by hand and switching over.
                     if (g_ref_only_rt && g_p42_big_n == 0)
                        ProbeSceneCbRef40Window(bytes, region_offset, region_size, resource.handle);
                     // jitsticky=2: once the hit table is published the sweep is the thing that
                     // costs the frame rate, so it only runs while the table is being built. A 57
                     // rescan keeps the pointer published but suppresses delivery (see the condition
                     // above), so the sweep has to run on g_shit_scanning too - otherwise a rescan
                     // over a live table neither writes nor learns (28 FAILED scan=0 in one run).
                     // 68: sweepsole.txt keeps the sweep running outside the scan window as the
                     // only writer (see g_sweep_sole).
                     if (g_sweep_sole != 0 || g_sticky_enable != 2 || StickyTableLive() == nullptr || g_shit_scanning != 0)
                        prog.written += PatchSceneCbRef38Window(bytes, region_offset, region_size,
                           resource.handle, dx, dy);
                  }
                  else if (g_matjit_mode == 40)
                     ProbeSceneCbRef40Window(bytes, region_offset, region_size, resource.handle);
                  else if (g_matjit_mode >= 33)
                     prog.written += PatchSceneCbV2Window(bytes, region_offset, region_size,
                        resource.handle, dx, dy);
                  else
                     prog.written += PatchSceneCbBinding(bytes, region_offset, region_size,
                        resource.handle, dx, dy);
               }
            }
         }
         break;
      }
   }

   if (map == nullptr || map->handle == 0)
      return;

   // The mapped pointer dies with the unmap, so everything that writes has to happen here.
   if (map->data != nullptr)
   {
      if (map->size >= (256u << 10))   // every pool that can hold per draw constants
         ApplyCameraMatrixJitter(map->data, map->size, map->handle);

#if DEVELOPMENT
      // Every big buffer gets scanned once, on its next unmap: which one holds the per draw
      // constants is exactly what this probe is trying to find out.
      if (g_matrix_scan_request != 0 && !map->scanned)
      {
         map->scanned = true;
         ScanForRepeatedMatrix(*map);
      }
#endif
   }

   // Never leave a pointer behind that the driver already took back.
   map->data = nullptr;
}
#endif // DEVELOPMENT


#if DEVELOPMENT
// ---------------------------------------------------------------------------
// Stage 2 probe: internal render resolution.
//
// The engine keeps its per pass view resolution scaling in a small dev settings
// system (module "Effect Composer"). The entries are plain floats and can be
// written at runtime from inside the process, which is far cheaper than trying
// to reverse D3D texture creation or the ViewResolution objects.
//
//   group    : 0x1403FCE90() -> 0x1403FCF70(root) -> 0x140CA18D0(mgr, "Effect Composer")
//   inner    : *(void**)(group + 8)                                  (0x1403FD420)
//   find     : 0x1403FFE00(inner, name) -> entry
//   set float: 0x1403FFCB0(inner, name, value)  (writes entry + 0x14 when type == 3)
//   entry    : int type @0x00, float value @0x14, name std::string @0x60 (size @0x70, cap @0x78)
//   entries  : vector<void*> at inner + 0xC0 .. inner + 0xC8
// ---------------------------------------------------------------------------
namespace EngineSettings
{
   static const unsigned __int64 kImageBase = 0x140000000ull;

   static void* EngineFn(unsigned __int64 va)
   {
      HMODULE exe = GetModuleHandleW(nullptr);
      return (char*)exe + (ptrdiff_t)(va - kImageBase);
   }

   static void* GetRoot()
   {
      using FnRoot = void* (*)();
      return ((FnRoot)EngineFn(0x1403FCE90))();
   }

   static void* GetGroup(void* manager)
   {
      using FnGroup = void* (*)(void*, const char*);
      return ((FnGroup)EngineFn(0x140CA18D0))(manager, "Effect Composer");
   }

   static void* GetInner(void* group)
   {
      return group != nullptr ? *(void**)((char*)group + 8) : nullptr;
   }

   static const char* EntryName(void* entry)
   {
      const size_t capacity = *(const size_t*)((char*)entry + 0x78);
      return capacity > 0xf ? *(const char**)((char*)entry + 0x60) : (const char*)entry + 0x60;
   }

   static float EntryValue(void* entry)
   {
      return *(float*)((char*)entry + 0x14);
   }

   static void* FindEntry(void* inner, const char* name)
   {
      using FnFind = void* (*)(void*, const char*);
      return ((FnFind)EngineFn(0x1403FFE00))(inner, name);
   }

   static void SetEntryFloat(void* inner, const char* name, float value)
   {
      using FnSet = void (*)(void*, const char*, float);
      ((FnSet)EngineFn(0x1403FFCB0))(inner, name, value);
   }

   // Logs every setting whose name smells like resolution/scaling, so we can see
   // what else is on offer (PostBlur Resolution Rate, Dynamic Resolution, ...).
   static void DumpRelatedEntries(void* inner)
   {
      char** begin = *(char***)((char*)inner + 0xc0);
      char** end = *(char***)((char*)inner + 0xc8);
      if (begin == nullptr || end == nullptr || end <= begin)
      {
         DiagLogF("SET: could not read the entry vector");
         return;
      }
      int total = 0, shown = 0;
      for (char** it = begin; it < end && total < 8192; ++it, ++total)
      {
         void* entry = *it;
         if (entry == nullptr)
            continue;
         const char* name = EntryName(entry);
         if (name == nullptr || name[0] == '\0')
            continue;
         if (strstr(name, "Resolution") == nullptr && strstr(name, "Rate") == nullptr && strstr(name, "Scale") == nullptr)
            continue;
         DiagLogF("SET: %-44s type=%d f=%.4f", name, *(int*)entry, EntryValue(entry));
         ++shown;
      }
      DiagLogF("SET: %d entries in the group, %d matched the resolution filter", total, shown);
   }

   // Reads Binaries/sr_rate.txt; when it holds a positive value, forces
   // "Resolution Rate Width/Height" to it. Keeping the value in the file means
   // the same build can be A/B tested just by editing that file.
   static void Tick(float output_w, float output_h)
   {
      float wanted = 0.f;
      FILE* file = nullptr;
      if (!SwitchOpen(&file, "sr_rate.txt", "r"))
         return;
      const int scanned = fscanf_s(file, "%f", &wanted);
      fclose(file);
      if (scanned != 1 || wanted <= 0.f || wanted > 8.f)
         return;

      static bool s_dumped = false;
      static int s_attempts = 0;
      static void* s_inner = nullptr;
      static float s_last_written = -1.f;

      // The registry only exists once the graphics modules have initialised, so keep
      // retrying instead of latching a failure on the first few frames.
      if (s_inner == nullptr)
      {
         ++s_attempts;
         void* root = GetRoot();
         void* manager = root != nullptr ? *(void**)root : nullptr;
         void* group = manager != nullptr ? GetGroup(manager) : nullptr;
         s_inner = GetInner(group);
         if (s_inner == nullptr)
         {
            if ((s_attempts % 40) == 1)
               DiagLogF("SET: retry %d, root %p manager %p group %p (output %.0fx%.0f)", s_attempts, root, manager, group, output_w, output_h);
            return;
         }
         DiagLogF("SET: resolved after %d attempts, root %p manager %p group %p inner %p", s_attempts, root, manager, group, s_inner);
         if (!s_dumped)
         {
            s_dumped = true;
            DumpRelatedEntries(s_inner);
         }
      }

      void* entry = FindEntry(s_inner, "Resolution Rate Width");
      if (entry == nullptr)
      {
         static bool s_entry_missing_logged = false;
         if (!s_entry_missing_logged)
         {
            s_entry_missing_logged = true;
            DiagLogF("SET: entry \"Resolution Rate Width\" not found");
         }
         return;
      }

      const int type = *(int*)entry;
      const float current = EntryValue(entry);
      if (type != 3)
      {
         if (s_last_written < 0.f)
         {
            s_last_written = 0.f;
            DiagLogF("SET: entry type is %d (expected 3 = float), not writing", type);
         }
         return;
      }

      if (s_last_written != wanted)
      {
         SetEntryFloat(s_inner, "Resolution Rate Width", wanted);
         SetEntryFloat(s_inner, "Resolution Rate Height", wanted);
         s_last_written = wanted;
         DiagLogF("SET: \"Resolution Rate Width/Height\" %.4f -> %.4f (read back %.4f)", current, wanted, EntryValue(entry));
      }
   }
}
#endif // DEVELOPMENT


// Reads PS slot 0 respecting D3D11.1 constant buffer offsetting (the engine binds a
// huge shared pool and offsets into it, so PSGetConstantBuffers alone gives zeros).
static bool DiagReadPSConstantBuffer(ID3D11DeviceContext* ctx, std::vector<float>& out, UINT& first_out, UINT& num_out)
{
   out.clear();
   first_out = num_out = 0;

   com_ptr<ID3D11Buffer> cb;
   com_ptr<ID3D11DeviceContext1> ctx1;
   ctx->QueryInterface(&ctx1);
   if (ctx1.get() != nullptr)
      ctx1->PSGetConstantBuffers1(0, 1, &cb, &first_out, &num_out);
   else
      ctx->PSGetConstantBuffers(0, 1, &cb);

   if (cb.get() == nullptr)
      return false;

   D3D11_BUFFER_DESC desc = {};
   cb->GetDesc(&desc);

   UINT byte_offset = first_out * 16;
   UINT byte_width = 0;
   if (num_out == 0 || num_out == 0xFFFFFFFFu)
   {
      first_out = 0;
      num_out = desc.ByteWidth / 16;
      byte_offset = 0;
      byte_width = desc.ByteWidth;
   }
   else
   {
      byte_width = num_out * 16;
      if (byte_offset + byte_width > desc.ByteWidth)
         byte_width = desc.ByteWidth - byte_offset;
   }
   if (byte_width < 16 || byte_width > 65536)
      return false;

   D3D11_BUFFER_DESC staging_desc = desc;
   staging_desc.Usage = D3D11_USAGE_STAGING;
   staging_desc.BindFlags = 0;
   staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   staging_desc.MiscFlags = 0;
   staging_desc.StructureByteStride = 0;
   staging_desc.ByteWidth = byte_width;

   com_ptr<ID3D11Device> device;
   ctx->GetDevice(&device);
   com_ptr<ID3D11Buffer> staging;
   if (FAILED(device->CreateBuffer(&staging_desc, nullptr, &staging)))
      return false;

   D3D11_BOX box = { byte_offset, 0, 0, byte_offset + byte_width, 1, 1 };
   ctx->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, cb.get(), 0, &box);

   D3D11_MAPPED_SUBRESOURCE mapped = {};
   if (FAILED(ctx->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)))
      return false;

   out.resize(byte_width / 4);
   memcpy(out.data(), mapped.pData, byte_width);
   ctx->Unmap(staging.get(), 0);
   return true;
}

#if DEVELOPMENT
// A1 probe: raw byte readback of an arbitrary constant buffer range. Unlike the helper
// above this keeps all four bytes of every float and works on any slot, which is what the
// "where does the scene vertex shader get its view projection" question needs. Blocking,
// so it only runs on the one diagnostic frame.
static bool DiagReadCbBytes(ID3D11DeviceContext* ctx, ID3D11Buffer* cb, UINT first, UINT num,
   UINT max_bytes, std::vector<uint8_t>& out)
{
   out.clear();
   if (ctx == nullptr || cb == nullptr)
      return false;

   D3D11_BUFFER_DESC desc = {};
   cb->GetDesc(&desc);

   UINT byte_offset = first * 16;
   UINT byte_width = (num == 0 || num == 0xFFFFFFFFu) ? desc.ByteWidth : (num * 16);
   if (byte_offset >= desc.ByteWidth)
      byte_offset = 0;
   if (byte_offset + byte_width > desc.ByteWidth)
      byte_width = desc.ByteWidth - byte_offset;
   if (byte_width > max_bytes)
      byte_width = max_bytes;
   byte_width &= ~15u;
   if (byte_width < 16)
      return false;

   D3D11_BUFFER_DESC staging_desc = desc;
   staging_desc.Usage = D3D11_USAGE_STAGING;
   staging_desc.BindFlags = 0;
   staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   staging_desc.MiscFlags = 0;
   staging_desc.StructureByteStride = 0;
   staging_desc.ByteWidth = byte_width;

   com_ptr<ID3D11Device> device;
   ctx->GetDevice(&device);
   if (device.get() == nullptr)
      return false;
   com_ptr<ID3D11Buffer> staging;
   if (FAILED(device->CreateBuffer(&staging_desc, nullptr, &staging)))
      return false;

   D3D11_BOX box = { byte_offset, 0, 0, byte_offset + byte_width, 1, 1 };
   ctx->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, cb, 0, &box);

   D3D11_MAPPED_SUBRESOURCE mapped = {};
   if (FAILED(ctx->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)))
      return false;

   out.resize(byte_width);
   memcpy(out.data(), mapped.pData, byte_width);
   ctx->Unmap(staging.get(), 0);
   return true;
}

// A1 probe: hex-free float dump, one constant buffer slot per line.
static void DiagDumpCbFloats(FILE* file, const char* tag, long draw_index, int slot, void* ptr,
   UINT first, UINT num, const std::vector<uint8_t>& bytes)
{
   fprintf(file, "%s d=%3ld slot=%d ptr=%p first=%u num=%u bytes=%u\n",
      tag, draw_index, slot, ptr, first, num, (unsigned)bytes.size());
   const size_t floats = bytes.size() / 4;
   for (size_t i = 0; i < floats; i += 4)
   {
      float quad[4] = { 0.f, 0.f, 0.f, 0.f };
      memcpy(quad, bytes.data() + i * 4, sizeof(float) * (std::min)((size_t)4, floats - i));
      fprintf(file, "  C %3d % .7e % .7e % .7e % .7e\n", (int)i, quad[0], quad[1], quad[2], quad[3]);
   }
}

// A1 probe, part 3: run the pending readbacks. Called from OnPresent, i.e. after the frame
// is submitted and the GPU has nothing queued, so Map returns immediately.
static void FlushPendingCbCopies(ID3D11Device* device)
{
   // Only while a dump is open: the readbacks belong to the frame that was just recorded,
   // and mixing them into a later frame's file would silently misalign the draw indices.
   if (g_pending_cb_copies.empty() || device == nullptr || g_pass_dump_file == nullptr)
      return;

   com_ptr<ID3D11DeviceContext> ctx;
   device->GetImmediateContext(&ctx);
   if (ctx.get() != nullptr)
   {
      if (g_cb_bytes_file == nullptr)
         (void)SwitchOpen(&g_cb_bytes_file, "vcb_out.txt", "w");
      if (g_cb_bytes_file != nullptr)
         fprintf(g_cb_bytes_file, "FRAME draws=%ld\n", (long)g_frame_draw_index);

      if (g_cb_bytes_file != nullptr)
      {
         for (const PendingCbCopy& rec : g_pending_cb_copies)
         {
            std::vector<uint8_t> bytes;
            if (DiagReadCbBytes(ctx.get(), rec.buffer.get(), rec.first, rec.num, rec.max_bytes, bytes))
               DiagDumpCbFloats(g_cb_bytes_file, rec.tag, rec.draw, rec.slot, rec.buffer.get(), rec.first, rec.num, bytes);
            else
               fprintf(g_cb_bytes_file, "%s d=%3ld READ FAILED (first=%u num=%u)\n", rec.tag, rec.draw, rec.first, rec.num);
         }
         fflush(g_cb_bytes_file);
      }
   }

   g_pending_cb_copies.clear();
}
#endif // DEVELOPMENT

#if DEVELOPMENT
static DXGI_FORMAT DiagViewFormat(ID3D11View* view, unsigned int* width = nullptr, unsigned int* height = nullptr)
{
   if (width) *width = 0;
   if (height) *height = 0;
   if (view == nullptr)
      return DXGI_FORMAT_UNKNOWN;
   com_ptr<ID3D11Resource> resource;
   view->GetResource(&resource);
   if (resource.get() == nullptr)
      return DXGI_FORMAT_UNKNOWN;
   D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
   resource->GetType(&dim);
   if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D)
      return DXGI_FORMAT_UNKNOWN;
   D3D11_TEXTURE2D_DESC desc = {};
   ((ID3D11Texture2D*)resource.get())->GetDesc(&desc);
   if (width) *width = desc.Width;
   if (height) *height = desc.Height;
   return desc.Format;
}

// Sub-pixel jitter injection.
//
// The engine's own TAA does NOT jitter (measured: wCameraProjJitter is exactly 0.0 on
// every frame, moving camera or not). DLSS is worthless without jitter, so we inject it
// ourselves by shifting the rasterizer viewport by a fraction of a pixel. That is
// mathematically equivalent to jittering the projection matrix, but needs no knowledge
// of the engine's matrix layout or constant buffer offsets.
//
// Only draws that write/tests depth at the scene resolution are offset: fullscreen post
// passes must NOT be shifted, otherwise every chained pass would add another jitter on
// top and the image would drift by several pixels.
#endif // DEVELOPMENT

// Off by default: injecting jitter breaks character shading (see the doc), so it is
// opt-in through Binaries/jitter_on.txt only.
static bool g_inject_jitter = true;

// Camera cbuffer readback: a GPU -> CPU copy followed by a blocking Map, which drains the
// pipeline once per frame. The switch exists to measure what that actually costs (the COST
// probe blames it for ~7 ms of the frame) without rebuilding.
static bool g_cam_readback = false;
// The verbose per-TAA-hit cbuffer dump also stalls the pipeline. Off by default so it does
// not pollute the timings.
static bool g_taa_dump = false;

static bool g_enable_sr = true;

// S3b: Binaries (game folder) noscupgrade.txt, read once in DllMain before the swapchain is
// created. 1 leaves the game's back buffer format and colour space alone (no RGBA16F, no
// SetColorSpace1), so the composite replacement must behave like the engine pass through and
// write linear values (the game's own RTV encodes them). Missing file = 0, i.e. the product
// behaviour is untouched.
static volatile LONG g_no_swapchain_upgrade = 0;

// HDR/upscale diagnostics: every early-out of RunFinalUpscale is counted so a single
// ReShade.log line per ~4 s says whether the upscaler is alive and, if not, why.
static volatile LONG g_up_calls = 0;
static volatile LONG g_up_drawn = 0;
static volatile LONG g_up_no_capture = 0;
static volatile LONG g_up_cooldown = 0;
static volatile LONG g_up_no_rtv = 0;
static volatile LONG g_up_size = 0;
static volatile LONG g_up_size_tol = 0;   // 86: composite size within the 2 px tolerance
static volatile LONG g_up_settings = 0;
static volatile LONG g_up_draw_fail = 0;
// Debug: jitter_on.txt mode 0 = off, 1 = real sub-pixel offset, 2 = go through the same
// viewport writes but with a zero offset (isolates "the offset value" from "touching the viewport").
static bool g_jitter_force_zero = false;
// Third jitter carrier: the camera matrix (matjit mode 8) instead of the viewport. The
// viewport route depends on the rasterizer's 1/16 px snapping and on every pass rebuilding
// its viewport from it; the matrix is what the projection is actually derived from, so a
// shift there reaches every camera driven draw exactly once. jitter_on.txt value 3 turns
// this on (1 = viewport, 2 = jitter off with DLSS still running).
static bool g_jitter_via_matrix = true;
// Amplitude multiplier for the jitter, from the third field of jitsign.txt (default 1).
static float g_jitter_scale = 1.0f;
// Fourth field: a factor applied to the jitter value handed to DLSS only, leaving the geometry at
// the unscaled offset. Both sides have to agree on the same pixels; if the picture gets softer
// with jitter even though it does not slide, the two disagree by a constant factor and this is the
// knob that finds it (0.5, 1, 2, ... / negative flips the sign).
static float g_dlss_jitter_factor = 1.0f;
// Fifth field of jitsign.txt: freeze the jitter on one Halton index (0 = free-run). A constant
// offset is the only way to measure "does DLSS compensate the jitter" without the per frame
// noise: the upscaled image of a static scene must not move at all when the jitter is constant.
static int g_jitter_hold = 0;
// True when mode 44 was implied by jitter_on.txt rather than picked in matjit.txt, so turning
// the jitter off again restores "no camera patch" instead of leaving the picture shifted.
static bool g_matjit_mode_auto = false;
// Sixth field of jitsign.txt: a separate factor for the vertical axis (default: same as the
// horizontal one). The two axes disagreeing by sign is the classic "one axis is compensated,
// the other is doubled" failure, and a single scalar cannot express it.
static float g_dlss_jitter_factor_y = -1.0f;
// Alive-experiments knob (2026-11-28, 43): factor applied to the jitter the *motion vector*
// shader subtracts (LumaGameData.JitterPx). The shader's depth reprojection is supposed to
// cancel the jitter by itself, so this factor being 1 is not obviously right; 0 removes the
// correction, negative flips it. Read from Binaries/mvjit.txt so it can be swept without a
// restart (the shader cannot read files, but the cbuffer it reads can carry the factor).
static float g_mv_jitter_factor = 0.0f;

constexpr float HaltonSeq(uint32_t index, uint32_t base)
{
   float result = 0.0f;
   float fraction = 1.0f / (float)base;
   while (index > 0)
   {
      result += (float)(index % base) * fraction;
      index /= base;
      fraction /= (float)base;
   }
   return result;
}

// Always-on logging into ReShade.log (development builds additionally write their own
// trace file, but release builds need at least the failure reasons to be visible).
static void SrLog(int id, const char* fmt, ...)
{
   static bool logged[8] = {};
   if (id < 0 || id >= 8 || logged[id])
      return;
   logged[id] = true;

   char buffer[512];
   va_list args;
   va_start(args, fmt);
   vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, fmt, args);
   va_end(args);
   reshade::log::message(reshade::log::level::info, buffer);
}

// Adopts a reference we already own (Get* returns +1) without adding another one.
template <typename T>
static com_ptr<T> AdoptComPtr(T* object)
{
   return com_ptr<T>(object, true);
}

// HDR10 color space guard: the game resets the swapchain color space to G22_NONE_P709 right
// after CreateSwapChainForHwnd (0x1402EF297) when its own HDR option is off. Re-assert PQ/BT.2020
// (or G22 in SDR mode) and HDR10 metadata before presenting whenever it drifts or after init.
static void EnforceHdr10SwapchainState(DeviceData& device_data, reshade::api::swapchain* swapchain, bool force_apply)
{
   if (swapchain_format_upgrade_type != TextureFormatUpgradesType::AllowedEnabled ||
       swapchain_upgrade_type != SwapchainUpgradeType::HDR10)
      return;
   if (swapchain == nullptr)
   {
      if (device_data.swapchains.empty())
         return;
      swapchain = *device_data.swapchains.begin();
   }

   const bool want_hdr10 = hdr_enabled_display && cb_luma_global_settings.DisplayMode != DisplayModeType::SDR;
   const DXGI_COLOR_SPACE_TYPE want_dxgi = want_hdr10
      ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
      : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
   const reshade::api::color_space want_rs = want_hdr10
      ? reshade::api::color_space::hdr10_st2084
      : reshade::api::color_space::srgb_nonlinear;

   static float s_last_paper = -1.f;
   static float s_last_peak = -1.f;
   const bool meta_changed = s_hdr_paper_white != s_last_paper || s_hdr_peak_white != s_last_peak;
   const LONG countdown = InterlockedCompareExchange(&g_hdr10_sc_enforce_countdown, 0, 0);
   bool cs_mismatch = false;
   if (swapchain != nullptr)
      cs_mismatch = swapchain->get_color_space() != want_rs;
   const bool enforce_cs = force_apply || countdown > 0 || cs_mismatch;
   if (!enforce_cs && !meta_changed)
      return;
   if (countdown > 0)
      InterlockedDecrement(&g_hdr10_sc_enforce_countdown);

   IDXGISwapChain* native_swapchain = swapchain != nullptr ? (IDXGISwapChain*)swapchain->get_native() : nullptr;
   if (native_swapchain == nullptr)
      return;
   com_ptr<IDXGISwapChain3> swapchain3;
   HRESULT hr_cs = S_OK;
   if (FAILED(native_swapchain->QueryInterface(&swapchain3)) || swapchain3.get() == nullptr)
      return;

   bool did_set_cs = false;
   if (enforce_cs)
   {
      hr_cs = swapchain3->SetColorSpace1(want_dxgi);
      if (SUCCEEDED(hr_cs))
      {
         constexpr GUID kSkidCs = { 0x18b57e4, 0x1493, 0x4953, { 0xad, 0xf2, 0xde, 0x6d, 0x99, 0xcc, 0x5, 0xe5 } };
         swapchain3->SetPrivateData(kSkidCs, sizeof(want_dxgi), &want_dxgi);
         did_set_cs = true;
         if (g_main_effect_runtime != nullptr)
            g_main_effect_runtime->set_color_space(want_rs);
      }
   }

   HRESULT meta_hr = S_OK;
   if (want_hdr10 && (enforce_cs || meta_changed))
   {
      com_ptr<IDXGISwapChain4> swapchain4;
      meta_hr = native_swapchain->QueryInterface(&swapchain4);
      if (SUCCEEDED(meta_hr) && swapchain4.get() != nullptr)
      {
         DXGI_HDR_METADATA_HDR10 meta = {};
         // Standard BT.2020 primaries and D65 white point (units of 1/50000).
         meta.RedPrimary[0] = 35400;   meta.RedPrimary[1] = 14600;
         meta.GreenPrimary[0] = 8500;  meta.GreenPrimary[1] = 39850;
         meta.BluePrimary[0] = 6550;   meta.BluePrimary[1] = 2300;
         meta.WhitePoint[0] = 15635;   meta.WhitePoint[1] = 16450;
         float peak_clamped = s_hdr_peak_white;
         if (peak_clamped < 400.f) peak_clamped = 400.f;
         if (peak_clamped > 10000.f) peak_clamped = 10000.f;
         meta.MaxMasteringLuminance = (UINT)peak_clamped; // units of 1 nit
         meta.MinMasteringLuminance = 10;                 // units of 0.0001 nit => 0.001 nit
         float peak_meta = s_hdr_peak_white > 0.f ? s_hdr_peak_white : 0.f;
         if (peak_meta > 65535.f) peak_meta = 65535.f;
         float paper_meta = s_hdr_paper_white > 0.f ? s_hdr_paper_white : 0.f;
         if (paper_meta > 65535.f) paper_meta = 65535.f;
         meta.MaxContentLightLevel = (UINT16)peak_meta;      // units of 1 nit
         meta.MaxFrameAverageLightLevel = (UINT16)paper_meta; // units of 1 nit
         meta_hr = swapchain4->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(meta), &meta);
      }
      else
         meta_hr = E_NOINTERFACE;
   }
   s_last_paper = s_hdr_paper_white;
   s_last_peak = s_hdr_peak_white;

}


struct DigimonSTTSGameDeviceData final : public GameDeviceData
{
   bool has_drawn_tonemap = false;

   // Super resolution state
   com_ptr<ID3D11ShaderResourceView> depth_srv;  // R32_FLOAT view over the TAA depth output
   ID3D11Resource* depth_srv_owner = nullptr;
   bool sr_failure_logged = false;

   // Stage 2 "upscale at the end" state: the TAA pass is the last place that knows the
   // depth and motion vectors, so they are mirrored here and consumed by the final
   // 1600x900 -> 2560x1440 composite pass.
   struct UpscaleState
   {
      com_ptr<ID3D11Texture2D> depth_copy;
      com_ptr<ID3D11Texture2D> mv_copy;
      com_ptr<ID3D11Texture2D> upscale_out;
      com_ptr<ID3D11ShaderResourceView> upscale_srv;
      ID3D11Resource* upscale_srv_owner = nullptr;

      // Camera history kept entirely on the GPU: the TAA pass' constant buffer segment is
      // copied into this buffer right after its draw, and next frame's shader reads it as
      // the previous camera. Replaces a blocking GPU -> CPU readback that cost ~4 ms.
      com_ptr<ID3D11Buffer> cam_persist;
      com_ptr<ID3D11ShaderResourceView> cam_persist_srv;
      bool cam_ready = false;
      UINT scene_w = 0;
      UINT scene_h = 0;
      bool captured = false;
      bool logged = false;

      // DIAG (HDR): the target the replacement composite PS writes into (the upgraded
      // back buffer), kept so OnPresent can mirror it back and log what really landed there.
      com_ptr<ID3D11Texture2D> composite_target;
      com_ptr<ID3D11Texture2D> composite_readback;

      // Display parameters for the replacement composite shader. The Luma settings cbuffer
      // (b13) reads as zero at that draw, so the numbers travel in a 2x1 texture bound at
      // t1 instead (the engine's own composite shader only ever used t0).
      com_ptr<ID3D11Texture2D> composite_params;
      com_ptr<ID3D11ShaderResourceView> composite_params_srv;

      // Pre-linearized composite source (R16G16B16A16_FLOAT) + UAV + lazily compiled CS.
      com_ptr<ID3D11Texture2D> linear_in;
      com_ptr<ID3D11UnorderedAccessView> linear_in_uav;
      ID3D11Texture2D* linear_in_uav_owner = nullptr;
      com_ptr<ID3D11ComputeShader> linearize_cs;
      bool linearize_cs_failed = false;

      // Fallback depth + camera capture for maps/cutscenes that skip TAA (0xC80536B1).
      // Captures full-res linear depth and camera cb0 from 0xA7BA72E0 (plus near/far from
      // 0x60F2C502) and synthesizes camera-only MVs + normalized inverted depth via CS.
      com_ptr<ID3D11Texture2D> fallback_depth_raw;
      com_ptr<ID3D11ShaderResourceView> fallback_depth_srv;
      ID3D11Texture2D* fallback_depth_srv_owner = nullptr;
      com_ptr<ID3D11Buffer> fallback_cam_curr;
      com_ptr<ID3D11ShaderResourceView> fallback_cam_curr_srv;
      com_ptr<ID3D11Buffer> fallback_cam_prev;
      com_ptr<ID3D11ShaderResourceView> fallback_cam_prev_srv;
      com_ptr<ID3D11Buffer> fallback_cb;
      com_ptr<ID3D11ComputeShader> fallback_mv_cs;
      bool fallback_mv_cs_failed = false;
      com_ptr<ID3D11UnorderedAccessView> mv_copy_uav;
      ID3D11Texture2D* mv_copy_uav_owner = nullptr;
      com_ptr<ID3D11UnorderedAccessView> depth_copy_uav;
      ID3D11Texture2D* depth_copy_uav_owner = nullptr;
      UINT fallback_w = 0;
      UINT fallback_h = 0;
      bool fallback_depth_ready = false;
      bool fallback_cam_prev_ready = false;
      LONG last_taa_frame = -1000;
      float fallback_near = 0.2f;
      float fallback_far = 100000.0f;
   };
   UpscaleState upscale;

   // Camera state, needed to build camera motion vectors
   struct CameraState
   {
      float right[4] = {};
      float up[4] = {};
      float front[4] = {};
      float pos[4] = {};
      bool valid = false;
   };
   CameraState cam_current;
   CameraState cam_previous;

   // Jitter injection state
   bool vp_offset_applied = false;
   bool jitter_used_this_frame = false;
   D3D11_VIEWPORT vp_original = {};
   D3D11_VIEWPORT vp_jittered = {};
   float jitter_px[2] = { 0.f, 0.f };
   uint32_t jitter_frame = 0;
};

class DigimonSTTSGame final : public Game // Go view "Source/Core/includes/game.h" for all the overridable virtual functions
{
   // Optional helper to hide ugly casts
   static DigimonSTTSGameDeviceData& GetGameDeviceData(DeviceData& device_data)
   {
      return *static_cast<DigimonSTTSGameDeviceData*>(device_data.game);
   }

public:
   // You can define any data to initialize once here
   void OnInit(bool async) override
   {
      // You can add shader defines that will end up in the advanced settings for users to modify here.
      // These will be defined in the shaders, so they can be used to do static branches in them.
      // Ideally they should also be defined in the game's Settings.hlsl file.
      std::vector<ShaderDefineData> game_shader_defines_data = {
         {"TONEMAP_TYPE", /*default value*/ '1', true, false, /*tooltip*/ "0 - Vanilla SDR\n1 - Luma HDR (Vanilla+)", /*max value*/ 1},
      };
      shader_defines_data.append_range(game_shader_defines_data);
      assert(shader_defines_data.size() < MAX_SHADER_DEFINES); // Make sure there's room for at least one extra custom define to add for development (this isn't really relevant outside of development)

      // Define these according to the game's original technical details and the mod's implementation (see their declarations for more).
      // HDR: the engine's final composite is an identity at its default settings, so what Luma
      // receives is the raw linear scene colour (mid grey 0.18), not a gamma encoded image.
      // Declaring post processing as linear lets the display composition apply the paper white
      // scale instead of trying to "linearise" it a second time.
      GetShaderDefineData(POST_PROCESS_SPACE_TYPE_HASH).SetDefaultValue('1'); // What space are the colors in? Was the swapchain linear (sRGB texture format)? Did we change post processing to store in linear space?
      GetShaderDefineData(EARLY_DISPLAY_ENCODING_HASH).SetDefaultValue('0'); // Whether we do gamma correction and paper white scaling during post processing or we delay them until the final display composition pass
      // Must match GAMMA_CORRECTION_TYPE, otherwise the composition applies an sRGB<->2.2
      // "correction" to an image that was never gamma encoded.
      GetShaderDefineData(VANILLA_ENCODING_TYPE_HASH).SetDefaultValue('1'); // What SDR transfer curve was the game using?
      // Keep Luma's display composition OFF: enabling it (gamut mapping was the only flag that
      // could trigger it here) crashes this game inside std::_Uninitialized_move<PendingCbCopy>
      // during a save load (addon+0x66E27, 2026-11-06). The paper white scale and the SDR/HDR
      // output encoding are done by our own composite shader instead.
      GetShaderDefineData(GAMUT_MAPPING_TYPE_HASH).SetDefaultValue('0');
      GetShaderDefineData(GAMMA_CORRECTION_TYPE_HASH).SetDefaultValue('1'); // What SDR transfer curve to we want to emulate? This is relevant even if we work in linear space, as there can be a gamma mismatch on it
      GetShaderDefineData(UI_DRAW_TYPE_HASH).SetDefaultValue('0'); // How does the UI draw in?

      // Customize the cbuffers indexes here. They should be between 0 and 13 ("D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT - 1"),
      // set them to invalid values (e.g. -1) to not set them (they won't be uploaded to the GPU, and thus not usable in shaders). All their values need to be different if they are valid.
      // These will be automatically sent to the GPU for every shader pass the mod overrides.
      luma_settings_cbuffer_index = 13;
      luma_data_cbuffer_index = 12; // Needed for debugging textures and having custom per pass data (including handling the final pass properly).
      luma_ui_cbuffer_index = -1; // Optional, see "UI_DRAW_TYPE" (this is for type 1)

      // Init the game settings here, you could also load them from ini in "LoadConfigs()".
      // These can be defined in a header shared between shaders and c++, and are sent to the GPU every time they change.
      //
      // It should be in "Shaders/Game/Includes/GameCBuffers.hlsl".
      //
      // To include it, the easiest way is adding as Forced Include within the Project Properties.
      // C/C++ -> All Options -> Forced Include File --> "../../../Shaders/$(ProjectName)/Includes/GameCBuffers.hlsl;" (w/o quotation marks)
      //
      // Otherwise, manually add it to the project files and include that at the top (before anything else, as the game cb settings struct needs to be defined),
      // or make a copy of it in c++ (making sure it's mirrored to hlsl), and define "LUMA_GAME_CB_STRUCTS" to avoid it being re-defined.
      //
      // Set "device_data.cb_luma_global_settings_dirty" to true if you changed values and need a re-upload to the GPU before OnPresent() (i.e. during OnDrawOrDispatch()).
      default_luma_global_game_settings.GameSetting01 = cb_luma_global_settings.GameSettings.GameSetting01 = 0.5f;
      default_luma_global_game_settings.GameSetting02 = cb_luma_global_settings.GameSettings.GameSetting02 = 33;

#if DEVELOPMENT
      // NOTE: registering addon_event::create_resource and walking its stack crashes this
      // game (it dies right after device init), so the resource probe was dropped. The
      // internal render size is driven by "resolution_type" in graphic_setting_data.ini.
      // Forcing the swapchain to the desktop size while the engine renders at the
      // resolution_type size results in a black screen (the engine's present path breaks),
      // so this stays off. Kept for reference only.
      // reshade::register_event<reshade::addon_event::create_swapchain>(&ProbeCreateSwapchain);

      {
         FILE* mode_file = nullptr;
         if (SwitchOpen(&mode_file, "probe_mode.txt", "r"))
         {
            if (fscanf_s(mode_file, "%d", &g_probe_mode) != 1)
               g_probe_mode = 0;
            fclose(mode_file);
         }
         // create_swapchain is safe to register here (unlike create_resource); it lets us
         // test whether the engine tolerates a swapchain bigger than its internal resolution.
         reshade::register_event<reshade::addon_event::create_swapchain>(&ProbeCreateSwapchain);

      }
#endif
   }

   static void ApplyJitSignString(const char* str)
   {
      if (str == nullptr || *str == '\0')
         return;
      int sx = 1;
      int sy = 1;
      int scale = 1;
      float dlss_factor = 1.0f;
      int hold = 0;
      float dlss_factor_y = 1.0f;
      const int got_sign = sscanf_s(str, "%d %d %d %f %d %f",
         &sx, &sy, &scale, &dlss_factor, &hold, &dlss_factor_y);
      if (got_sign >= 1)
      {
         g_ref_sign[0] = (sx < 0) ? -1.0f : 1.0f;
         g_ref_sign[1] = (got_sign >= 2 && sy < 0) ? -1.0f : 1.0f;
         // 128, not 32: the held Halton index 3 only gives jx=0.25, so reproducing the
         // 16 *rendered* pixel ghost test needs scale 64. Anything above 128 is clamped and
         // reported, because a silently ignored amplitude looks exactly like a broken patch.
         g_jitter_scale = (got_sign >= 3 && scale > 0 && scale <= 128) ? (float)scale : 1.0f;
         if (got_sign >= 3 && (scale < 1 || scale > 128))
            StickyLog("[Luma] SR: jitsign scale=%d out of range, using %.0f", scale, g_jitter_scale);
         g_dlss_jitter_factor = (got_sign >= 4) ? dlss_factor : 1.0f;
         // 43: the vertical axis needs the opposite sign (measured: 6 frame bursts at a
         // static camera, median edge_std 2.24 vs 3.27, flat_std back to the no jitter
         // 0.13, sharpness unchanged). Same physical offset, so this is a convention flip
         // on the DLSS side only; the geometry patch keeps its own sign.
         g_dlss_jitter_factor_y = (got_sign >= 6) ? dlss_factor_y : -g_dlss_jitter_factor;
         // Fifth field: hold the sequence at one index (constant offset).
         g_jitter_hold = (got_sign >= 5 && hold > 0 && hold < 64) ? hold : 0;
      }
   }

   static void ApplyMatJitString(const char* str)
   {
      if (str == nullptr || *str == '\0')
         return;
      int mode = 0;
      float px = 1.0f;
      float py = 0.0f;
      int slot_field = -1;
      const int got = sscanf_s(str, "%d %f %f %d", &mode, &px, &py, &slot_field);
      if (got >= 1)
      {
         // While the matrix carries the DLSS jitter, the file must not fight it for
         // the mode and the pixel offset.
         if (!g_jitter_via_matrix)
         {
            g_matjit_px[0] = px;
            g_matjit_px[1] = (got >= 3) ? py : 0.0f;
         }
         // 25 = slot/window probe, 26/27 = patch slot 1 / slot 0 only, 28 = patch at the
         // offset the window scan finds, 33-35 = the structural camera detector.
         // 39/41 are 38 with a different shift convention; 43 is the combination the mode
         // 42 dump called for (the block is v*M, so the offset goes into the column and
         // only the visible pass is written); 44 widens 43 to every heavy pass. All of
         // those flags live in one helper now, shared with the release reader, which used
         // to skip them entirely and therefore could never write a correct shift.
         g_p42_idx = ((mode == 42 || mode == 43) && got >= 4 && slot_field >= 0 && slot_field < 8) ? slot_field : -1;
         // Same field, honoured by the mode 40 report as well: "40 0 0 3" selects pass 3.
         g_p42_want_idx = (got >= 4 && slot_field >= 0 && slot_field < 8) ? slot_field : -1;
         g_matjit_mode_auto = false;
         // A fourth field pins the patch to one slot ("28 16 0 0"). Mode 40/42/43/44/45/46
         // use it as a pass index instead, so the bind learning must keep every slot.
         // Keyed on the mode as written, not on the folded 38.
         g_matjit_slot_filter = (mode == 40 || mode == 42 || mode == 43 || mode == 44 ||
            mode == 45 || mode == 46) ? -1
            : (got >= 4) ? ((slot_field < 0 || slot_field >= kSlotProbeMax) ? -1 : slot_field)
                         : ((mode == 26) ? 1 : (mode == 27) ? 0 : -1);
         // Also sets g_patch_every_map, i.e. "write on every map of the frame" for the modes
         // that need it (the pool is mapped thousands of times and a later upload overwrites
         // an earlier patch).
         ApplyMatJitModeSettings(mode);
      }
   }

   static void ApplyLegacySrSwitchOverrides()
   {
      // Highest priority layer: existing legacy .txt switch files override the compiled
      // defaults and [Luma SR]. Missing files change nothing.
      FILE* toggle = nullptr;
      if (SwitchOpen(&toggle, "jitter_on.txt", "r"))
      {
         int value = 1;
         if (fscanf_s(toggle, "%d", &value) == 1)
         {
            g_inject_jitter = (value != 0);
            g_jitter_force_zero = (value == 2);
            g_jitter_via_matrix = (value == 3);   // 3 = jitter through the camera matrix
         }
         fclose(toggle);
      }

      FILE* sign_toggle = nullptr;
      if (SwitchOpen(&sign_toggle, "jitsign.txt", "r"))
      {
         char text[128] = {};
         if (fgets(text, sizeof(text), sign_toggle) != nullptr)
            ApplyJitSignString(text);
         fclose(sign_toggle);
      }

      // 43: factor of the MV-side jitter correction, so the three shader variants can be
      // compared in one session without rebuilding the .cso.
      FILE* mv_toggle = nullptr;
      if (SwitchOpen(&mv_toggle, "mvjit.txt", "r"))
      {
         float factor = 1.0f;
         if (fscanf_s(mv_toggle, "%f", &factor) == 1 && factor >= -4.0f && factor <= 4.0f)
            g_mv_jitter_factor = factor;
         fclose(mv_toggle);
      }

      // 44: the sticky delivery is an experiment, not the product path. 0 (default) leaves the
      // per frame content match in charge; 1 uses the identified block as the reference matrix
      // instead of the readback (see StickyRefreshReference); 2 delivers from the hit table
      // (47), i.e. the sweep only runs while the table is being built. Values above 2 clamp to 2.
      FILE* sticky_toggle = nullptr;
      if (SwitchOpen(&sticky_toggle, "jitsticky.txt", "r"))
      {
         int value = 0;
         if (fscanf_s(sticky_toggle, "%d", &value) == 1)
            g_sticky_enable = (value >= 2) ? 2 : ((value == 1) ? 1 : 0);
         fclose(sticky_toggle);
      }

      // 44: camera motion gate. 0 = automatic (default), 1 = always jitter, 2 = never.
      FILE* motion_toggle = nullptr;
      if (SwitchOpen(&motion_toggle, "jitmotion.txt", "r"))
      {
         int value = 0;
         if (fscanf_s(motion_toggle, "%d", &value) == 1 && value >= 0 && value <= 2)
            g_sticky_motion_mode = value;
         fclose(motion_toggle);
      }

      // 73: tabgate.txt experiment switch (see g_tab_gate). Missing file restores the
      // baseline resolved from [Luma SR] (not a hardcoded value).
      {
         LONG gate_value = s_sr_cfg.tab_gate;
         FILE* gate_toggle = nullptr;
         if (SwitchOpen(&gate_toggle, "tabgate.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(gate_toggle, "%d", &value) == 1 && value >= 0 && value <= 2)
               gate_value = value;
            fclose(gate_toggle);
         }
         InterlockedExchange(&g_tab_gate, gate_value);
      }

      // 78: groupall.txt (see g_group_all). Missing file restores the [Luma SR] baseline.
      {
         LONG group_value = s_sr_cfg.group_all;
         FILE* group_toggle = nullptr;
         if (SwitchOpen(&group_toggle, "groupall.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(group_toggle, "%d", &value) == 1 && value >= 0 && value <= 1)
               group_value = value;
            fclose(group_toggle);
         }
         InterlockedExchange(&g_group_all, group_value);
      }

      // 67: the delivery's identity tolerance, in percent (0.1 = 1e-3).
      FILE* refeps_toggle = nullptr;
      if (SwitchOpen(&refeps_toggle, "refeps.txt", "r"))
      {
         float pct = 0.1f;
         if (fscanf_s(refeps_toggle, "%f", &pct) == 1 && pct >= 0.0f)
         {
            if (pct > 100.0f)
               pct = 100.0f;
            InterlockedExchange(&g_ref_match_x1e6, (LONG)(pct * 10000.0f + 0.5f));
         }
         fclose(refeps_toggle);
      }

      // 66: jump threshold for the reference adoption, in percent.
      FILE* jump_toggle = nullptr;
      if (SwitchOpen(&jump_toggle, "refjump.txt", "r"))
      {
         float pct = 2.0f;
         if (fscanf_s(jump_toggle, "%f", &pct) == 1 && pct >= 0.0f)
         {
            if (pct > 100.0f)
               pct = 100.0f;
            InterlockedExchange(&g_jit_ref_jump_x1e4, (LONG)(pct * 100.0f + 0.5f));
         }
         fclose(jump_toggle);
      }

      FILE* mat_toggle = nullptr;
      if (SwitchOpen(&mat_toggle, "matjit.txt", "r"))
      {
         char text[128] = {};
         if (fgets(text, sizeof(text), mat_toggle) != nullptr)
            ApplyMatJitString(text);
         fclose(mat_toggle);
      }

      FILE* sr_toggle = nullptr;
      if (SwitchOpen(&sr_toggle, "sr_on.txt", "r"))
      {
         int value = 1;
         if (fscanf_s(sr_toggle, "%d", &value) == 1)
            g_enable_sr = (value != 0);
         fclose(sr_toggle);
      }
   }

   static void LoadLumaSrConfig()
   {
      int int_value = 0;
      if (ReadIniInt("EnableSR", int_value))
         g_enable_sr = (int_value != 0);

      if (ReadIniInt("JitterMode", int_value) && int_value >= 0 && int_value <= 3)
      {
         g_inject_jitter = (int_value != 0);
         g_jitter_force_zero = (int_value == 2);
         g_jitter_via_matrix = (int_value == 3);
      }

      char text[128] = {};
      if (ReadIniString("JitSign", text, sizeof(text)))
         ApplyJitSignString(text);

      float float_value = 0.0f;
      if (ReadIniFloat("MvJit", float_value) && float_value >= -4.0f && float_value <= 4.0f)
         g_mv_jitter_factor = float_value;

      if (ReadIniInt("JitSticky", int_value))
         g_sticky_enable = (int_value >= 2) ? 2 : ((int_value == 1) ? 1 : 0);

      if (ReadIniInt("JitMotion", int_value) && int_value >= 0 && int_value <= 2)
         g_sticky_motion_mode = int_value;

      if (ReadIniInt("TabGate", int_value) && int_value >= 0 && int_value <= 2)
         g_tab_gate = int_value;

      if (ReadIniInt("GroupAll", int_value) && int_value >= 0 && int_value <= 1)
         g_group_all = int_value;

      if (ReadIniFloat("RefEps", float_value) && float_value >= 0.0f)
      {
         if (float_value > 100.0f)
            float_value = 100.0f;
         g_ref_match_x1e6 = (LONG)(float_value * 10000.0f + 0.5f);
      }

      if (ReadIniFloat("RefJump", float_value) && float_value >= 0.0f)
      {
         if (float_value > 100.0f)
            float_value = 100.0f;
         g_jit_ref_jump_x1e4 = (LONG)(float_value * 100.0f + 0.5f);
      }

      if (ReadIniString("MatJit", text, sizeof(text)))
         ApplyMatJitString(text);
      else if (g_jitter_via_matrix)
      {
         ApplyMatJitModeSettings(44);
         g_matjit_mode_auto = true;
      }
      else
      {
         InterlockedExchange(&g_matjit_mode, 0);
         g_matjit_mode_auto = false;
      }

      s_sr_cfg.tab_gate = g_tab_gate;
      s_sr_cfg.group_all = g_group_all;

      // Highest priority layer: existing legacy .txt switches still override the ini.
      ApplyLegacySrSwitchOverrides();

      const int jit_mode = g_jitter_via_matrix ? 3 : (g_jitter_force_zero ? 2 : (g_inject_jitter ? 1 : 0));
      char summary[256];
      sprintf_s(summary,
         "[Luma] SR: config scale=%.4f sr=%d jit=%d matmode=%ld auto=%d sticky=%ld motion=%ld mvjit=%.2f tabgate=%ld groupall=%ld eps=%ld jp=%ld",
         (double)s_view_scale, g_enable_sr ? 1 : 0, jit_mode, (long)g_matjit_mode,
         g_matjit_mode_auto ? 1 : 0, (long)g_sticky_enable, (long)g_sticky_motion_mode,
         (double)g_mv_jitter_factor, (long)g_tab_gate, (long)g_group_all,
         (long)g_ref_match_x1e6, (long)g_jit_ref_jump_x1e4);
      reshade::log::message(reshade::log::level::info, summary);
   }

   // Called right after the addon is registered with ReShade and before the core
   // registers its own events, which is the only safe moment to add one of our own
   // (registering during device creation or present dispatch crashes this game).
   void OnLoad(std::filesystem::path& file_path, bool failed) override
   {
      // Stage 2: intercept the frame graph build so the passes can render below the
      // swapchain size. Installed here because this is the only safe registration
      // point for this game (see the notes above OnLoad's callers). Needed in release too.
      InstallViewSizeHook();
      LoadLumaSrConfig();
      // Dev automation only: turns itself off when "sr_input.txt" is absent.
      sr_input::Install();
      // The camera patch ships in release too: Map/Unmap are the only way to reach the bytes
      // the scene VS actually reads (A2/A4), so both builds need these two.
      reshade::register_event<reshade::addon_event::map_buffer_region>(&ProbeMapBufferRegion);
      reshade::register_event<reshade::addon_event::unmap_buffer_region>(&ProbeUnmapBufferRegion);
#if DEVELOPMENT
      // Crash breadcrumbs are development only: they log to dllmain_trace.txt, which never
      // ships in the release build.
      InstallDiagExceptionLogger();
#endif
#if DEVELOPMENT
      // Plan A probe: log the per pass view size and drive the frame pass dump.
      InstallPassSizeHook();
      // 30 task 3.1: capture the startup callers of the composer apply function.
      InstallComposerApplyHook();
      reshade::register_event<reshade::addon_event::update_buffer_region>(&ProbeUpdateBufferRegion);
      DiagLogF("CBUPD: buffer upload probes registered");
      FILE* mode_file = nullptr;
      if (SwitchOpen(&mode_file, "probe_mode.txt", "r"))
      {
         if (fscanf_s(mode_file, "%d", &g_probe_mode) != 1)
            g_probe_mode = 0;
         fclose(mode_file);
      }
      if (g_probe_mode == 3)
      {
         reshade::register_event<reshade::addon_event::present>(&ProbeOnPresent);
         DiagLogF("PROBE: present handler registered in OnLoad (registration smoke test)");
      }
      else if (g_probe_mode == 4)
      {
         reshade::register_event<reshade::addon_event::init_resource>(&ProbeInitResource);
         DiagLogF("PROBE: init_resource handler registered in OnLoad");
      }
      else if (g_probe_mode > 0)
      {
         reshade::register_event<reshade::addon_event::create_resource>(&ProbeCreateResource);
         DiagLogF("PROBE: create_resource handler registered in OnLoad (mode %d)", g_probe_mode);
      }
#endif
   }

   // This needs to be overridden with your own "GameDeviceData" sub-class (destruction is automatically handled)
   void OnCreateDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      device_data.game = new DigimonSTTSGameDeviceData;
   }

   void OnInitDevice(ID3D11Device* native_device, DeviceData& device_data) override
   {
      // RC-M2: seed the sampler mip LOD bias for the current render scale (sr_rate.txt is read
      // in OnLoad, before the device is created); OnPresent keeps it in sync afterwards.
      const bool sr_active = (device_data.sr_type != SR::Type::None) && (s_view_scale > 0.05f) && (s_view_scale < 0.99f);
      device_data.texture_mip_lod_bias_offset = sr_active ? ComputeConservativeSrMipLodBias(s_view_scale) : 0.0f;
   }

   void OnInitSwapchain(reshade::api::swapchain*) override
   {
      if (swapchain_format_upgrade_type == TextureFormatUpgradesType::AllowedEnabled &&
          swapchain_upgrade_type == SwapchainUpgradeType::HDR10)
         InterlockedExchange(&g_hdr10_sc_enforce_countdown, 8);
   }

   // Sends the previous frame's camera to the TAA replacement shader through Luma's
   // per pass cbuffer (the shader reads "current" from the engine's own b0).
   void UpdateLumaInstanceDataCB(CB::LumaInstanceDataPadded& data, CommandListData& cmd_list_data, DeviceData& device_data) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);
      const auto& cam = game_device_data.cam_previous;

      data.GameData.PrevCamRight = { cam.right[0], cam.right[1], cam.right[2], cam.right[3] };
      data.GameData.PrevCamUp = { cam.up[0], cam.up[1], cam.up[2], cam.up[3] };
      data.GameData.PrevCamFront = { cam.front[0], cam.front[1], cam.front[2], cam.front[3] };
      data.GameData.PrevCamPos = { cam.pos[0], cam.pos[1], cam.pos[2], cam.pos[3] };
      data.GameData.OutputSize = { device_data.output_resolution.x, device_data.output_resolution.y };
      // DLSS convention (+x right, +y up), render pixels. The motion vectors reconstruct the
      // world from the depth of the jittered render, so they carry the jitter as if it were
      // camera motion; the shader subtracts this again to avoid compensating it twice.
      const LONG cur_frame = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
      if (JitterForcedOff() ||
          (g_jitter_via_matrix && InterlockedCompareExchange(&g_frame_geom_jit_writes[(uint32_t)cur_frame & 15u], 0, 0) == 0))
         data.GameData.JitterPx = { 0.0f, 0.0f };
      else
      {
         float jx = game_device_data.jitter_px[0];
         float jy = game_device_data.jitter_px[1];
         float fjx = 0.0f, fjy = 0.0f;
         if (GetFrameJitterPx((uint32_t)cur_frame, fjx, fjy))
         {
            jx = fjx;
            jy = fjy;
         }
         data.GameData.JitterPx = { jx * g_mv_jitter_factor,
                                    jy * g_mv_jitter_factor };
      }
      const float mv_w = (game_device_data.upscale.scene_w >= 32) ? (float)game_device_data.upscale.scene_w : device_data.render_resolution.x;
      const float mv_h = (game_device_data.upscale.scene_h >= 32) ? (float)game_device_data.upscale.scene_h : device_data.render_resolution.y;
      data.GameData.MvSize = { mv_w, mv_h };
      data.GameData.PrevCamValid = cam.valid ? 1.f : 0.f;
      // Pad0 doubles as "the GPU side camera history holds a usable previous frame", which
      // is the readback free path the shader prefers.
      data.GameData.Pad0 = game_device_data.upscale.cam_ready ? 1.f : 0.f;
   }

#if ENABLE_SR
   // Takes over the engine TAA pass with DLSS/FSR.
   // -------------------------------------------------------------------------
   // Stage 2: render below the swapchain size, upscale at the very end.
   //
   // 0x14029B970 (hooked in InstallViewSizeHook) makes the whole pass graph render at
   // 1707x960 while the window and the final composite stay at 2560x1440. The TAA pass is
   // the last one that knows the real depth and motion vectors, so they are mirrored here;
   // the composite pass (ps 0xC0858664, "1707x960 in -> 2560x1440 out") is then rewritten
   // so DLSS produces the full size picture and the engine's own blit just copies it 1:1.
   // -------------------------------------------------------------------------
   static bool EnsureTexture(ID3D11Device* device, com_ptr<ID3D11Texture2D>& texture,
                             DXGI_FORMAT format, UINT width, UINT height, UINT bind_flags)
   {
      if (texture.get() != nullptr)
      {
         D3D11_TEXTURE2D_DESC existing = {};
         texture->GetDesc(&existing);
         if (existing.Width == width && existing.Height == height && existing.Format == format &&
             (existing.BindFlags & bind_flags) == bind_flags)
            return true;
      }

      D3D11_TEXTURE2D_DESC desc = {};
      desc.Width = width;
      desc.Height = height;
      desc.MipLevels = 1;
      desc.ArraySize = 1;
      desc.Format = format;
      desc.SampleDesc.Count = 1;
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = bind_flags;
      texture.reset();
      return SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &texture));
   }

   // 1x1 RGBA32F holding the display parameters the replacement composite shader needs.
   // Returns false when it cannot be created; the shader then falls back to its defaults.
   static bool EnsureCompositeParams(ID3D11Device* device, DigimonSTTSGameDeviceData::UpscaleState& state)
   {
      // 2x1 now: pixel 0 carries display mode / paper white / peak white, pixel 1 the picture
      // parameters (contrast, gamma). EnsureTexture validates the size, so an older 1x1 texture
      // is replaced rather than silently reused, and the view follows it.
      ID3D11Texture2D* const previous = state.composite_params.get();
      if (!EnsureTexture(device, state.composite_params, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 1, D3D11_BIND_SHADER_RESOURCE))
         return false;
      if (state.composite_params.get() == previous && state.composite_params_srv.get() != nullptr)
         return true;

      D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
      srv_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
      srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
      srv_desc.Texture2D.MipLevels = 1;
      state.composite_params_srv.reset();
      if (FAILED(device->CreateShaderResourceView(state.composite_params.get(), &srv_desc, &state.composite_params_srv)))
         return false;
      return true;
   }

   // Updates the 2x1 RGBA32F display/picture parameter texture for Composite_0xC0858664 and returns its SRV.
   static ID3D11ShaderResourceView* UpdateAndGetCompositeParamsSRV(
      ID3D11Device* native_device, ID3D11DeviceContext* native_device_context,
      DigimonSTTSGameDeviceData::UpscaleState& state, bool input_already_linear)
   {
      if (!EnsureCompositeParams(native_device, state))
         return nullptr;
      // With noscupgrade.txt the back buffer is the game's own container (8 bit here, 10 bit
      // if the game ever asks for HDR10), so the paper white scale has no meaning: the
      // composite still outputs the final encoded image (SDR gamma 2.2 into the 8 bit back
      // buffer, just as it outputs HDR10 PQ / scRGB when the swapchain was upgraded).
      // tDisplay pixel 0 x: 0 = SDR (gamma 2.2 out, G22_NONE_P709), 1 = HDR10 BT.2020 PQ,
      // 2 = scRGB linear. SDR wins whenever the swapchain was not upgraded, the game/panel
      // is in SDR or the desktop is not in HDR.
      float composite_display_mode = 0.0f;
      if (!g_no_swapchain_upgrade && hdr_enabled_display &&
          cb_luma_global_settings.DisplayMode != DisplayModeType::SDR)
      {
         if (swapchain_upgrade_type == SwapchainUpgradeType::HDR10)
            composite_display_mode = 1.0f;
         else if (swapchain_upgrade_type == SwapchainUpgradeType::scRGB)
            composite_display_mode = 2.0f;
      }
      const float display_params[8] = {
         composite_display_mode,
         s_hdr_paper_white,
         s_hdr_peak_white,
         12345.f,
         s_hdr_contrast,
         s_hdr_gamma,
         (float)s_hdr_tonemap,
         input_already_linear ? 12346.f : 12345.f };
      native_device_context->UpdateSubresource(state.composite_params.get(), 0, nullptr, display_params, 0, 0);
#if DEVELOPMENT
      static bool params_logged = false;
      if (!params_logged)
      {
         params_logged = true;
         D3D11_TEXTURE2D_DESC params_desc = {};
         state.composite_params->GetDesc(&params_desc);
         DiagLogF("HDRPARAMS: %ux%u mode=%d paper=%.0f peak=%.0f contrast=%.3f gamma=%.3f",
            params_desc.Width, params_desc.Height, (int)display_params[0], display_params[1],
            display_params[2], display_params[4], display_params[5]);
      }
#endif
      return state.composite_params_srv.get();
   }

   // Helper to reset the p42/p40 RT selection state safely so the next frame re-promotes the real scene RT.
   static void ResetP42Selection()
   {
      while (InterlockedCompareExchange(&g_p40_rt_lock, 1, 0) != 0)
         YieldProcessor();
      g_p42_big_n = 0;
      g_p42_sel_n = 0;
      g_p40_hit_rt_n = 0;
      for (int r = 0; r < 8; ++r)
      {
         g_p40_hit_rt[r] = 0;
         g_p40_hit_rt_cnt[r] = 0;
         g_p40_hit_rt_dsv[r] = 0;
      }
      g_p40_warm_frames = 0;
      MemoryBarrier();
      InterlockedExchange(&g_p40_rt_lock, 0);
   }

   // Runs the engine's TAA pass (our replacement shader writes colour + MVs + depth) and
   // mirrors the two auxiliary targets, because the render target pool reuses them for the
   // ~150 passes that follow.
   // Copies the TAA pass' constant buffer segment into the persistent camera buffer, on the
   // GPU. No readback, no stall: the shader consumes it next frame through t2.
   static void CaptureCameraHistory(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, DigimonSTTSGameDeviceData::UpscaleState& state)
   {
      const UINT kCameraBytes = 4096;

      if (state.cam_persist.get() == nullptr)
      {
         D3D11_BUFFER_DESC buffer_desc = {};
         buffer_desc.ByteWidth = kCameraBytes;
         buffer_desc.Usage = D3D11_USAGE_DEFAULT;
         buffer_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
         if (FAILED(native_device->CreateBuffer(&buffer_desc, nullptr, &state.cam_persist)))
         {
#if DEVELOPMENT
            DiagLogF("CAMHIST: persistent camera buffer creation failed");
#endif
            return;
         }

         D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
         srv_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
         srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
         srv_desc.Buffer.FirstElement = 0;
         srv_desc.Buffer.NumElements = kCameraBytes / 16;
         if (FAILED(native_device->CreateShaderResourceView(state.cam_persist.get(), &srv_desc, &state.cam_persist_srv)))
         {
            state.cam_persist.reset();
            return;
         }
      }

      com_ptr<ID3D11Buffer> cam_cb;
      UINT first = 0;
      UINT num = 0;
      com_ptr<ID3D11DeviceContext1> ctx1;
      native_device_context->QueryInterface(&ctx1);
      if (ctx1.get() != nullptr)
         ctx1->PSGetConstantBuffers1(0, 1, &cam_cb, &first, &num);
      else
         native_device_context->PSGetConstantBuffers(0, 1, &cam_cb);
      if (cam_cb.get() == nullptr)
         return;

      UINT bytes = 0;
      if (num == 0 || num == 0xFFFFFFFFu)
      {
         D3D11_BUFFER_DESC cb_desc = {};
         cam_cb->GetDesc(&cb_desc);
         first = 0;
         bytes = cb_desc.ByteWidth;
      }
      else
      {
         bytes = num * 16;
      }
      if (bytes > kCameraBytes)
         bytes = kCameraBytes;
      if (bytes < 128)
         return;

      D3D11_BOX box = { first * 16, 0, 0, first * 16 + bytes, 1, 1 };
      native_device_context->CopySubresourceRegion(state.cam_persist.get(), 0, 0, 0, 0, cam_cb.get(), 0, &box);
      state.cam_ready = true;
   }

   bool CaptureUpscaleInputs(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context,
                             DigimonSTTSGameDeviceData& game_device_data,
                             CommandListData& cmd_list_data, DeviceData& device_data,
                             bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func)
   {
      com_ptr<ID3D11RenderTargetView> rtvs[3];
      native_device_context->OMGetRenderTargets(3, &rtvs[0], nullptr);

      com_ptr<ID3D11Resource> mv_resource;
      com_ptr<ID3D11Resource> depth_resource;
      if (rtvs[1].get() != nullptr) rtvs[1]->GetResource(&mv_resource);
      if (rtvs[2].get() != nullptr) rtvs[2]->GetResource(&depth_resource);

      auto& state = game_device_data.upscale;

      // Resolve the TAA targets before the draw so the instance cbuffer and the
      // replacement shader both see this frame's real render size.
      com_ptr<ID3D11Texture2D> mv_texture;
      com_ptr<ID3D11Texture2D> depth_texture;
      D3D11_TEXTURE2D_DESC mv_desc = {};
      D3D11_TEXTURE2D_DESC depth_desc = {};
      if (mv_resource.get() != nullptr && SUCCEEDED(mv_resource->QueryInterface(&mv_texture)))
         mv_texture->GetDesc(&mv_desc);
      if (depth_resource.get() != nullptr && SUCCEEDED(depth_resource->QueryInterface(&depth_texture)))
         depth_texture->GetDesc(&depth_desc);
      if (mv_desc.Width >= 32 && mv_desc.Height >= 32)
      {
         state.scene_w = mv_desc.Width;
         state.scene_h = mv_desc.Height;
      }

      // Camera history, GPU side: hand last frame's copy to the replacement shader (t2) so
      // it can reproject against the previous camera without any CPU readback.
      com_ptr<ID3D11ShaderResourceView> saved_prev_cam_srv;
      {
         ID3D11ShaderResourceView* raw_prev = nullptr;
         native_device_context->PSGetShaderResources(2, 1, &raw_prev);
         saved_prev_cam_srv = AdoptComPtr(raw_prev);
      }
      if (state.cam_ready && state.cam_persist_srv.get() != nullptr)
      {
         ID3D11ShaderResourceView* bind = state.cam_persist_srv.get();
         native_device_context->PSSetShaderResources(2, 1, &bind);
      }

      // Replacing the draw skips core's SetLumaConstantBuffers (core returns early on
      // DrawOrDispatchOverrideType::Replaced), so bind cb12 LumaData explicitly here.
      SetLumaConstantBuffers(native_device_context, cmd_list_data, device_data,
                             reshade::api::shader_stage::pixel, LumaConstantBufferType::LumaData);
      updated_cbuffers = true;

      if (original_draw_dispatch_func != nullptr)
         (*original_draw_dispatch_func)();

      // Mirror this frame's camera cbuffer segment on the GPU; it is consumed next frame.
      // The SRV has to come off the slot first so the copy is not a read/write hazard.
      {
         ID3D11ShaderResourceView* unbind = nullptr;
         native_device_context->PSSetShaderResources(2, 1, &unbind);
         CaptureCameraHistory(native_device, native_device_context, state);
      }
      {
         ID3D11ShaderResourceView* restore_prev = saved_prev_cam_srv.get();
         native_device_context->PSSetShaderResources(2, 1, &restore_prev);
      }

      if (mv_resource.get() == nullptr || depth_resource.get() == nullptr)
         return false;

      if (mv_texture.get() == nullptr || depth_texture.get() == nullptr)
         return false;

      if (mv_desc.Width < 32 || mv_desc.Height < 32)
         return false;

      if (!EnsureTexture(native_device, state.mv_copy, DXGI_FORMAT_R16G16B16A16_FLOAT, mv_desc.Width, mv_desc.Height, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS) ||
          !EnsureTexture(native_device, state.depth_copy, DXGI_FORMAT_R32_FLOAT, depth_desc.Width, depth_desc.Height, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS))
         return false;

      native_device_context->CopyResource(state.mv_copy.get(), mv_resource.get());
      native_device_context->CopyResource(state.depth_copy.get(), depth_resource.get());

      state.scene_w = mv_desc.Width;
      state.scene_h = mv_desc.Height;
      state.captured = true;
      state.last_taa_frame = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
      state.fallback_cam_prev_ready = false;
      return true;
   }

   static bool SynthesizeViewProjFromCamera(const float cam[16], float near_z, float far_z, float out_vp[16])
   {
      const float tan_x = cam[7];
      const float tan_y = cam[11];
      if (!std::isfinite(tan_x) || !std::isfinite(tan_y) ||
          fabsf(tan_x) <= 1e-4f || fabsf(tan_y) <= 1e-4f ||
          near_z <= 1e-4f || far_z <= near_z + 1.0f)
         return false;

      const float px = cam[0], py = cam[1], pz = cam[2];
      const float rx = cam[4] / tan_x, ry = cam[5] / tan_x, rz = cam[6] / tan_x;
      const float ux = cam[8] / tan_y, uy = cam[9] / tan_y, uz = cam[10] / tan_y;
      const float fx = cam[12], fy = cam[13], fz = cam[14];

      const float a = far_z / (far_z - near_z);
      const float b = -(near_z * far_z) / (far_z - near_z);
      const float afx = a * fx, afy = a * fy, afz = a * fz;

      // Canonical row-major (v * M) layout matching MATJIT p42 can:
      out_vp[0] = rx;  out_vp[1] = ux;  out_vp[2] = afx;  out_vp[3] = fx;
      out_vp[4] = ry;  out_vp[5] = uy;  out_vp[6] = afy;  out_vp[7] = fy;
      out_vp[8] = rz;  out_vp[9] = uz;  out_vp[10] = afz; out_vp[11] = fz;
      out_vp[12] = -(px * rx + py * ry + pz * rz);
      out_vp[13] = -(px * ux + py * uy + pz * uz);
      out_vp[14] = -(px * afx + py * afy + pz * afz) + b;
      out_vp[15] = -(px * fx + py * fy + pz * fz);
      return true;
   }

   static bool EnsureFallbackCamBuffer(ID3D11Device* device, com_ptr<ID3D11Buffer>& buf, com_ptr<ID3D11ShaderResourceView>& srv)
   {
      if (buf.get() != nullptr && srv.get() != nullptr)
         return true;
      buf.reset();
      srv.reset();
      D3D11_BUFFER_DESC bd = {};
      bd.ByteWidth = 80; // 5 x float4: pos, right+tanX, up+tanY, front, jitter
      bd.Usage = D3D11_USAGE_DEFAULT;
      bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      if (FAILED(device->CreateBuffer(&bd, nullptr, &buf)))
         return false;
      D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
      sd.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
      sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
      sd.Buffer.FirstElement = 0;
      sd.Buffer.NumElements = 5;
      if (FAILED(device->CreateShaderResourceView(buf.get(), &sd, &srv)))
      {
         buf.reset();
         return false;
      }
      return true;
   }

   static void CaptureFallbackDepthAndCamera(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context,
                                             DigimonSTTSGameDeviceData& game_device_data, bool want_cam_ref)
   {
      auto& state = game_device_data.upscale;
      ID3D11ShaderResourceView* raw_srv = nullptr;
      native_device_context->PSGetShaderResources(0, 1, &raw_srv);
      com_ptr<ID3D11ShaderResourceView> depth_srv_in = AdoptComPtr(raw_srv);
      if (depth_srv_in.get() == nullptr)
         return;

      com_ptr<ID3D11Resource> depth_res;
      depth_srv_in->GetResource(&depth_res);
      com_ptr<ID3D11Texture2D> depth_tex;
      if (depth_res.get() == nullptr || FAILED(depth_res->QueryInterface(&depth_tex)) || depth_tex.get() == nullptr)
         return;

      D3D11_TEXTURE2D_DESC td = {};
      depth_tex->GetDesc(&td);
      if (td.SampleDesc.Count != 1 || td.MipLevels != 1 || td.ArraySize != 1 || td.Width < 32 || td.Height < 32)
         return;
      if (g_graph_width > 0 && g_graph_height > 0 &&
          (td.Width != (UINT)g_graph_width || td.Height != (UINT)g_graph_height))
         return;

      if (!EnsureTexture(native_device, state.fallback_depth_raw, td.Format, td.Width, td.Height, D3D11_BIND_SHADER_RESOURCE))
         return;
      if (state.fallback_depth_srv.get() == nullptr || state.fallback_depth_srv_owner != state.fallback_depth_raw.get())
      {
         state.fallback_depth_srv.reset();
         D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
         sd.Format = (td.Format == DXGI_FORMAT_R32_TYPELESS) ? DXGI_FORMAT_R32_FLOAT : td.Format;
         sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
         sd.Texture2D.MipLevels = 1;
         if (FAILED(native_device->CreateShaderResourceView(state.fallback_depth_raw.get(), &sd, &state.fallback_depth_srv)))
            return;
         state.fallback_depth_srv_owner = state.fallback_depth_raw.get();
      }
      native_device_context->CopyResource(state.fallback_depth_raw.get(), depth_tex.get());

      if (!EnsureFallbackCamBuffer(native_device, state.fallback_cam_curr, state.fallback_cam_curr_srv) ||
          !EnsureFallbackCamBuffer(native_device, state.fallback_cam_prev, state.fallback_cam_prev_srv))
         return;

      // Copy first 80 bytes of PS cb0 (wCameraPosition/Right/Up/Front/ProjJitter) on GPU.
      com_ptr<ID3D11Buffer> cam_cb;
      UINT first = 0, num = 0;
      com_ptr<ID3D11DeviceContext1> ctx1;
      native_device_context->QueryInterface(&ctx1);
      if (ctx1.get() != nullptr)
         ctx1->PSGetConstantBuffers1(0, 1, &cam_cb, &first, &num);
      else
         native_device_context->PSGetConstantBuffers(0, 1, &cam_cb);
      if (cam_cb.get() == nullptr)
         return;
      D3D11_BUFFER_DESC cbd = {};
      cam_cb->GetDesc(&cbd);
      const UINT src_off = (num == 0 || num == 0xFFFFFFFFu) ? 0u : (first * 16u);
      if (src_off + 80u > cbd.ByteWidth)
         return;
      D3D11_BOX box = { src_off, 0, 0, src_off + 80u, 1, 1 };
      native_device_context->CopySubresourceRegion(state.fallback_cam_curr.get(), 0, 0, 0, 0, cam_cb.get(), 0, &box);

      state.fallback_w = td.Width;
      state.fallback_h = td.Height;
      state.fallback_depth_ready = true;

      if (want_cam_ref)
      {
         std::vector<float> cam_data;
         UINT cb_first = 0, cb_num = 0;
         if (DiagReadPSConstantBuffer(native_device_context, cam_data, cb_first, cb_num) && cam_data.size() >= 16)
         {
            memcpy(game_device_data.cam_current.pos, &cam_data[0], sizeof(float) * 4);
            memcpy(game_device_data.cam_current.right, &cam_data[4], sizeof(float) * 4);
            memcpy(game_device_data.cam_current.up, &cam_data[8], sizeof(float) * 4);
            memcpy(game_device_data.cam_current.front, &cam_data[12], sizeof(float) * 4);
            game_device_data.cam_current.valid = true;
            memcpy(g_taa_cam, &cam_data[0], sizeof(float) * 16);
            InterlockedExchange(&g_taa_cam_valid, 1);

            float pub[16];
            if (SynthesizeViewProjFromCamera(cam_data.data(), state.fallback_near, state.fallback_far, pub) &&
                IsValidViewProj(pub))
            {
               UnjitterViewProj(pub);
               memcpy(g_taa_cb + kRefWindow, pub, sizeof(pub));
               RecordJitHist(pub);
               PublishJitRef(pub);
               InterlockedExchange(&g_taa_cb_len, kRefWindow + 16);
            }
         }
      }
   }

   static bool SynthesizeFallbackUpscaleInputs(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context,
                                               DigimonSTTSGameDeviceData& game_device_data)
   {
      auto& state = game_device_data.upscale;
      if (!state.fallback_depth_ready || state.fallback_w < 32 || state.fallback_h < 32 ||
          state.fallback_depth_srv.get() == nullptr ||
          state.fallback_cam_curr_srv.get() == nullptr ||
          state.fallback_cam_prev_srv.get() == nullptr)
         return false;

      if (state.fallback_mv_cs.get() == nullptr && !state.fallback_mv_cs_failed)
      {
         static const char* const kFallbackMvCsSource =
            "cbuffer FallbackParams : register(b0) {\n"
            "    float2 JitterPx;\n"
            "    float  HasPrev;\n"
            "    float  Pad0;\n"
            "};\n"
            "Texture2D<float>    tDepth   : register(t0);\n"
            "Buffer<float4>      tCurrCam : register(t1);\n"
            "Buffer<float4>      tPrevCam : register(t2);\n"
            "RWTexture2D<float4> uMv      : register(u0);\n"
            "RWTexture2D<float>  uDepth   : register(u1);\n"
            "static const float DEPTH_NEAR = 0.5;\n"
            "float2 ProjectToUv(float3 world, float4 cr, float4 cu, float4 cf, float4 cp) {\n"
            "    float3 v = world - cp.xyz;\n"
            "    float z = dot(v, cf.xyz);\n"
            "    if (z <= 1e-4) return float2(-1.0, -1.0);\n"
            "    float x = dot(v, cr.xyz);\n"
            "    float y = dot(v, cu.xyz);\n"
            "    float2 ndc = float2(x / (z * cr.w), y / (z * cu.w));\n"
            "    return ndc * float2(0.5, -0.5) + 0.5;\n"
            "}\n"
            "[numthreads(8,8,1)]\n"
            "void main(uint3 id : SV_DispatchThreadID) {\n"
            "    uint w, h; uDepth.GetDimensions(w, h);\n"
            "    if (id.x >= w || id.y >= h) return;\n"
            "    float linear_z = tDepth.Load(int3(id.xy, 0));\n"
            "    uDepth[id.xy] = saturate(DEPTH_NEAR / max(linear_z, 1e-4));\n"
            "    float2 mv_pixels = float2(0.0, 0.0);\n"
            "    if (HasPrev > 0.5) {\n"
            "        float2 uv = (float2(id.xy) + 0.5) / float2(w, h);\n"
            "        float2 ray = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);\n"
            "        float4 cp = tCurrCam[0];\n"
            "        float4 cr = tCurrCam[1];\n"
            "        float4 cu = tCurrCam[2];\n"
            "        float4 cf = tCurrCam[3];\n"
            "        float4 pp = tPrevCam[0];\n"
            "        float4 pr = tPrevCam[1];\n"
            "        float4 pu = tPrevCam[2];\n"
            "        float4 pf = tPrevCam[3];\n"
            "        float2 p = ray * float2(cr.w, cu.w);\n"
            "        float3 dir = cf.xyz + p.x * cr.xyz + p.y * cu.xyz;\n"
            "        float3 world = cp.xyz + dir * linear_z;\n"
            "        float2 uv_prev = ProjectToUv(world, pr, pu, pf, pp);\n"
            "        if (uv_prev.x >= 0.0 || uv_prev.y >= 0.0) {\n"
            "            mv_pixels = (uv_prev - uv) * float2(w, h) - JitterPx;\n"
            "        }\n"
            "    }\n"
            "    uMv[id.xy] = float4(mv_pixels, 0.0, 1.0);\n"
            "}\n";
         HMODULE compiler = LoadLibraryA("d3dcompiler_47.dll");
         if (compiler != nullptr)
         {
            typedef HRESULT (WINAPI *D3DCompileFn)(LPCVOID, SIZE_T, LPCSTR,
               const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT,
               ID3DBlob**, ID3DBlob**);
            D3DCompileFn compile_fn = (D3DCompileFn)(void*)GetProcAddress(compiler, "D3DCompile");
            ID3DBlob* blob = nullptr;
            ID3DBlob* errs = nullptr;
            if (compile_fn != nullptr &&
                SUCCEEDED(compile_fn(kFallbackMvCsSource, strlen(kFallbackMvCsSource), "fallback_mv.cs",
                   nullptr, nullptr, "main", "cs_5_0", 0, 0, &blob, &errs)) &&
                blob != nullptr)
            {
               com_ptr<ID3DBlob> holder = AdoptComPtr(blob);
               if (FAILED(native_device->CreateComputeShader(blob->GetBufferPointer(),
                  blob->GetBufferSize(), nullptr, &state.fallback_mv_cs)))
                  state.fallback_mv_cs.reset();
            }
            if (errs != nullptr)
               errs->Release();
            if (state.fallback_mv_cs.get() == nullptr)
               state.fallback_mv_cs_failed = true;
         }
         else
         {
            state.fallback_mv_cs_failed = true;
         }
      }
      if (state.fallback_mv_cs.get() == nullptr)
         return false;

      if (!EnsureTexture(native_device, state.mv_copy, DXGI_FORMAT_R16G16B16A16_FLOAT, state.fallback_w, state.fallback_h,
             D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS) ||
          !EnsureTexture(native_device, state.depth_copy, DXGI_FORMAT_R32_FLOAT, state.fallback_w, state.fallback_h,
             D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS))
         return false;

      if (state.mv_copy_uav.get() == nullptr || state.mv_copy_uav_owner != state.mv_copy.get())
      {
         state.mv_copy_uav.reset();
         D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {};
         ud.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
         ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
         if (FAILED(native_device->CreateUnorderedAccessView(state.mv_copy.get(), &ud, &state.mv_copy_uav)))
            return false;
         state.mv_copy_uav_owner = state.mv_copy.get();
      }
      if (state.depth_copy_uav.get() == nullptr || state.depth_copy_uav_owner != state.depth_copy.get())
      {
         state.depth_copy_uav.reset();
         D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {};
         ud.Format = DXGI_FORMAT_R32_FLOAT;
         ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
         if (FAILED(native_device->CreateUnorderedAccessView(state.depth_copy.get(), &ud, &state.depth_copy_uav)))
            return false;
         state.depth_copy_uav_owner = state.depth_copy.get();
      }
      if (state.fallback_cb.get() == nullptr)
      {
         D3D11_BUFFER_DESC cbd = {};
         cbd.ByteWidth = 16;
         cbd.Usage = D3D11_USAGE_DEFAULT;
         cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
         if (FAILED(native_device->CreateBuffer(&cbd, nullptr, &state.fallback_cb)))
            return false;
      }

      const LONG cur_frame = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
      float jx_mv = 0.0f, jy_mv = 0.0f;
      if (!JitterForcedOff() &&
          (!g_jitter_via_matrix || InterlockedCompareExchange(&g_frame_geom_jit_writes[(uint32_t)cur_frame & 15u], 0, 0) != 0))
      {
         float jx = game_device_data.jitter_px[0];
         float jy = game_device_data.jitter_px[1];
         float fjx = 0.0f, fjy = 0.0f;
         if (GetFrameJitterPx((uint32_t)cur_frame, fjx, fjy))
         {
            jx = fjx;
            jy = fjy;
         }
         jx_mv = jx * g_mv_jitter_factor;
         jy_mv = jy * g_mv_jitter_factor;
      }
      const float params[4] = { jx_mv, jy_mv, state.fallback_cam_prev_ready ? 1.0f : 0.0f, 0.0f };
      native_device_context->UpdateSubresource(state.fallback_cb.get(), 0, nullptr, params, 0, 0);

      ID3D11ComputeShader* saved_cs = nullptr;
      ID3D11Buffer* saved_cb = nullptr;
      ID3D11ShaderResourceView* saved_srvs[3] = {};
      ID3D11UnorderedAccessView* saved_uavs[2] = {};
      native_device_context->CSGetShader(&saved_cs, nullptr, nullptr);
      native_device_context->CSGetConstantBuffers(0, 1, &saved_cb);
      native_device_context->CSGetShaderResources(0, 3, saved_srvs);
      native_device_context->CSGetUnorderedAccessViews(0, 2, saved_uavs);

      ID3D11Buffer* cb_bind = state.fallback_cb.get();
      ID3D11ShaderResourceView* srv_binds[3] = {
         state.fallback_depth_srv.get(),
         state.fallback_cam_curr_srv.get(),
         state.fallback_cam_prev_srv.get()
      };
      ID3D11UnorderedAccessView* uav_binds[2] = {
         state.mv_copy_uav.get(),
         state.depth_copy_uav.get()
      };
      ID3D11ShaderResourceView* null_srvs[3] = {};
      ID3D11UnorderedAccessView* null_uavs[2] = {};

      native_device_context->CSSetShader(state.fallback_mv_cs.get(), nullptr, 0);
      native_device_context->CSSetConstantBuffers(0, 1, &cb_bind);
      native_device_context->CSSetShaderResources(0, 3, srv_binds);
      native_device_context->CSSetUnorderedAccessViews(0, 2, uav_binds, nullptr);
      native_device_context->Dispatch((state.fallback_w + 7) / 8, (state.fallback_h + 7) / 8, 1);

      // Unbind UAVs/SRVs before DLSS/FSR3 reads them as SRVs.
      native_device_context->CSSetUnorderedAccessViews(0, 2, null_uavs, nullptr);
      native_device_context->CSSetShaderResources(0, 3, null_srvs);
      native_device_context->CSSetShader(saved_cs, nullptr, 0);
      native_device_context->CSSetConstantBuffers(0, 1, &saved_cb);
      native_device_context->CSSetShaderResources(0, 3, saved_srvs);
      native_device_context->CSSetUnorderedAccessViews(0, 2, saved_uavs, nullptr);
      if (saved_cs != nullptr) saved_cs->Release();
      if (saved_cb != nullptr) saved_cb->Release();
      for (int i = 0; i < 3; ++i) if (saved_srvs[i] != nullptr) saved_srvs[i]->Release();
      for (int i = 0; i < 2; ++i) if (saved_uavs[i] != nullptr) saved_uavs[i]->Release();

      native_device_context->CopyResource(state.fallback_cam_prev.get(), state.fallback_cam_curr.get());
      state.fallback_cam_prev_ready = true;
      state.scene_w = state.fallback_w;
      state.scene_h = state.fallback_h;
      state.captured = true;
      return true;
   }

#if ENABLE_SR
   // The graph was rebuilt in place, so every render resolution the SR backend was
   // created with is now wrong. DLSS in particular keeps the feature (and its
   // internal buffers) at the old size, and mixing the two blew up later with a
   // corrupted heap object (fault at addon+0x53FFB, inside Luma's shader registry
   // vector, one frame after a save load). Tear the instance down and create a new
   // one for the new sizes; the upscale state is re-captured on the next frame.
   void RecreateSrInstance(ID3D11Device* native_device, DeviceData& device_data, DigimonSTTSGameDeviceData& game_device_data)
   {
      auto& state = game_device_data.upscale;
      state.captured = false;
      state.scene_w = 0;
      state.scene_h = 0;
      state.mv_copy.reset();
      state.depth_copy.reset();
      state.mv_copy_uav.reset();
      state.mv_copy_uav_owner = nullptr;
      state.depth_copy_uav.reset();
      state.depth_copy_uav_owner = nullptr;
      state.fallback_depth_raw.reset();
      state.fallback_depth_srv.reset();
      state.fallback_depth_srv_owner = nullptr;
      state.fallback_w = 0;
      state.fallback_h = 0;
      state.fallback_depth_ready = false;
      state.fallback_cam_prev_ready = false;
      state.upscale_out.reset();
      state.upscale_srv.reset();
      state.upscale_srv_owner = nullptr;
      // Drop the pre-linearized input with the rest of the upscale state.
      state.linear_in.reset();
      state.linear_in_uav.reset();
      state.linear_in_uav_owner = nullptr;
      state.logged = false;

      auto impl_it = sr_implementations.find(device_data.sr_type);
      SR::InstanceData* instance_data = device_data.GetSRInstanceData();
      if (impl_it == sr_implementations.end() || impl_it->second == nullptr || instance_data == nullptr)
         return;
      com_ptr<IDXGIDevice> dxgi_device;
      com_ptr<IDXGIAdapter> adapter;
      if (SUCCEEDED(native_device->QueryInterface(&dxgi_device)) && dxgi_device.get() != nullptr)
         dxgi_device->GetAdapter(&adapter);
      impl_it->second->Deinit(instance_data, native_device);
      instance_data = nullptr;
      impl_it->second->Init(instance_data, native_device, adapter.get());
      device_data.sr_implementations_instances[device_data.sr_type] = instance_data;
      DiagLogF("SRRE: re-created SR instance, supported=%d render=%ux%u",
         (instance_data != nullptr && instance_data->is_supported) ? 1 : 0,
         (unsigned)g_graph_width, (unsigned)g_graph_height);
      // Release builds have no diag trace, so the size the SR backend was re-created
      // for has to go to ReShade.log too.
      char recreate_buffer[160];
      sprintf_s(recreate_buffer, "[Luma] SR: SR backend re-created for %ux%u (supported=%d)",
         (unsigned)g_graph_width, (unsigned)g_graph_height,
         (instance_data != nullptr && instance_data->is_supported) ? 1 : 0);
      reshade::log::message(reshade::log::level::info, recreate_buffer);
   }
#endif

   bool RunFinalUpscale(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context,
                        DeviceData& device_data, DigimonSTTSGameDeviceData& game_device_data,
                        std::function<void()>* original_draw_dispatch_func)
   {
      auto& state = game_device_data.upscale;
      InterlockedIncrement(&g_up_calls);
      if (!g_enable_sr || device_data.sr_type == SR::Type::None || original_draw_dispatch_func == nullptr)
         return false;
      if (!state.captured && state.fallback_depth_ready && s_sr_cooldown_frames <= 0)
         SynthesizeFallbackUpscaleInputs(native_device, native_device_context, game_device_data);
      if (!state.captured)
      {
         InterlockedIncrement(&g_up_no_capture);
         return false;
      }
      if (s_sr_cooldown_frames > 0)
      {
         InterlockedIncrement(&g_up_cooldown);
         return false; // graph was just rebuilt in place; let the engine settle first
      }

      com_ptr<ID3D11RenderTargetView> rtv;
      native_device_context->OMGetRenderTargets(1, &rtv, nullptr);
      if (rtv.get() == nullptr)
      {
         InterlockedIncrement(&g_up_no_rtv);
         return false;
      }

      com_ptr<ID3D11Resource> out_resource;
      rtv->GetResource(&out_resource);
      com_ptr<ID3D11Texture2D> out_texture;
      if (out_resource.get() == nullptr || FAILED(out_resource->QueryInterface(&out_texture)))
         return false;

      D3D11_TEXTURE2D_DESC out_desc = {};
      out_texture->GetDesc(&out_desc);
      state.composite_target = out_texture.get(); // DIAG (HDR): sample it back in OnPresent
      // 86: a 4K output is not an exact multiple of the view size, so a 1-2 px shortfall is
      // rounding, not "this pass is not the final composite" (noCapture was 82% of the frames
      // on the 4K machine). Keep a 2 px tolerance and count the near misses apart, so a run can
      // tell a rounding miss from a real one.
      if (out_desc.Width + 2 <= state.scene_w || out_desc.Height + 2 <= state.scene_h)
      {
         InterlockedIncrement(&g_up_size);
         return false;
      }
      if (out_desc.Width <= state.scene_w || out_desc.Height <= state.scene_h)
         InterlockedIncrement(&g_up_size_tol);

      ID3D11ShaderResourceView* raw_source_srv = nullptr;
      native_device_context->PSGetShaderResources(0, 1, &raw_source_srv);
      com_ptr<ID3D11ShaderResourceView> source_srv = AdoptComPtr(raw_source_srv);
      if (source_srv.get() == nullptr)
         return false;

      com_ptr<ID3D11Resource> source_resource;
      source_srv->GetResource(&source_resource);
      if (source_resource.get() == nullptr)
         return false;


      // Linearize the gamma 2.2 composite source into an R16G16B16A16_FLOAT texture with a
      // tiny lazily compiled compute shader so DLSS consumes linear HDR input. The composite
      // shader is then told the input is already linear via the magic value 12346 in
      // display_params[7]. Any failure keeps the original source.
      bool linearized_ok = false;
      if (state.linearize_cs.get() == nullptr && !state.linearize_cs_failed)
      {
         static const char* const kLinearizeCsSource =
            "Texture2D<float4> tSrc : register(t0);\n"
            "RWTexture2D<float4> uDst : register(u0);\n"
            "[numthreads(8,8,1)]\n"
            "void main(uint3 id : SV_DispatchThreadID) {\n"
            "    uint w, h; uDst.GetDimensions(w, h);\n"
            "    if (id.x >= w || id.y >= h) return;\n"
            "    float4 c = tSrc.Load(int3(id.xy, 0));\n"
            "    uDst[id.xy] = float4(pow(max(c.rgb, 0.0), 2.2), c.a);\n"
            "}\n";
         HMODULE linearize_compiler = LoadLibraryA("d3dcompiler_47.dll");
         if (linearize_compiler != nullptr)
         {
            typedef HRESULT (WINAPI *LinearizeD3DCompileFn)(LPCVOID, SIZE_T, LPCSTR,
               const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT,
               ID3DBlob**, ID3DBlob**);
            LinearizeD3DCompileFn linearize_compile = (LinearizeD3DCompileFn)(void*)GetProcAddress(linearize_compiler, "D3DCompile");
            ID3DBlob* linearize_blob = nullptr;
            ID3DBlob* linearize_errs = nullptr;
            if (linearize_compile != nullptr &&
                SUCCEEDED(linearize_compile(kLinearizeCsSource, strlen(kLinearizeCsSource), "linearize.cs",
                   nullptr, nullptr, "main", "cs_5_0", 0, 0, &linearize_blob, &linearize_errs)) &&
                linearize_blob != nullptr)
            {
               com_ptr<ID3DBlob> linearize_blob_holder = AdoptComPtr(linearize_blob);
               if (FAILED(native_device->CreateComputeShader(linearize_blob->GetBufferPointer(),
                  linearize_blob->GetBufferSize(), nullptr, &state.linearize_cs)))
                  state.linearize_cs.reset();
            }
            if (linearize_errs != nullptr)
               linearize_errs->Release();
            if (state.linearize_cs.get() == nullptr)
               state.linearize_cs_failed = true;
         }
         else
         {
            state.linearize_cs_failed = true;
         }
      }
      if (state.linearize_cs.get() != nullptr)
      {
         D3D11_TEXTURE2D_DESC linearize_src_desc = {};
         com_ptr<ID3D11Texture2D> linearize_src_tex;
         if (SUCCEEDED(source_resource->QueryInterface(&linearize_src_tex)) && linearize_src_tex.get() != nullptr)
         {
            linearize_src_tex->GetDesc(&linearize_src_desc);
            const UINT linearize_src_w = linearize_src_desc.Width;
            const UINT linearize_src_h = linearize_src_desc.Height;
            if (linearize_src_w > 0 && linearize_src_h > 0 &&
                EnsureTexture(native_device, state.linear_in, DXGI_FORMAT_R16G16B16A16_FLOAT, linearize_src_w, linearize_src_h,
                   D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS))
            {
               if (state.linear_in_uav.get() == nullptr || state.linear_in_uav_owner != state.linear_in.get())
               {
                  state.linear_in_uav.reset();
                  D3D11_UNORDERED_ACCESS_VIEW_DESC linearize_uav_desc = {};
                  linearize_uav_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                  linearize_uav_desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
                  linearize_uav_desc.Texture2D.MipSlice = 0;
                  if (SUCCEEDED(native_device->CreateUnorderedAccessView(state.linear_in.get(),
                     &linearize_uav_desc, &state.linear_in_uav)))
                     state.linear_in_uav_owner = state.linear_in.get();
               }
               if (state.linear_in_uav.get() != nullptr)
               {
                  ID3D11ComputeShader* linearize_saved_cs = nullptr;
                  ID3D11ShaderResourceView* linearize_saved_cs_srv = nullptr;
                  ID3D11UnorderedAccessView* linearize_saved_cs_uav = nullptr;
                  native_device_context->CSGetShader(&linearize_saved_cs, nullptr, nullptr);
                  native_device_context->CSGetShaderResources(0, 1, &linearize_saved_cs_srv);
                  native_device_context->CSGetUnorderedAccessViews(0, 1, &linearize_saved_cs_uav);
                  ID3D11ShaderResourceView* linearize_src_raw = source_srv.get();
                  ID3D11UnorderedAccessView* linearize_uav_raw = state.linear_in_uav.get();
                  ID3D11ShaderResourceView* linearize_null_srv = nullptr;
                  ID3D11UnorderedAccessView* linearize_null_uav = nullptr;
                  native_device_context->CSSetShader(state.linearize_cs.get(), nullptr, 0);
                  native_device_context->CSSetShaderResources(0, 1, &linearize_src_raw);
                  native_device_context->CSSetUnorderedAccessViews(0, 1, &linearize_uav_raw, nullptr);
                  native_device_context->Dispatch((linearize_src_w + 7) / 8, (linearize_src_h + 7) / 8, 1);
                  // Unbind both before DLSS reads linear_in as an SRV: D3D11 silently refuses a
                  // resource that is still bound as a UAV.
                  native_device_context->CSSetUnorderedAccessViews(0, 1, &linearize_null_uav, nullptr);
                  native_device_context->CSSetShaderResources(0, 1, &linearize_null_srv);
                  native_device_context->CSSetShader(linearize_saved_cs, nullptr, 0);
                  native_device_context->CSSetShaderResources(0, 1, &linearize_saved_cs_srv);
                  native_device_context->CSSetUnorderedAccessViews(0, 1, &linearize_saved_cs_uav, nullptr);
                  if (linearize_saved_cs != nullptr)
                     linearize_saved_cs->Release();
                  if (linearize_saved_cs_srv != nullptr)
                     linearize_saved_cs_srv->Release();
                  if (linearize_saved_cs_uav != nullptr)
                     linearize_saved_cs_uav->Release();
                  linearized_ok = true;
               }
            }
         }
      }

      const UINT out_w = out_desc.Width;
      const UINT out_h = out_desc.Height;
      if (!EnsureTexture(native_device, state.upscale_out, DXGI_FORMAT_R16G16B16A16_FLOAT, out_w, out_h,
                         D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS))
         return false;

      if (state.upscale_srv.get() == nullptr || state.upscale_srv_owner != state.upscale_out.get())
      {
         state.upscale_srv.reset();
         D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
         srv_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
         srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
         srv_desc.Texture2D.MipLevels = 1;
         if (FAILED(native_device->CreateShaderResourceView(state.upscale_out.get(), &srv_desc, &state.upscale_srv)))
            return false;
         state.upscale_srv_owner = state.upscale_out.get();
      }

      auto sr_it = sr_implementations.find(device_data.sr_type);
      if (sr_it == sr_implementations.end() || sr_it->second.get() == nullptr)
         return false;
      SR::InstanceData* instance_data = device_data.GetSRInstanceData();
      if (instance_data == nullptr || !sr_it->second->HasInit(instance_data))
         return false;

      SR::SettingsData settings_data;
      settings_data.output_width = out_w;
      settings_data.output_height = out_h;
      settings_data.render_width = state.scene_w;
      settings_data.render_height = state.scene_h;
      settings_data.dynamic_resolution = false;
      // The composite input is linear scene colour (1.0 == SDR white, highlights up to ~3.2),
      // i.e. real HDR data, not tonemapped SDR. DLSS switches to its HDR feature flags and
      // FSR 3 to FFX_FSR3_ENABLE_HIGH_DYNAMIC_RANGE. Paper white scaling happens afterwards,
      // in the replacement composite shader.
      settings_data.hdr = true;
      settings_data.inverted_depth = true; // the replacement shader writes 1 = near
      settings_data.mvs_jittered = false;
      settings_data.mvs_x_scale = 1.f;
      settings_data.mvs_y_scale = 1.f;
      settings_data.auto_exposure = true;
      settings_data.use_firefly_swatter = true;
      settings_data.render_preset = dlss_render_preset;

      if (!sr_it->second->UpdateSettings(instance_data, native_device_context, settings_data))
      {
         InterlockedIncrement(&g_up_settings);
         return false;
      }

      ID3D11RenderTargetView* no_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, no_rtvs, nullptr);

      SR::SuperResolutionImpl::DrawData draw_data;
      draw_data.source_color = linearized_ok ? state.linear_in.get() : source_resource.get();
      draw_data.output_color = state.upscale_out.get();
      draw_data.motion_vectors = state.mv_copy.get();
      draw_data.depth_buffer = state.depth_copy.get();
      draw_data.render_width = state.scene_w;
      draw_data.render_height = state.scene_h;
      draw_data.near_plane = 0.2f;
      draw_data.far_plane = 100000.f;
#if DEVELOPMENT
      // FSR3's debug validation (dev builds only) rejects a zero vertical FOV, and Luma treats
      // 0 as "not supplied". This game never fills it, so give the check a plausible ~57 deg.
      // Release builds keep passing 0, i.e. behaviour is unchanged.
      if (draw_data.vert_fov <= 0.f)
         draw_data.vert_fov = 1.0f;
#endif
      // FSR RCAS strength, from the Luma panel "FSR Sharpness" slider (DLSS ignores it).
      draw_data.user_sharpness = s_fsr_sharpness;
      const LONG cur_frame = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
      if (JitterForcedOff() ||
          (g_jitter_via_matrix && InterlockedCompareExchange(&g_frame_geom_jit_writes[(uint32_t)cur_frame & 15u], 0, 0) == 0))
      {
         draw_data.jitter_x = 0.0f;
         draw_data.jitter_y = 0.0f;
      }
      else
      {
         float jx = game_device_data.jitter_px[0];
         float jy = game_device_data.jitter_px[1];
         float fjx = 0.0f, fjy = 0.0f;
         if (GetFrameJitterPx((uint32_t)cur_frame, fjx, fjy))
         {
            jx = fjx;
            jy = fjy;
         }
         draw_data.jitter_x = jx * g_dlss_jitter_factor;
         draw_data.jitter_y = jy * g_dlss_jitter_factor_y;
      }
#if DEVELOPMENT
      {
         static int s_jit_log_tick = 0;
         if ((++s_jit_log_tick % 120) == 0)
            DiagLogF("SRJIT dlss=%.3f %.3f geom=%.3f %.3f factor=%.3f hold=%d",
               draw_data.jitter_x, draw_data.jitter_y,
               game_device_data.jitter_px[0], game_device_data.jitter_px[1],
               g_dlss_jitter_factor, g_jitter_hold);
      }
#endif
      // One frame of history reset right after an in-place graph rebuild, otherwise the
      // first upscaled frame blends across two different render sizes.
      draw_data.reset = InterlockedCompareExchange(&s_sr_reset_pending, 0, 0) != 0;
      if (draw_data.reset)
         InterlockedExchange(&s_sr_reset_pending, 0);

      const bool drawn = sr_it->second->Draw(instance_data, native_device_context, draw_data);

      ID3D11RenderTargetView* restore_rtv = rtv.get();
      native_device_context->OMSetRenderTargets(1, &restore_rtv, nullptr);
      if (!drawn)
      {
#if DEVELOPMENT
         if (!state.logged)
         {
            state.logged = true;
            DiagLogF("UPSCALE: DLSS Draw() failed (%ux%u -> %ux%u)", state.scene_w, state.scene_h, out_w, out_h);
         }
#endif
         InterlockedIncrement(&g_up_draw_fail);
         return false;
      }


      // Hand the full size result to the engine: its composite now reads a 2560x1440
      // texture and writes it 1:1, so its "upscale" degenerates into a plain copy.
      ID3D11ShaderResourceView* replacement_srv = state.upscale_srv.get();
      native_device_context->PSSetShaderResources(0, 1, &replacement_srv);
      // Display mode / paper white / peak white (pixel 0) and contrast / gamma (pixel 1) for the
      // replacement composite shader. Magic value in w of both pixels so the shader can tell our
      // texture from unrelated state. Refresh costs one UpdateSubresource per frame, which is why
      // a slider change is visible immediately.
      ID3D11ShaderResourceView* params_srv = UpdateAndGetCompositeParamsSRV(native_device, native_device_context, state, linearized_ok);
      ID3D11ShaderResourceView* prev_srv1 = nullptr;
      if (params_srv != nullptr)
      {
         native_device_context->PSGetShaderResources(1, 1, &prev_srv1);
         native_device_context->PSSetShaderResources(1, 1, &params_srv);
      }
      (*original_draw_dispatch_func)();
      if (params_srv != nullptr)
      {
         native_device_context->PSSetShaderResources(1, 1, &prev_srv1);
         if (prev_srv1 != nullptr)
            prev_srv1->Release();
      }
      ID3D11ShaderResourceView* restore_srv = source_srv.get();
      native_device_context->PSSetShaderResources(0, 1, &restore_srv);

      state.captured = false;
      state.fallback_depth_ready = false;
      InterlockedIncrement(&g_up_drawn);

      char sr_buffer[256];
      const char* composite_sr_name = (sr_it->first == SR::Type::FSR) ? "FSR 3" : (sr_it->first == SR::Type::DLSS ? "DLSS" : "SR");
      sprintf_s(sr_buffer, "SR: %s upscaling the final composite (%ux%u -> %ux%u)", composite_sr_name, state.scene_w, state.scene_h, out_w, out_h);
      SrLog(6, "%s", sr_buffer);
#if DEVELOPMENT
      if (!state.logged)
      {
         state.logged = true;
         DiagLogF("UPSCALE: DLSS running (%ux%u -> %ux%u) on the final composite pass", state.scene_w, state.scene_h, out_w, out_h);
      }
#endif
      return true;
   }

   // The replaced TAA shader has already been written to leave normalised depth in SV_Target2,
   // so all this needs to do is run the original draw and then hand the result to NGX.
   // Returns true when everything ran, in which case the caller must not let the draw happen again.
   bool RunSuperResolution(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context,
                           DeviceData& device_data, DigimonSTTSGameDeviceData& game_device_data,
                           std::function<void()>* original_draw_dispatch_func)
   {
      if (!g_enable_sr || device_data.sr_type == SR::Type::None)
         return false;
      if (s_sr_cooldown_frames > 0)
         return false; // graph was just rebuilt in place; let the engine settle first

      if (original_draw_dispatch_func == nullptr)
      {
         SrLog(0, "SR: takeover aborted, the framework handed us no original draw callback (ENABLE_POST_DRAW_DISPATCH_CALLBACK)");
         return false;
      }

      auto sr_it = sr_implementations.find(device_data.sr_type);
      if (sr_it == sr_implementations.end() || sr_it->second.get() == nullptr)
      {
         SrLog(1, "SR: no implementation registered for sr_type %d", (int)device_data.sr_type);
         return false;
      }

      SR::InstanceData* instance_data = device_data.GetSRInstanceData();
      if (instance_data == nullptr || !sr_it->second->HasInit(instance_data))
      {
         SrLog(2, "SR: the DLSS instance never initialised (sr_type %d)", (int)device_data.sr_type);
         return false;
      }

      const UINT scene_w = (UINT)device_data.render_resolution.x;
      const UINT scene_h = (UINT)device_data.render_resolution.y;
      if (scene_w == 0 || scene_h == 0)
         return false;

      // Snapshot the pass state (Get* hands us a reference each, AdoptComPtr avoids double counting).
      ID3D11ShaderResourceView* raw_srvs[5] = {};
      native_device_context->PSGetShaderResources(0, 5, raw_srvs);
      com_ptr<ID3D11ShaderResourceView> srvs[5];
      for (int i = 0; i < 5; ++i)
         srvs[i] = AdoptComPtr(raw_srvs[i]);

      ID3D11RenderTargetView* raw_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      ID3D11DepthStencilView* raw_dsv = nullptr;
      native_device_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, raw_rtvs, &raw_dsv);
      com_ptr<ID3D11RenderTargetView> rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
      for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
         rtvs[i] = AdoptComPtr(raw_rtvs[i]);
      com_ptr<ID3D11DepthStencilView> dsv = AdoptComPtr(raw_dsv);

      com_ptr<ID3D11Resource> source_color;
      com_ptr<ID3D11Resource> output_color;
      com_ptr<ID3D11Resource> depth_target;
      com_ptr<ID3D11Resource> mvs_target;
      if (srvs[0].get() != nullptr) srvs[0]->GetResource(&source_color);
      if (rtvs[0].get() != nullptr) rtvs[0]->GetResource(&output_color);
      if (rtvs[1].get() != nullptr) rtvs[1]->GetResource(&mvs_target);
      if (rtvs[2].get() != nullptr) rtvs[2]->GetResource(&depth_target);
      if (source_color.get() == nullptr || output_color.get() == nullptr ||
          mvs_target.get() == nullptr || depth_target.get() == nullptr)
         return false;

      // A plain R32_FLOAT view over the (typeless) depth history target.
      if (game_device_data.depth_srv.get() == nullptr || game_device_data.depth_srv_owner != depth_target.get())
      {
         game_device_data.depth_srv.reset();
         D3D11_SHADER_RESOURCE_VIEW_DESC depth_srv_desc = {};
         depth_srv_desc.Format = DXGI_FORMAT_R32_FLOAT;
         depth_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
         depth_srv_desc.Texture2D.MipLevels = 1;
         if (FAILED(native_device->CreateShaderResourceView(depth_target.get(), &depth_srv_desc, &game_device_data.depth_srv)))
         {
            if (!game_device_data.sr_failure_logged)
            {
               game_device_data.sr_failure_logged = true;
#if DEVELOPMENT
               DiagLogF("SR: failed to create the depth SRV");
#endif
            }
            return false;
         }
         game_device_data.depth_srv_owner = depth_target.get();
      }

      // The replacement shader writes motion vectors into SV_Target1 (the old TAA history
      // colour target), so that resource is reused as the DLSS motion vector input.

      // Stage 2: the engine renders the scene at "resolution_type" (1600x900 for the
      // Quality-like preset) and presents into a 2560x1440 window, so DLSS has to
      // upscale from the scene size to the output size.
      const UINT out_w = (UINT)device_data.output_resolution.x;
      const UINT out_h = (UINT)device_data.output_resolution.y;

      SR::SettingsData settings_data;
      settings_data.output_width = (out_w != 0) ? out_w : scene_w;
      settings_data.output_height = (out_h != 0) ? out_h : scene_h;
      settings_data.render_width = scene_w;
      settings_data.render_height = scene_h;
      settings_data.dynamic_resolution = false;
      settings_data.hdr = true;
      settings_data.inverted_depth = true;    // the replacement shader outputs 1 = near
      settings_data.mvs_jittered = false;
      settings_data.mvs_x_scale = 1.f;        // MVs are already in pixels
      settings_data.mvs_y_scale = 1.f;
      settings_data.auto_exposure = false;
      // Must be forwarded explicitly: leaving it at 0 means "Default", which on a DLSS 4
      // runtime library resolves to preset K and silently ignores the user's panel choice.
      settings_data.render_preset = dlss_render_preset;

      if (!sr_it->second->UpdateSettings(instance_data, native_device_context, settings_data))
      {
         if (!game_device_data.sr_failure_logged)
         {
            game_device_data.sr_failure_logged = true;
#if DEVELOPMENT
            DiagLogF("SR: UpdateSettings failed (sr_type=%d)", (int)device_data.sr_type);
#endif
            SrLog(3, "SR: UpdateSettings failed (sr_type %d)", (int)device_data.sr_type);
         }
         return false;
      }

      // Run the engine's draw with our replacement shader: it writes the passthrough colour,
      // the untouched history and the normalised depth.
      (*original_draw_dispatch_func)();

      // The output can't be bound while NGX writes to it.
      ID3D11RenderTargetView* no_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      native_device_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, no_rtvs, nullptr);

      SR::SuperResolutionImpl::DrawData draw_data;
      draw_data.source_color = source_color.get();
      draw_data.output_color = output_color.get();
      draw_data.motion_vectors = mvs_target.get();
      draw_data.depth_buffer = depth_target.get();
      draw_data.render_width = scene_w;
      draw_data.render_height = scene_h;
      // Camera planes (DLSS ignores them, FSR 3 linearises depth with them). The engine
      // uses reverse-Z with an effectively infinite far plane (clip.z - clip.w is a
      // constant -0.2 in the TAA pass), so near = 0.2 and far is "very far".
      // FSR.cpp swaps these when inverted_depth is set, so they are given normal semantics.
      draw_data.near_plane = 0.2f;
      draw_data.far_plane = 100000.f;
#if DEVELOPMENT
      // FSR3's debug validation (dev builds only) rejects a zero vertical FOV, and Luma treats
      // 0 as "not supplied". This game never fills it, so give the check a plausible ~57 deg.
      // Release builds keep passing 0, i.e. behaviour is unchanged.
      if (draw_data.vert_fov <= 0.f)
         draw_data.vert_fov = 1.0f;
#endif
      // FSR RCAS strength, from the Luma panel "FSR Sharpness" slider (DLSS ignores it).
      draw_data.user_sharpness = s_fsr_sharpness;
      const LONG cur_frame = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
      if (JitterForcedOff() ||
          (g_jitter_via_matrix && InterlockedCompareExchange(&g_frame_geom_jit_writes[(uint32_t)cur_frame & 15u], 0, 0) == 0))
      {
         draw_data.jitter_x = 0.0f;
         draw_data.jitter_y = 0.0f;
      }
      else
      {
         float jx = game_device_data.jitter_px[0];
         float jy = game_device_data.jitter_px[1];
         float fjx = 0.0f, fjy = 0.0f;
         if (GetFrameJitterPx((uint32_t)cur_frame, fjx, fjy))
         {
            jx = fjx;
            jy = fjy;
         }
         draw_data.jitter_x = jx * g_dlss_jitter_factor;
         draw_data.jitter_y = jy * g_dlss_jitter_factor_y;
      }
      // One frame of history reset right after an in-place graph rebuild (see above).
      draw_data.reset = InterlockedCompareExchange(&s_sr_reset_pending, 0, 0) != 0;
      if (draw_data.reset)
         InterlockedExchange(&s_sr_reset_pending, 0);

      {
         static unsigned int s_logged_preset = ~0u;
         if (s_logged_preset != settings_data.render_preset)
         {
            s_logged_preset = settings_data.render_preset;
            char preset_buffer[256];
            sprintf_s(preset_buffer, "SR: DLSS render preset = %u (0 = Default, 5 = E, 6 = F, 10 = J, 11 = K, 12 = L, 13 = M)",
               settings_data.render_preset);
            reshade::log::message(reshade::log::level::info, preset_buffer);
         }
      }

      const bool drawn = sr_it->second->Draw(instance_data, native_device_context, draw_data);
      const char* sr_name = (sr_it->first == SR::Type::FSR) ? "FSR 3" : (sr_it->first == SR::Type::DLSS ? "DLSS" : "SR");
      if (drawn)
         SrLog(4, "SR: %s is running (%ux%u -> %ux%u, inverted depth, camera motion vectors)", sr_name, scene_w, scene_h, settings_data.output_width, settings_data.output_height);
      else
         SrLog(5, "SR: %s Draw() failed, is the output texture UAV capable?", sr_name);

      ID3D11RenderTargetView* restore_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
         restore_rtvs[i] = rtvs[i].get();
      native_device_context->OMSetRenderTargets(3, restore_rtvs, dsv.get());

      ID3D11ShaderResourceView* restore_srvs[5] = {};
      for (int i = 0; i < 5; ++i)
         restore_srvs[i] = srvs[i].get();
      native_device_context->PSSetShaderResources(0, 5, restore_srvs);

#if DEVELOPMENT
      static int s_sr_log_countdown = 0;
      if (!drawn || --s_sr_log_countdown <= 0)
      {
         (void)drawn;
         s_sr_log_countdown = 120;
         const auto& prev_cam = game_device_data.cam_previous;
         DiagLogF("SR: Draw %s (out %ux%u, jitter %.3f %.3f, prevValid %d, prevPos %.2f %.2f %.2f)",
            drawn ? "ok" : "FAILED", scene_w, scene_h, draw_data.jitter_x, draw_data.jitter_y,
            (int)prev_cam.valid, prev_cam.pos[0], prev_cam.pos[1], prev_cam.pos[2]);
      }
#else
      (void)drawn;
#endif

      // The original draw has already ran, so the pass is consumed even if NGX failed:
      // returning false here would make the framework draw it a second time.
      return true;
   }
#endif // ENABLE_SR

   DrawOrDispatchOverrideType OnDrawOrDispatch(ID3D11Device* native_device, ID3D11DeviceContext* native_device_context, CommandListData& cmd_list_data, DeviceData& device_data, reshade::api::shader_stage stages, const ShaderHashesList<OneShaderPerPipeline>& original_shader_hashes, bool is_custom_pass, bool& updated_cbuffers, std::function<void()>* original_draw_dispatch_func) override
   {
      auto& game_device_data = GetGameDeviceData(device_data);


#if DEVELOPMENT
      // Cost split probe: measures the submit span and our own overhead per draw.
      DiagDrawTimer diag_draw_timer;
#endif

      // ---------------------------------------------------------------------
      // Sub-pixel jitter injection (see the comment above HaltonSeq).
      // D3D11 is a state machine, so the viewport we offset for the previous draw has
      // to be restored before anything else happens.
      // ---------------------------------------------------------------------
      if (game_device_data.vp_offset_applied)
      {
         // Only undo our own offset. The engine may well have set a different viewport
         // in between (character passes use their own), and restoring a stale one would
         // clobber it and break that pass.
         UINT current_count = 1;
         D3D11_VIEWPORT current_vp = {};
         native_device_context->RSGetViewports(&current_count, &current_vp);
         if (current_count == 1 &&
             current_vp.TopLeftX == game_device_data.vp_jittered.TopLeftX &&
             current_vp.TopLeftY == game_device_data.vp_jittered.TopLeftY &&
             current_vp.Width == game_device_data.vp_jittered.Width &&
             current_vp.Height == game_device_data.vp_jittered.Height)
         {
            native_device_context->RSSetViewports(1, &game_device_data.vp_original);
         }
         game_device_data.vp_offset_applied = false;
      }

      const bool is_graphics_draw = original_shader_hashes.HasAny(reshade::api::shader_stage::pixel) || original_shader_hashes.HasAny(reshade::api::shader_stage::vertex);
      // Stage 2: the graph renders below the swapchain size, so every pass that runs at the
      // graph size has to get the same sub-pixel offset (not just the first one), otherwise
      // the buffers stop lining up and DLSS receives jitter it can't undo.
      // NOTE: no depth stencil check on purpose. Every pass that writes at the graph size has
      // to move by the same sub pixel offset, otherwise geometry shifts but the fullscreen
      // post passes that sample it do not, which reads as flicker/misalignment. A uniform
      // shift of the whole frame is exactly what DLSS' jitter compensation undoes.
      if (g_inject_jitter && !g_jitter_via_matrix && is_graphics_draw && !is_custom_pass)
      {
         {
            UINT vp_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
            D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
            native_device_context->RSGetViewports(&vp_count, viewports);

            const unsigned int scene_w = (g_graph_width > 0) ? (unsigned int)g_graph_width : (unsigned int)device_data.render_resolution.x;
            const unsigned int scene_h = (g_graph_height > 0) ? (unsigned int)g_graph_height : (unsigned int)device_data.render_resolution.y;

            if (vp_count == 1 &&
                (unsigned int)viewports[0].Width == scene_w &&
                (unsigned int)viewports[0].Height == scene_h)
            {
               game_device_data.vp_original = viewports[0];
               D3D11_VIEWPORT jittered = viewports[0];
               jittered.TopLeftX += game_device_data.jitter_px[0];
               jittered.TopLeftY += game_device_data.jitter_px[1];
               native_device_context->RSSetViewports(1, &jittered);
               game_device_data.vp_jittered = jittered;
               game_device_data.vp_offset_applied = true;
               game_device_data.jitter_used_this_frame = true;
            }
         }
      }

      // Random pixel shader hash as an example
      static uint32_t pixel_shader_hash_tonemap = Shader::Hash_StrToNum("8B2321A2");

      // Here you can track and customize shader passes by hash, you can do whatever you want in it
      if (!game_device_data.has_drawn_tonemap && original_shader_hashes.Contains(pixel_shader_hash_tonemap, reshade::api::shader_stage::pixel))
      {
         game_device_data.has_drawn_tonemap = true;

         device_data.has_drawn_main_post_processing = true;
      }

      // ---------------------------------------------------------------------
      // DIAG: prove the draw hook runs and dump the TAA pass' real state.
      // ---------------------------------------------------------------------
      static const uint32_t taa_ps_hash = 0xC80536B1;
      static std::atomic<int> s_draw_count = 0;
      static std::mutex s_diag_mutex;
      static std::set<uint32_t> s_seen_ps;
      static int s_taa_hits = 0;

      const int draw_index = s_draw_count.fetch_add(1);
      const bool diag_has_ps = original_shader_hashes.HasAny(reshade::api::shader_stage::pixel);

#if !DEVELOPMENT
      // Release delivery: the same per draw learning mode 24 does in the development build.
      // No plan table, no probes: one b0 query per draw, in the frame the block is patched in,
      // because that is the only configuration that both moves the picture and stays alive.
      if (g_matjit_mode == 24 || g_matjit_mode >= 25)
      {
         const bool need_scene_binds = (g_matjit_mode != 38) || (g_sticky_enable != 2) ||
            (StickyTableLive() == nullptr) || (g_shit_scanning != 0) ||
            (g_sticky_identify != 0) || (g_sweep_sole != 0) ||
            (g_force_sweep_map != 0) || (g_ref_only_rt && g_p42_big_n == 0);
         if (need_scene_binds)
         {
            const LONG draw_index = InterlockedIncrement(&g_patch_draw_index) - 1;
            if (draw_index == 0)
               ResetScenePlan();
            // 24 asks slot 0 only; 25+ needs the slot and the render target of every bind, because
            // the matrix jitter only writes the passes that reach the screen (mode 44).
            if (g_matjit_mode == 24)
               LearnExactCbBindingNocache(native_device_context);
            else
               LearnExactCbBindingSlots(native_device_context);
         }
         else if (g_matjit_mode == 38 && g_sticky_enable == 2)
         {
            StickyTable* lt = StickyTableLive();
            if (lt != nullptr && lt->handle_count > 0 &&
                InterlockedCompareExchange(&g_pass_frame_id, 0, 0) <=
                  InterlockedCompareExchange(&g_ovf_watch_until, 0, 0))
               WatchOverflowCbBindings(native_device_context, lt);
         }
      }
#endif

#if DEVELOPMENT
      // Plan A probe: append this draw to the frame dump while one is open. Queried
      // state is cheap here (only runs for the one frame out of kPassDumpInterval).
      {
         const LONG frame_draw_index = InterlockedIncrement(&g_frame_draw_index) - 1;

         // Mode 8: what the scene VS binds (handle + first) is a property of the draw index,
         // so it comes out of the plan instead of a query per draw (see SceneDrawPlan). The
         // two probes use the same plan: they report what the sweep found.
         if ((g_matjit_mode == 8 || g_matjit_mode == 9 || g_matjit_mode == 10 || g_matjit_mode == 15 ||
            g_matjit_mode == 13 || g_matjit_mode == 16 || g_matjit_mode == 17 || g_matjit_mode == 18 ||
            g_matjit_mode == 19 || g_matjit_mode == 20 || g_matjit_mode == 21 || g_matjit_mode == 22 ||
            g_matjit_mode == 23) && ScenePlanWants(frame_draw_index))
            LearnSceneDrawPlan(native_device_context, frame_draw_index);

         // Mode 24: the A4 delivery without the plan. Every draw is asked for its b0 in the same
         // frame its block gets patched, because the plan's (handle, first) drifts from frame to
         // frame: mode 8, since A5 reads it out of the table, no longer moves the picture at all.
         NoteDiagThread(g_diag_draw_threads);
         if (g_matjit_mode == 24 || (g_matjit_mode >= 25 && g_matjit_mode <= 30) ||
            g_matjit_mode == 32 || g_matjit_mode == 33 || g_matjit_mode == 34 ||
            g_matjit_mode == 35 || g_matjit_mode == 36 || g_matjit_mode == 37 ||
            g_matjit_mode == 38 || g_matjit_mode == 40)
         {
            const bool need_scene_binds = (g_matjit_mode != 38) || (g_sticky_enable != 2) ||
               (StickyTableLive() == nullptr) || (g_shit_scanning != 0) ||
               (g_sticky_identify != 0) || (g_sweep_sole != 0) ||
               (g_force_sweep_map != 0) || (g_ref_only_rt && g_p42_big_n == 0);
            if (need_scene_binds)
            {
               if (frame_draw_index == 0)
               {
                  // A big change in draw count means the scene changed and the memoised verdicts
                  // may belong to a different set of blocks.
                  ResetScenePlan();
               }
               g_diag_phase.stage = 1;
               g_diag_phase.frame = g_pass_frame_id;
               g_diag_phase.draw = frame_draw_index;
               // 25-30 ask every vertex slot and remember the pass, 24 asks slot 0 only.
               if (g_matjit_mode >= 25)
                  LearnExactCbBindingSlots(native_device_context);
               else
                  LearnExactCbBindingNocache(native_device_context);
               g_diag_phase.stage = 0;
               g_scene_plan_draws = frame_draw_index + 1;
            }
         }
         g_cur_draw_index = frame_draw_index;

         // Mode 12: cost probe only. Asks every draw for its b0 (no viewport query, the
         // filter is "is this one of the pinned pool handles") and counts the hits, so the
         // price of the per draw query that a rebind based delivery would need is known
         // before building it.
         if (g_matjit_mode == 12)
            ProbeCbQueryCost(native_device_context);

         if (g_matjit_mode == 31)
            ProbeViewportHistogram(native_device_context);

         // Mode 13/16 deliver the shift from our own constant buffer; that has to happen
         // around the draw itself, so it runs at the end of this function (WrapRebindDraw).

         if (g_pass_dump_file != nullptr)
         {
            com_ptr<ID3D11RenderTargetView> dump_rtvs[3];
            com_ptr<ID3D11DepthStencilView> dump_dsv;
            native_device_context->OMGetRenderTargets(3, &dump_rtvs[0], &dump_dsv);

            com_ptr<ID3D11ShaderResourceView> dump_s0;
            native_device_context->PSGetShaderResources(0, 1, &dump_s0);

            UINT vp_count = 1;
            D3D11_VIEWPORT vp = {};
            native_device_context->RSGetViewports(&vp_count, &vp);

            fprintf(g_pass_dump_file, "D %3ld ps=%08X vs=%08X p=%d",
               (long)frame_draw_index,
               diag_has_ps ? original_shader_hashes.pixel_shaders[0] : 0u,
               original_shader_hashes.HasAny(reshade::api::shader_stage::vertex) ? original_shader_hashes.vertex_shaders[0] : 0u,
               (int)cmd_list_data.is_primary);
            PassDumpView(g_pass_dump_file, "rt0", dump_rtvs[0].get(), false);
            PassDumpView(g_pass_dump_file, "rt1", dump_rtvs[1].get(), false);
            PassDumpView(g_pass_dump_file, "rt2", dump_rtvs[2].get(), false);
            PassDumpView(g_pass_dump_file, "ds", dump_dsv.get(), true);
            PassDumpView(g_pass_dump_file, "s0", dump_s0.get(), false);
            // A1 probe: which vertex side constant buffer does this draw see? Printed as
            // ptr#first+num so the offline script can group draws without knowing the pool.
            ID3D11Buffer* raw_vcb[4] = {};
            UINT vcb_first[4] = {};
            UINT vcb_num[4] = {};
            com_ptr<ID3D11DeviceContext1> dump_ctx1;
            native_device_context->QueryInterface(&dump_ctx1);
            if (dump_ctx1.get() != nullptr)
               dump_ctx1->VSGetConstantBuffers1(0, 4, &raw_vcb[0], vcb_first, vcb_num);
            else
               native_device_context->VSGetConstantBuffers(0, 4, &raw_vcb[0]);

            if (vp_count == 1)
               fprintf(g_pass_dump_file, " vp=%.0fx%.0f+%.0f+%.0f", vp.Width, vp.Height, vp.TopLeftX, vp.TopLeftY);
            for (int slot = 0; slot < 4; ++slot)
               fprintf(g_pass_dump_file, " vcb%d=%p#%u+%u", slot,
                  (void*)raw_vcb[slot], vcb_first[slot], vcb_num[slot]);
            fprintf(g_pass_dump_file, "%s\n", is_custom_pass ? " CUSTOM" : "");

            // A1 probe, part 2: do NOT read the buffers here. A blocking Map in the middle
            // of the frame is exactly the 4 ms stall stage 3 removed, and with a dozen of
            // them the game can wedge. Only remember the interesting bindings; the copy
            // happens at the next present, with the GPU idle (see FlushPendingCbCopies).
            {
               const unsigned int graph_w = (unsigned int)g_graph_width;
               const unsigned int graph_h = (unsigned int)g_graph_height;
               const bool scene_sized = (vp_count == 1 && graph_w > 0 &&
                  (unsigned int)vp.Width == graph_w && (unsigned int)vp.Height == graph_h);
               if (scene_sized && dump_dsv.get() != nullptr)
               {
                  for (int slot = 0; slot < 4 && g_cb_dump_count < 8; ++slot)
                  {
                     if (raw_vcb[slot] == nullptr || vcb_num[slot] == 0)
                        continue;
                     const uint64_t key = ((uint64_t)(uintptr_t)raw_vcb[slot] << 20) ^ ((uint64_t)vcb_first[slot] << 4) ^ vcb_num[slot];
                     if (!g_cb_dump_keys.insert(key).second)
                        continue;
                     PendingCbCopy rec;
                     rec.buffer = raw_vcb[slot];
                     rec.first = vcb_first[slot];
                     rec.num = vcb_num[slot];
                     rec.max_bytes = 1024;
                     rec.tag = "VCB";
                     rec.draw = (long)frame_draw_index;
                     rec.slot = slot;
                     g_pending_cb_copies.push_back(std::move(rec));
                     ++g_cb_dump_count;
                  }
               }

               // The TAA pass' own cb0, same frame, is the reference the VS blocks get
               // matched against: the only buffer whose layout is already decoded (c23 =
               // ViewProj), so it tells us what the matrix we are hunting looks like.
               if (diag_has_ps && original_shader_hashes.pixel_shaders[0] == taa_ps_hash && !g_taa_cb_dumped)
               {
                  ID3D11Buffer* raw_pcb = nullptr;
                  UINT pcb_first = 0;
                  UINT pcb_num = 0;
                  com_ptr<ID3D11DeviceContext1> pctx1;
                  native_device_context->QueryInterface(&pctx1);
                  if (pctx1.get() != nullptr)
                     pctx1->PSGetConstantBuffers1(0, 1, &raw_pcb, &pcb_first, &pcb_num);
                  else
                     native_device_context->PSGetConstantBuffers(0, 1, &raw_pcb);
                  if (raw_pcb != nullptr)
                  {
                     g_taa_cb_dumped = true;
                     PendingCbCopy rec;
                     rec.buffer = raw_pcb;
                     rec.first = pcb_first;
                     rec.num = pcb_num;
                     rec.max_bytes = 4096;
                     rec.tag = "TCB";
                     rec.draw = (long)frame_draw_index;
                     rec.slot = 0;
                     g_pending_cb_copies.push_back(std::move(rec));
                     raw_pcb->Release();
                  }
               }
            }

            for (int slot = 0; slot < 4; ++slot)
               if (raw_vcb[slot] != nullptr)
                  raw_vcb[slot]->Release();
         }
      }
#endif

#if DEVELOPMENT
      if (draw_index == 0)
      {
         DiagLogF("DIAG hook alive. primary=%d custom=%d render=%.0fx%.0f output=%.0fx%.0f",
            (int)cmd_list_data.is_primary, (int)is_custom_pass,
            device_data.render_resolution.x, device_data.render_resolution.y,
            device_data.output_resolution.x, device_data.output_resolution.y);
      }

      if (diag_has_ps)
      {
         const uint32_t ps_hash = original_shader_hashes.pixel_shaders[0];
         std::lock_guard<std::mutex> lock(s_diag_mutex);
         if (s_seen_ps.size() < 300 && s_seen_ps.insert(ps_hash).second)
         {
            DiagLogF("DIAG new ps %08X at draw %d", ps_hash, draw_index);

            // Stage 2: every pass that writes more pixels than the scene is rendering at is a
            // candidate for the engine's internal upscale (where DLSS has to run).
            com_ptr<ID3D11RenderTargetView> probe_rtv;
            native_device_context->OMGetRenderTargets(1, &probe_rtv, nullptr);
            if (probe_rtv.get() != nullptr)
            {
               com_ptr<ID3D11Resource> rtv_resource;
               probe_rtv->GetResource(&rtv_resource);
               com_ptr<ID3D11Texture2D> rtv_texture;
               if (rtv_resource.get() != nullptr && SUCCEEDED(rtv_resource->QueryInterface(&rtv_texture)))
               {
                  D3D11_TEXTURE2D_DESC rtv_desc = {};
                  rtv_texture->GetDesc(&rtv_desc);
                  {
                     char probes[256];
                     probes[0] = 0;
                     ID3D11ShaderResourceView* raw_probe_srvs[4] = {};
                     native_device_context->PSGetShaderResources(0, 4, raw_probe_srvs);
                     for (int slot = 0; slot < 4; ++slot)
                     {
                        com_ptr<ID3D11ShaderResourceView> srv = AdoptComPtr(raw_probe_srvs[slot]);
                        if (srv.get() == nullptr)
                           continue;
                        com_ptr<ID3D11Resource> srv_resource;
                        srv->GetResource(&srv_resource);
                        com_ptr<ID3D11Texture2D> srv_texture;
                        if (srv_resource.get() == nullptr || FAILED(srv_resource->QueryInterface(&srv_texture)))
                           continue;
                        D3D11_TEXTURE2D_DESC srv_desc = {};
                        srv_texture->GetDesc(&srv_desc);
                        char temp[64];
                        sprintf_s(temp, " s%d=%ux%u", slot, srv_desc.Width, srv_desc.Height);
                        strcat_s(probes, temp);
                     }
                     DiagLogF("DIAG pass ps %08X rtv %ux%u%s", ps_hash, rtv_desc.Width, rtv_desc.Height, probes);
                  }
               }
            }
         }
      }

      if (diag_has_ps && original_shader_hashes.Contains(taa_ps_hash, reshade::api::shader_stage::pixel))
      {
         const int hit = ++s_taa_hits;
         if (g_taa_dump && hit <= 3)
         {
            com_ptr<ID3D11RenderTargetView> rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
            com_ptr<ID3D11DepthStencilView> dsv;
            native_device_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, &rtvs[0], &dsv);

            unsigned int w = 0, h = 0;
            const DXGI_FORMAT fmt0 = DiagViewFormat(rtvs[0].get(), &w, &h);
            DiagLogF("DIAG TAA hit %d draw %d primary %d | rtv0 %s %ux%u | rtv1 %s | rtv2 %s | jitterPx %.3f %.3f applied %d",
               hit, draw_index, (int)cmd_list_data.is_primary,
               DiagFmtName(fmt0), w, h,
               DiagFmtName(DiagViewFormat(rtvs[1].get())),
               DiagFmtName(DiagViewFormat(rtvs[2].get())),
               game_device_data.jitter_px[0], game_device_data.jitter_px[1],
               (int)game_device_data.jitter_used_this_frame);

            com_ptr<ID3D11ShaderResourceView> srvs[8];
            native_device_context->PSGetShaderResources(0, 8, &srvs[0]);
            for (int i = 0; i < 4; ++i)
            {
               if (srvs[i].get() == nullptr)
                  continue;
               unsigned int sw = 0, sh = 0;
               const DXGI_FORMAT sfmt = DiagViewFormat(srvs[i].get(), &sw, &sh);
               DiagLogF("DIAG   srv%d %s %ux%u", i, DiagFmtName(sfmt), sw, sh);
            }

            std::vector<float> cb_data;
            UINT cb_first = 0, cb_num = 0;
            if (DiagReadPSConstantBuffer(native_device_context, cb_data, cb_first, cb_num))
            {
               DiagLogF("DIAG   cb0 first=%u num=%u floats=%d", cb_first, cb_num, (int)cb_data.size());
               if (cb_data.size() >= 24)
               {
                  DiagLogF("DIAG   jitter = %.9e %.9e | camPos %.3f %.3f %.3f | front %.3f %.3f %.3f",
                     cb_data[20], cb_data[21], cb_data[4], cb_data[5], cb_data[6],
                     cb_data[16], cb_data[17], cb_data[18]);
               }
               if (cb_data.size() >= 96)
               {
                  DiagLogF("DIAG   prevviewproj[60..63] = %.5f %.5f %.5f %.5f",
                     cb_data[60], cb_data[61], cb_data[62], cb_data[63]);
                  DiagLogF("DIAG   viewproj[92..95] = %.5f %.5f %.5f %.5f",
                     cb_data[92], cb_data[93], cb_data[94], cb_data[95]);
               }
               // Full dump for the first few hits: the doc's cbuffer layout was decoded by
               // eye from RenderDoc, this confirms it byte by byte (and finds the jitter).
               if (hit <= 1)
               {
                  for (size_t i = 0; i + 3 < cb_data.size(); i += 4)
                  {
                     DiagLogF("DIAG   cb[%3d] % .6e % .6e % .6e % .6e", (int)i,
                        cb_data[i], cb_data[i + 1], cb_data[i + 2], cb_data[i + 3]);
                  }
               }
            }
            else
            {
               DiagLogF("DIAG   cb0 read FAILED first=%u num=%u", cb_first, cb_num);
            }
         }
      }

#endif // DEVELOPMENT

      // Cache this frame's camera basis. The shader reads the "current" camera straight
      // from the engine's own cbuffer, but the previous frame can't be recovered from the
      // GPU, so it is carried over to the next frame through Luma's instance cbuffer.
#if DEVELOPMENT
      // Remember which buffer the TAA pass reads slot 0 from, so the upload probe can
      // recognise it (the draw happens after the upload, so it is learned one frame late).
      if (diag_has_ps && original_shader_hashes.Contains(taa_ps_hash, reshade::api::shader_stage::pixel))
      {
         com_ptr<ID3D11Buffer> probe_cb;
         com_ptr<ID3D11DeviceContext1> probe_ctx1;
         native_device_context->QueryInterface(&probe_ctx1);
         UINT probe_first = 0, probe_num = 0;
         if (probe_ctx1.get() != nullptr)
            probe_ctx1->PSGetConstantBuffers1(0, 1, &probe_cb, &probe_first, &probe_num);
         else
            native_device_context->PSGetConstantBuffers(0, 1, &probe_cb);
         g_cam_cb_native = (LONG64)(uintptr_t)probe_cb.get();
      }
#endif

      // The reference matrix is the only thing mode 38 needs that the engine does not hand over
      // for free, so the readback is on whenever the matrix carries the jitter - no file needed.
      // Taking it every frame is what makes the patch independent of Binaries/camread.txt; the
      // cost (4-7 ms) only appears while the jitter is enabled.
      // Once the sticky path has identified a block it supplies the reference itself, so the
      // readback can stop - that is the whole point of the jitsticky.txt experiment: same
      // coverage as the readback path, without paying 4-7 ms per frame for it.
      const bool sticky_supplies_ref = (g_sticky_enable == 1 && g_sticky_n > 0) ||
         (g_sticky_enable == 2 && g_matjit_mode == 38 && StickyTableLive() != nullptr);
      // 98: double guard - if HandleRefreshRef already latched this frame's VP(frame), skip the
      // 1-frame-lag TAA GPU readback so it does not overwrite the fresh reference matrix.
      const bool ref_latched_this_frame = sticky_supplies_ref && g_rescan_store == 0 &&
         !g_cam_readback &&
         InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0) == g_pass_frame_id;
      if (!ref_latched_this_frame &&
          (g_cam_readback || g_cam_readback_forced != 0 ||
           ((g_jitter_via_matrix && g_inject_jitter) && !sticky_supplies_ref)) &&
          diag_has_ps && original_shader_hashes.Contains(taa_ps_hash, reshade::api::shader_stage::pixel))
      {
         std::vector<float> cam_data;
         UINT cam_first = 0, cam_num = 0;
         if (DiagReadPSConstantBuffer(native_device_context, cam_data, cam_first, cam_num) && cam_data.size() >= 20)
         {
            memcpy(game_device_data.cam_current.pos, &cam_data[4], sizeof(float) * 4);
            memcpy(game_device_data.cam_current.right, &cam_data[8], sizeof(float) * 4);
            memcpy(game_device_data.cam_current.up, &cam_data[12], sizeof(float) * 4);
            memcpy(game_device_data.cam_current.front, &cam_data[16], sizeof(float) * 4);
            game_device_data.cam_current.valid = true;
            memcpy(g_taa_cam, &cam_data[4], sizeof(float) * 16);
            InterlockedExchange(&g_taa_cam_valid, 1);
            {
               int n = (int)cam_data.size();
               if (n > kTaaCbMax)
                  n = kTaaCbMax;
               memcpy(g_taa_cb, cam_data.data(), sizeof(float) * (size_t)n);
               // 65: the readback overwrites window 60 too, so publish it before the length that
               // makes the patch paths use it.
               // 89: unjitter a local copy so TAA readback and StickyTableRefreshRef produce
               // bit-consistent unjittered refs.
               // 92: cb0[23..26] (float 92..107) holds current-frame wCameraViewProj stored
               // transposed (M*v); prefer it over float 60 (TemporalAAPrevViewProj) when valid
               // so TAA readback lag drops from 2 frames to 1 frame.
               if (n >= kRefWindow + 16)
               {
                  float pub[16];
                  bool got_cur_vp = false;
                  if (n >= 108)
                  {
                     float cur_vp[16];
                     for (int r = 0; r < 4; ++r)
                        for (int c = 0; c < 4; ++c)
                           cur_vp[r * 4 + c] = g_taa_cb[92 + c * 4 + r];
                     if (IsValidViewProj(cur_vp))
                     {
                        memcpy(pub, cur_vp, sizeof(pub));
                        got_cur_vp = true;
                     }
                  }
                  if (!got_cur_vp)
                     memcpy(pub, g_taa_cb + kRefWindow, sizeof(pub));
                  if (IsValidViewProj(pub))
                  {
                     UnjitterViewProj(pub);
                     memcpy(g_taa_cb + kRefWindow, pub, sizeof(pub));
                     RecordJitHist(pub);
                  }
                  PublishJitRef(pub);
               }
               InterlockedExchange(&g_taa_cb_len, n);
            }
         }
      }

      // ---------------------------------------------------------------------
      // Stage 2: the TAA pass now only feeds the final upscale.
      // ---------------------------------------------------------------------
      if (diag_has_ps && original_shader_hashes.Contains(taa_ps_hash, reshade::api::shader_stage::pixel))
      {
         // Runs the engine's draw with the replacement shader (colour + MVs + depth) and
         // mirrors the two auxiliary targets before the render target pool recycles them.
         if (CaptureUpscaleInputs(native_device, native_device_context, game_device_data, cmd_list_data, device_data, updated_cbuffers, original_draw_dispatch_func))
            return DrawOrDispatchOverrideType::Replaced;
      }

      // Stage 2b: fallback depth + camera capture for maps/cutscenes that skip 0xC80536B1.
      static const uint32_t fallback_linear_depth_ps_hash = 0x60F2C502u;
      static const uint32_t fallback_depth_cam_ps_hash = 0xA7BA72E0u;
      if (g_enable_sr && device_data.sr_type != SR::Type::None && cmd_list_data.is_primary && diag_has_ps)
      {
         const LONG cur_f_fb = InterlockedCompareExchange(&g_pass_frame_id, 0, 0);
         const bool taa_recent = (cur_f_fb - game_device_data.upscale.last_taa_frame) <= 2;
         if (!taa_recent)
         {
            const bool want_fb_ref = !ref_latched_this_frame &&
               (g_cam_readback || g_cam_readback_forced != 0 ||
                ((g_jitter_via_matrix && g_inject_jitter) && !sticky_supplies_ref));
            if (want_fb_ref && original_shader_hashes.Contains(fallback_linear_depth_ps_hash, reshade::api::shader_stage::pixel))
            {
               std::vector<float> ld_data;
               UINT ld_first = 0, ld_num = 0;
               if (DiagReadPSConstantBuffer(native_device_context, ld_data, ld_first, ld_num) && ld_data.size() >= 2 &&
                   ld_data[0] > 1e-3f && ld_data[1] > ld_data[0] + 1.0f && ld_data[1] < 1e7f)
               {
                  game_device_data.upscale.fallback_near = ld_data[0];
                  game_device_data.upscale.fallback_far = ld_data[1];
               }
            }
            if (original_shader_hashes.Contains(fallback_depth_cam_ps_hash, reshade::api::shader_stage::pixel))
            {
               CaptureFallbackDepthAndCamera(native_device, native_device_context, game_device_data, want_fb_ref);
            }
         }
      }

      // Skip the 0x7E26891A hard-threshold 4-neighbour filter while SR is active and the scene
      // is captured: copies s0 onto rt0 when the two textures match in size and format,
      // otherwise the original draw runs untouched.
      static const uint32_t post_taa_firefly_ps_hash = 0x7E26891Au;
      if (g_enable_sr && device_data.sr_type != SR::Type::None &&
          (game_device_data.upscale.captured ||
           (game_device_data.upscale.fallback_depth_ready && s_sr_cooldown_frames <= 0 && !game_device_data.upscale.fallback_mv_cs_failed)) &&
          diag_has_ps && original_shader_hashes.Contains(post_taa_firefly_ps_hash, reshade::api::shader_stage::pixel))
      {
         ID3D11ShaderResourceView* raw_post_taa_src = nullptr;
         native_device_context->PSGetShaderResources(0, 1, &raw_post_taa_src);
         com_ptr<ID3D11ShaderResourceView> post_taa_src_srv = AdoptComPtr(raw_post_taa_src);
         com_ptr<ID3D11RenderTargetView> post_taa_rtv;
         native_device_context->OMGetRenderTargets(1, &post_taa_rtv, nullptr);
         if (post_taa_src_srv.get() != nullptr && post_taa_rtv.get() != nullptr)
         {
            com_ptr<ID3D11Resource> post_taa_src_res;
            com_ptr<ID3D11Resource> post_taa_rt_res;
            post_taa_src_srv->GetResource(&post_taa_src_res);
            post_taa_rtv->GetResource(&post_taa_rt_res);
            com_ptr<ID3D11Texture2D> s0_tex;
            com_ptr<ID3D11Texture2D> rt0_tex;
            if (post_taa_src_res.get() != nullptr && post_taa_rt_res.get() != nullptr &&
                SUCCEEDED(post_taa_src_res->QueryInterface(&s0_tex)) &&
                SUCCEEDED(post_taa_rt_res->QueryInterface(&rt0_tex)))
            {
               D3D11_TEXTURE2D_DESC s0_desc = {};
               D3D11_TEXTURE2D_DESC rt0_desc = {};
               s0_tex->GetDesc(&s0_desc);
               rt0_tex->GetDesc(&rt0_desc);
               if (s0_desc.Width == rt0_desc.Width &&
                   s0_desc.Height == rt0_desc.Height &&
                   s0_desc.Format == rt0_desc.Format)
               {
                  native_device_context->CopyResource(rt0_tex.get(), s0_tex.get());
                  return DrawOrDispatchOverrideType::Replaced;
               }
            }
         }
      }

      // The engine's own "graph size -> swapchain size" blit, hijacked to run DLSS instead.
      static const uint32_t final_composite_ps_hash = 0xC0858664;
      if (diag_has_ps && original_shader_hashes.Contains(final_composite_ps_hash, reshade::api::shader_stage::pixel))
      {
         if (RunFinalUpscale(native_device, native_device_context, device_data, game_device_data, original_draw_dispatch_func))
            return DrawOrDispatchOverrideType::Replaced;
         // When SR is skipped (e.g. EnableSR=0 Native 4K HDR, cooldown, or menu), still bind tDisplay
         // so Composite_0xC0858664 applies the exact same [Luma HDR] PaperWhite/PeakWhite/Contrast/Gamma/Tonemap.
         // Input here is the game's gamma 2.2 surface (not linearized by RunFinalUpscale).
         if (original_draw_dispatch_func != nullptr)
         {
            ID3D11ShaderResourceView* params_srv = UpdateAndGetCompositeParamsSRV(
               native_device, native_device_context, game_device_data.upscale, false);
            if (params_srv != nullptr)
            {
               ID3D11ShaderResourceView* prev_srv1 = nullptr;
               native_device_context->PSGetShaderResources(1, 1, &prev_srv1);
               native_device_context->PSSetShaderResources(1, 1, &params_srv);
               (*original_draw_dispatch_func)();
               native_device_context->PSSetShaderResources(1, 1, &prev_srv1);
               if (prev_srv1 != nullptr)
                  prev_srv1->Release();
               return DrawOrDispatchOverrideType::Replaced;
            }
         }
      }

#if DEVELOPMENT
      // Mode 13/16: bind our own copy, let the draw run, put the engine's binding back.
      if ((g_matjit_mode == 13 || g_matjit_mode == 16 || g_matjit_mode == 17 || g_matjit_mode == 19 ||
         g_matjit_mode == 20 || g_matjit_mode == 21) &&
         original_draw_dispatch_func != nullptr &&
         WrapRebindDraw(native_device, native_device_context, g_cur_draw_index, original_draw_dispatch_func))
         return DrawOrDispatchOverrideType::Replaced;
#endif
      return DrawOrDispatchOverrideType::None; // Don't cancel the original draw call
   }
   // DIAG (HDR): mirror the composite target back and describe what is actually in it.
   // The replacement composite PS stamps its cb13 view into the top left corner (see
   // Composite_0xC0858664.ps_5_0.hlsl), so one read back answers both "did our shader run"
   // and "what paper white / display mode did it see".
   static float DiagHalfToFloat(unsigned short h)
   {
      const unsigned int sign = (h & 0x8000u) ? 0x80000000u : 0u;
      unsigned int exponent = (h >> 10) & 0x1Fu;
      unsigned int mantissa = h & 0x3FFu;
      unsigned int bits = 0;
      if (exponent == 0)
      {
         if (mantissa == 0)
         {
            bits = sign;
         }
         else
         {
            int e = 127 - 15 + 1;
            while ((mantissa & 0x400u) == 0)
            {
               mantissa <<= 1;
               --e;
            }
            mantissa &= 0x3FFu;
            bits = sign | ((unsigned int)e << 23) | (mantissa << 13);
         }
      }
      else if (exponent == 31)
      {
         bits = sign | 0x7F800000u | (mantissa << 13);
      }
      else
      {
         bits = sign | ((exponent - 15 + 127) << 23) | (mantissa << 13);
      }
      float value = 0.f;
      memcpy(&value, &bits, sizeof(value));
      return value;
   }

   static UINT DiagBytesPerPixel(DXGI_FORMAT format)
   {
      switch (format)
      {
      case DXGI_FORMAT_R16G16B16A16_FLOAT: return 8;
      case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
      case DXGI_FORMAT_R10G10B10A2_UNORM: return 4;
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return 4;
      default: return 0;
      }
   }

   // Decodes one pixel of the staging texture into linear-ish floats.
   static bool DiagDecodePixel(DXGI_FORMAT format, const uint8_t* pixel, float out[4])
   {
      switch (format)
      {
      case DXGI_FORMAT_R16G16B16A16_FLOAT:
      {
         const unsigned short* h = reinterpret_cast<const unsigned short*>(pixel);
         for (int i = 0; i < 4; ++i)
            out[i] = DiagHalfToFloat(h[i]);
         return true;
      }
      case DXGI_FORMAT_R32G32B32A32_FLOAT:
         memcpy(out, pixel, sizeof(float) * 4);
         return true;
      case DXGI_FORMAT_R10G10B10A2_UNORM:
      {
         unsigned int packed = 0;
         memcpy(&packed, pixel, sizeof(packed));
         out[0] = (float)(packed & 0x3FFu) / 1023.f;
         out[1] = (float)((packed >> 10) & 0x3FFu) / 1023.f;
         out[2] = (float)((packed >> 20) & 0x3FFu) / 1023.f;
         out[3] = (float)((packed >> 30) & 0x3u) / 3.f;
         return true;
      }
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
         out[0] = (float)pixel[0] / 255.f;
         out[1] = (float)pixel[1] / 255.f;
         out[2] = (float)pixel[2] / 255.f;
         out[3] = (float)pixel[3] / 255.f;
         return true;
      default:
         return false;
      }
   }

   static void DiagLogCompositeTarget(ID3D11Device* device, ID3D11DeviceContext* ctx,
      ID3D11Texture2D* source, com_ptr<ID3D11Texture2D>& staging)
   {
      if (device == nullptr || ctx == nullptr || source == nullptr)
         return;

      D3D11_TEXTURE2D_DESC source_desc = {};
      source->GetDesc(&source_desc);
      if (source_desc.SampleDesc.Count != 1 || source_desc.Width < 16 || source_desc.Height < 16)
         return;

      D3D11_TEXTURE2D_DESC staging_desc = source_desc;
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.BindFlags = 0;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      staging_desc.MiscFlags = 0;
      staging_desc.MipLevels = 1;

      if (staging.get() != nullptr)
      {
         D3D11_TEXTURE2D_DESC have = {};
         staging->GetDesc(&have);
         if (have.Width != staging_desc.Width || have.Height != staging_desc.Height || have.Format != staging_desc.Format)
            staging.reset();
      }
      if (staging.get() == nullptr && FAILED(device->CreateTexture2D(&staging_desc, nullptr, &staging)))
      {
         DiagLogF("HDRDIAG: staging create failed (%ux%u fmt=%u)", source_desc.Width, source_desc.Height, (unsigned)source_desc.Format);
         return;
      }

      ctx->CopyResource(staging.get(), source);

      D3D11_MAPPED_SUBRESOURCE mapped = {};
      if (FAILED(ctx->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped)))
      {
         DiagLogF("HDRDIAG: map failed");
         return;
      }

      const UINT bytes_per_pixel = DiagBytesPerPixel(source_desc.Format);
      if (bytes_per_pixel == 0)
      {
         ctx->Unmap(staging.get(), 0);
         DiagLogF("HDRDIAG: unsupported format %u", (unsigned)source_desc.Format);
         return;
      }

      const UINT stride = 16; // every 16th pixel in both axes, enough for min/max/mean
      double sum[3] = { 0, 0, 0 };
      float lo[3] = { 1e9f, 1e9f, 1e9f };
      float hi[3] = { -1e9f, -1e9f, -1e9f };
      long long samples = 0;
      long long above_one = 0;
      for (UINT y = 0; y < source_desc.Height; y += stride)
      {
         const uint8_t* row = reinterpret_cast<const uint8_t*>(mapped.pData) + (size_t)y * mapped.RowPitch;
         for (UINT x = 0; x < source_desc.Width; x += stride)
         {
            float rgba[4] = {};
            if (!DiagDecodePixel(source_desc.Format, row + (size_t)x * bytes_per_pixel, rgba))
               continue;
            for (int c = 0; c < 3; ++c)
            {
               sum[c] += rgba[c];
               lo[c] = (std::min)(lo[c], rgba[c]);
               hi[c] = (std::max)(hi[c], rgba[c]);
            }
            const float peak = (std::max)(rgba[0], (std::max)(rgba[1], rgba[2]));
            if (peak > 1.f)
               ++above_one;
            ++samples;
         }
      }

      float corner[4] = {};
      float center[4] = {};
      {
         const uint8_t* row = reinterpret_cast<const uint8_t*>(mapped.pData);
         DiagDecodePixel(source_desc.Format, row + 4 * bytes_per_pixel, corner);
         const uint8_t* middle_row = row + (size_t)(source_desc.Height / 2) * mapped.RowPitch;
         DiagDecodePixel(source_desc.Format, middle_row + (size_t)(source_desc.Width / 2) * bytes_per_pixel, center);
      }

      ctx->Unmap(staging.get(), 0);

      if (samples == 0)
         return;
      DiagLogF("HDRDIAG: target=%ux%u fmt=%u samples=%lld | R %.4f..%.4f avg %.4f | G %.4f..%.4f avg %.4f | B %.4f..%.4f avg %.4f | >1.0 %.1f%%",
         source_desc.Width, source_desc.Height, (unsigned)source_desc.Format, samples,
         lo[0], hi[0], sum[0] / (double)samples,
         lo[1], hi[1], sum[1] / (double)samples,
         lo[2], hi[2], sum[2] / (double)samples,
         100.0 * (double)above_one / (double)samples);
      // Marker: DisplayMode * 0.25, paper white / 4096, peak white / 4096.
      DiagLogF("HDRDIAG: probe pixel=(%.4f %.4f %.4f %.4f) -> mode=%.2f paper=%.1f peak=%.1f | center=(%.4f %.4f %.4f)",
         corner[0], corner[1], corner[2], corner[3], corner[0] * 4.f, corner[1] * 4096.f, corner[2] * 4096.f,
         center[0], center[1], center[2]);
   }

   // One place for "which writer does this matjit mode select". The release reader used to skip
   // this entirely, so a released build could set the mode without the flags the mode needs
   // (44 without the column shift writes a shear, not a translation). 39..46 are aliases of 38
   // with different flags and are folded into 38 here, so the unmap hook only has to know 38.
   static void ApplyMatJitModeSettings(int mode)
   {
      if (mode < 0 || mode > 46)
         mode = 0;
      g_ref_swap_axes = (mode == 39);
      g_ref_column_shift = (mode == 41 || mode == 43 || mode == 44 || mode == 45 || mode == 46);
      g_ref_only_rt = (mode == 42 || mode == 43 || mode == 44 || mode == 45);
      g_p42_pair_big = (mode == 44 || mode == 45);
      g_p42_all = (mode == 45);
      g_patch_every_map = (mode == 15 || mode == 22 || mode == 23 || mode == 32 ||
         mode == 34 || mode == 35 || mode == 38 || mode == 44 || mode == 45 || mode == 46);
      if (mode == 39 || mode == 41 || mode == 42 || mode == 43 || mode == 44 ||
         mode == 45 || mode == 46)
         mode = 38;
      g_v2_require_pos = (mode == 35) ? 1 : 0;
      InterlockedExchange(&g_matjit_mode, mode);
   }

   // Frame boundary half of the sticky delivery: staleness, the identification window and its
   // commit, and the "retry later" timer. Runs once per frame from OnPresent in both builds.
   // 73: frame boundary half of the tabgate experiment (see g_tab_gate). Runs after the tdf line of
   // the frame that just ended - gs= / ok= there describe that frame - and sets g_gate_ok for the
   // frame that starts now. Caller guarantees StickyTableLive() != nullptr. Never on the hook path.
   //   mode 1: per entry, g_gate_cov = frames covered / g_gate_wrt = of which the block held the
   //           reference, since the entry's last verdict. Once cov >= kGateCovMin the entry is
   //           allowed iff wrt/cov >= 0.8 and both counters restart; below that it keeps its bit.
   //           A new table generation (entry k is another block then) clears counters and bits, so
   //           nothing is written until every entry has been rated once (~40 covered frames).
   //   mode 2: the reference (the two elements the tdf line prints as rf) is compared with the
   //           previous boundary's; identical = camera static = no entry allowed, else all are.
   static void StickyGateTick(void)
   {
      if (g_tab_gate == 0)
      {
         // Product mode: the delivery touches nothing. Drop the history so the next switch on
         // starts clean, and the gs count when no per frame line consumes it.
         InterlockedExchange(&g_gate_tg, -1);
         InterlockedExchange(&g_gate_rf_valid, 0);
         if (g_tablediag != 2)
            InterlockedExchange(&g_gate_skipped, 0);
         return;
      }
      StickyTable* gt = StickyTableLive();
      const LONG gn = (gt->n < kStickyTableMax) ? gt->n : kStickyTableMax;
      LONG okc = 0;
      if (g_tab_gate == 1)
      {
         if (g_gate_tg != g_shit_pub_frame)
         {
            for (int s = 0; s < kShitSeenWords; ++s)
            {
               InterlockedExchange(&g_gate_ok[s], 0);
               InterlockedExchange(&g_gate_fc[s], 0);
               InterlockedExchange(&g_gate_fw[s], 0);
            }
            for (int k = 0; k < kStickyTableMax; ++k)
            {
               InterlockedExchange(&g_gate_cov[k], 0);
               InterlockedExchange(&g_gate_wrt[k], 0);
            }
            for (int g = 0; g < kGateGroupMax; ++g)
            {
               g_gate_gok[g] = 0;
               g_gate_gnew[g] = 0;
            }
            InterlockedExchange(&g_gate_tg, g_shit_pub_frame);
         }
         // 76: 1) accumulate per entry and take no verdict yet - a refused entry has to keep counting
         // or its group could never leave the ramp; 2) build the copy groups from StickyHit::rt0;
         // 3) one verdict per group; 4) apply it to every entry of the group and restart the counters
         // of the whole group together, so a set is written completely or not at all.
         const LONG tick = ++g_gate_tick;
         for (LONG k = 0; k < gn; ++k)
         {
            const LONG bit = (LONG)(1u << (k & 31));
            const bool cov = (InterlockedOr(&g_gate_fc[k >> 5], 0) & bit) != 0;
            InterlockedAnd(&g_gate_fc[k >> 5], ~bit);
            if (InterlockedOr(&g_gate_fw[k >> 5], 0) & bit)
            {
               InterlockedAnd(&g_gate_fw[k >> 5], ~bit);
               InterlockedIncrement(&g_gate_wrt[k]);
            }
            if (cov)
            {
               g_gate_lcf[k] = tick;
               InterlockedIncrement(&g_gate_cov[k]);
            }
         }
         LONG ng = 0;
         for (LONG g = 0; g < kGateGroupMax; ++g)
         {
            g_gate_grt[g] = 0;
            g_gate_gact[g] = 0;
            g_gate_gmin[g] = 0x7FFFFFFF;
            g_gate_gscov[g] = 0;
            g_gate_gswrt[g] = 0;
            g_gate_gnew[g] = 0;
         }
         for (LONG k = 0; k < gn; ++k)
         {
            const uint64_t key = gt->e[k].rt0;
            LONG g = -1;
            for (LONG r = 0; r < ng; ++r)
               if (g_gate_grt[r] == key) { g = r; break; }
            if (g < 0)
            {
               if (ng < kGateGroupMax) { g = ng; g_gate_grt[ng++] = key; }
               else g = kGateGroupMax - 1;      // more passes than buckets: share, i.e. only later
            }
            g_gate_gid[k] = g;
            const LONG c = g_gate_cov[k];
            g_gate_gscov[g] += c;
            g_gate_gswrt[g] += g_gate_wrt[k];
            if (c > 0 && g_gate_lcf[k] == tick)   // only the entries this frame delivers for count
            {
               ++g_gate_gact[g];
               if (c < g_gate_gmin[g]) g_gate_gmin[g] = c;
            }
         }
         // B1: a verdict is taken only once every entry the frame delivers for has 40 covers behind it;
         // until then the previous verdict stays in force. Without that latch a released set was refused
         // again on the very next frame (cov had just been restarted), which cost 98% of the writes
         // (106 write frames out of 8746 in the 12:44 run).
         for (LONG g = 0; g < ng; ++g)
            if (g_gate_gact[g] > 0 && g_gate_gmin[g] >= kGateCovMin)
            {
               g_gate_gok[g] = 1;      // the set is rated: it goes out as a whole
               g_gate_gnew[g] = 1;
            }
         for (LONG k = 0; k < gn; ++k)
         {
            const LONG bit = (LONG)(1u << (k & 31));
            const LONG g = g_gate_gid[k];
            if (g_gate_gnew[g])         // restart the evidence of the whole set together
            {
               InterlockedExchange(&g_gate_cov[k], 0);
               InterlockedExchange(&g_gate_wrt[k], 0);
            }
            if (g_gate_gok[g])
            {
               InterlockedOr(&g_gate_ok[k >> 5], bit);
               ++okc;
            }
            else
               InterlockedAnd(&g_gate_ok[k >> 5], ~bit);
         }
      }
      else if (g_tab_gate == 2)
      {
         float cur[16];
         SnapshotJitRef(cur);
         const bool same = (InterlockedCompareExchange(&g_gate_rf_valid, 0, 0) != 0) &&
                           g_gate_rf[0] == cur[1] && g_gate_rf[1] == cur[3];
         if (same)
         {
            for (int s = 0; s < kShitSeenWords; ++s)
               InterlockedExchange(&g_gate_ok[s], 0);
         }
         else
         {
            for (int s = 0; s < kShitSeenWords; ++s)
               InterlockedExchange(&g_gate_ok[s], (LONG)~0u);
            okc = gn;
         }
         g_gate_rf[0] = cur[1];
         g_gate_rf[1] = cur[3];
         InterlockedExchange(&g_gate_rf_valid, 1);
      }
      else
      {
         for (int s = 0; s < kShitSeenWords; ++s)
            InterlockedExchange(&g_gate_ok[s], (LONG)~0u);
         okc = gn;
      }
      InterlockedExchange(&g_gate_ok_cnt, okc);
      if (g_tablediag != 2)
         InterlockedExchange(&g_gate_skipped, 0);
   }

   // 94: Lightweight per-frame camera motion gate + 256-frame VP history update. Called in
   // OnPresent BEFORE computing next_frame jitter and BEFORE publishing ++g_pass_frame_id,
   // so motion_allows_jitter sees the ending frame's motion without waiting on StickyTick I/O.
   static void StickyUpdateMotionGate(LONG frame)
   {
      if (g_taa_cb_len >= kRefWindow + 16)
      {
         float cur[16];
         SnapshotJitRef(cur);   // 65: a torn read here would fake camera motion
         bool moved = false;
         if (g_jit_prev_valid != 0)
         {
            for (int i = 0; i < 16; ++i)
            {
               const float a = g_jit_prev_ref[i];
               const float b = cur[i];
               const float scale = (fabsf(a) > 1.0f) ? fabsf(a) : 1.0f;
               if (fabsf(a - b) > 1e-5f * scale)
               {
                  moved = true;
                  break;
               }
            }
         }
         memcpy(g_jit_prev_ref, cur, 64);
         InterlockedExchange(&g_jit_prev_valid, 1);
         if (IsValidViewProj(cur))
            RecordJitHist(cur);
         InterlockedIncrement(&g_sticky_samples);
         if (moved)
         {
            InterlockedIncrement(&g_sticky_moved_events);
            InterlockedExchange(&g_cam_moved_frame, frame);
         }
      }
   }

   static void StickyTick(LONG ending_ref_frame)
   {
      const LONG frame = g_pass_frame_id;
      const LONG ending_frame = frame - 1;

      // 93: Instant g_p42_big promotion. As soon as one 3D frame produces >= 100 p40 VP hits on
      // any RT, immediately promote every heavy RT (cnt >= max(30, max_cnt / 4)) instead of waiting
      // for 2000 hits + 60-frame LogP40Probe boundary (which caused 13s+ startup identify failure).
      if (g_ref_only_rt && g_p42_big_n == 0 && g_p40_hit_rt_n > 0)
      {
         uint64_t loc_rt[8] = {};
         LONG loc_cnt[8] = {};
         uint8_t loc_dsv[8] = {};
         int rn = 0;
         while (InterlockedCompareExchange(&g_p40_rt_lock, 1, 0) != 0)
            YieldProcessor();
         rn = (g_p40_hit_rt_n <= 8) ? g_p40_hit_rt_n : 8;
         for (int r = 0; r < rn; ++r)
         {
            loc_rt[r] = g_p40_hit_rt[r];
            loc_cnt[r] = g_p40_hit_rt_cnt[r];
            loc_dsv[r] = g_p40_hit_rt_dsv[r];
         }
         MemoryBarrier();
         InterlockedExchange(&g_p40_rt_lock, 0);

         LONG max_cnt = 0;
         for (int r = 0; r < rn; ++r)
            if (loc_cnt[r] > max_cnt)
               max_cnt = loc_cnt[r];
         if (max_cnt >= 100)
         {
            // Build 110: wait 4 frames so both Frame A & B ping-pong depth-bound passes are seen.
            if (++g_p40_warm_frames >= 4)
            {
               const LONG min_cnt = ((max_cnt / 4) > 30) ? (max_cnt / 4) : 30;
               int nb = 0;
               // Pass 1: heavy RTs FIRST (keep primary Z-prepass / main opaque at slots [0..1])
               for (int r = 0; r < rn && nb < 8; ++r)
                  if (loc_cnt[r] >= min_cnt)
                     g_p42_big[nb++] = loc_rt[r];
               const int n_heavy = nb;
               // Pass 2: secondary depth-bound 3D RTs (transparent/glass/billboard/sky)
               for (int r = 0; r < rn && nb < 8; ++r)
                  if (loc_cnt[r] < min_cnt && loc_dsv[r] != 0)
                     g_p42_big[nb++] = loc_rt[r];
               if (nb > 0)
               {
                  MemoryBarrier();
                  g_p42_big_n = nb;
                  g_p40_warm_frames = 0;
                  // 98: release the 600-frame identify cooldown right away so the next frame opens
                  // sticky identify start instead of idling in sweep mode for ~12 s.
                  if (g_sticky_enable == 2 && StickyTableLive() == nullptr && g_sticky_identify == 0)
                     InterlockedExchange(&g_sticky_attempt_frame, frame - 600);
                  if (g_p42_sel_n == 0)
                  {
                     g_p42_rt = g_p42_big[0];
                     g_p42_sel[0] = g_p42_big[0];
                     g_p42_sel_n = 1;
                  }
                  StickyLog("[Luma] SR: p42 instant-promoted big=%d heavy=%d max_cnt=%ld min_cnt=%ld rt0=%llX rt1=%llX f=%ld",
                     nb, n_heavy, (long)max_cnt, (long)min_cnt,
                     (unsigned long long)g_p42_big[0],
                     (unsigned long long)((nb > 1) ? g_p42_big[1] : 0ull),
                     (long)frame);
               }
            }
         }
      }

      // The sticky delivery is an experiment behind jitsticky.txt; the default path is the per
      // frame content match, which does not need an identification at all.
      if (g_sticky_enable == 0)
      {
         if (g_sticky_identify != 0)
         {
            InterlockedExchange(&g_sticky_identify, 0);
            InterlockedExchange(&g_cam_readback_forced, 0);
         }
         return;
      }

      // jitsticky=2: with a table published there is nothing to identify. Three things send it
      // back to the scan window - no entry covered for kStickyDeadFrames (the pool handles were
      // recycled), a miss rate above kStickyMissPct over one 240 frame window (the offsets moved
      // inside a live pool), or kStickyRescanFrames passing (fallback: a scene change that keeps
      // the handles alive would otherwise never be noticed).
      if (g_sticky_enable == 2 && StickyTableLive() != nullptr)
      {
         // Another matjit mode does not deliver, so nothing would cover the table and every entry
         // would look dead: keep the table as it is until mode 38 is back.
         if (g_matjit_mode != 38)
            return;
         // 52: split the window miss instead of only counting it. Walk the published table run by
         // run of handle and popcount the seen bits of the frame that just ended. A run with no
         // covered entry at all is "the handle went away" (pool reallocated); a run with some is
         // "these offsets are dead" (the ring moved under the table). Content misses are counted at
         // the delivery itself, where the bytes can be compared.
         {
            StickyTable* tp = StickyTableLive();
            if (tp->handle_count > 0)
            {
               const LONG64 seen_mask = InterlockedExchange64(&g_shit_hdl_seen, 0);
               const LONG64 prev_mask = InterlockedExchange64(&g_shit_hdl_seen_prev, seen_mask);
               const LONG64 combined = seen_mask | prev_mask;
               LONG h_gone = 0;
               for (LONG hi = 0; hi < tp->handle_count; ++hi)
                  if (!(combined & (LONG64)(1ULL << hi)))
                     ++h_gone;
               InterlockedExchange(&g_shit_stale, 0);
               InterlockedExchange(&g_shit_handle_gone, h_gone);
               // 94: count refunc once per frame (instead of per unmap) when a live handle frame
               // ended without confirming g_sticky_ref_frame == ending_frame.
               if (seen_mask != 0 && !JitterForcedOff() &&
                   ending_ref_frame != ending_frame)
                  InterlockedIncrement(&g_shit_ref_unconfirmed);
            }
            else
            {
               const LONG tn = tp->n;
               LONG stale = 0;
               LONG gone = 0;
               LONG i = 0;
               while (i < tn)
               {
                  LONG j = i + 1;
                  while (j < tn && tp->e[j].handle == tp->e[i].handle)
                     ++j;
                  LONG cov = 0;
                  for (LONG k = i; k < j; ++k)
                     if ((g_shit_seen[k >> 5] | g_shit_seen_prev[k >> 5]) & (LONG)(1u << (k & 31)))
                        ++cov;
                  if (cov == 0)
                     gone += j - i;
                  else
                     stale += (j - i) - cov;
                  i = j;
               }
               InterlockedExchange(&g_shit_stale, stale);
               InterlockedExchange(&g_shit_handle_gone, gone);
            }
            // 70: g_shit_seen is cleared after the per frame line below, which reports it per rt bucket.
        }
         // 56: tablediag. The one line a screenshot can be paired with: what the frame that just
         // ended delivered, and which passes the table is built from. w is the entries written (from
         // the wrote bitmap, so a block covered by twenty maps counts once), h the handles those
         // writes were spread over, wrts the same writes grouped by the pass each entry was recorded
         // against, fs/fx the offset fingerprint, rtq the table's own pass mix at commit.
         LONG last_fc = 0;
         {
            const LONG fc = (LONG)InterlockedExchange(&g_shit_frame_cov, 0);
            last_fc = fc;
            const LONG fm = (LONG)InterlockedExchange(&g_shit_frame_miss, 0);
            // 68: the per-frame write share (67 §5.2). fw is the worst single frame of the window
            // and fwavg the window average, both in percent of the covers that got a store. A frame
            // at half the average is the "half a copy set" state.
            const LONG fwr = (LONG)InterlockedExchange(&g_shit_frame_wr, 0);
            LONG hdl_wrt[4] = {};
            for (int r = 0; r < 4; ++r)
               hdl_wrt[r] = InterlockedExchange(&g_shit_hdl_rt_wr[r], 0);
            const LONG hdl_wr_sum = hdl_wrt[0] + hdl_wrt[1] + hdl_wrt[2] + hdl_wrt[3];
            // 101: fallback overflow CB pool discovery trigger on per-pass write count skew.
            {
               const LONG w0 = hdl_wrt[0];
               const LONG w1 = hdl_wrt[1];
               const LONG wdiff = (w0 > w1) ? (w0 - w1) : (w1 - w0);
               const bool ovf_skew = ((w0 > 0 && w1 > 0 && wdiff >= 8) ||
                  (w0 > 32 && w1 == 0) || (w1 > 32 && w0 == 0));
               // 102: skip the 6-frame warm-up after a table publish and rate-limit fallback probes.
               // 105: wdiff >= 30 retries every 12 frames (normal wdiff >= 8 stays at 30).
            // 105 v3: distinguish skew direction. w0 > w1 (rt=1 genuinely missing draws -> 4 MB
            // rt=1 overflow) keeps 12/30; w1 > w0 (commercial street rt=1 legitimately has
            // ~108 more transparent/glass/decal draws) backs off to 120 frames so steady state
            // does not waste ~0.7 ms/frame in WatchOverflowCbBindings.
            // 105 final: symmetric adaptive policy independent of rt0/rt1 start order.
            // Zero/absent writes on either RT or a huge skew (>=300) falls back at 12 frames;
            // both RTs writing normally with >=12 handles backs off to 120 frames either way.
            const LONG pub_frame = InterlockedCompareExchange(&g_shit_pub_frame, 0, 0);
            StickyTable* live_ovf = StickyTableLive();
            const LONG hcnt_ovf = live_ovf ? live_ovf->handle_count : 0;
            const LONG ovf_cooldown = (w0 == 0 || w1 == 0 || wdiff >= 300) ? 12
               : ((hcnt_ovf >= 12) ? 120 : 30);
               if (ovf_skew && StickyTableLive() != nullptr && frame > pub_frame + 6 &&
                   frame > InterlockedCompareExchange(&g_ovf_last_trigger, 0, 0) + ovf_cooldown)
               {
                  const LONG want_until = frame + 6;
                  LONG cur_u = InterlockedCompareExchange(&g_ovf_watch_until, 0, 0);
                  while (cur_u < want_until)
                  {
                     const LONG prev_u = InterlockedCompareExchange(&g_ovf_watch_until, want_until, cur_u);
                     if (prev_u == cur_u)
                        break;
                     cur_u = prev_u;
                  }
                  InterlockedExchange(&g_ovf_last_trigger, frame);
               }
            }
            static LONG s_fw_min = 100;
            static LONG s_fw_sum = 0;
            static LONG s_fw_cov = 0;
            if (fc >= 50)
            {
               const LONG pct = (LONG)((long long)fwr * 100 / fc);
               if (pct < s_fw_min)
                  s_fw_min = pct;
               s_fw_sum += fwr;
               s_fw_cov += fc;
            }
            if (g_tablediag != 0 && (frame % 30) == 0)
            {
               const LONG64 gt = InterlockedExchange64(&g_shit_gated, 0);
               StickyTable* td = StickyTableLive();
               const LONG tn = td->n;
               LONG tw = 0;
               LONG th = 0;
               LONG wrt[4] = {0, 0, 0, 0};
               uint32_t fsum = 0;
               uint32_t fxor = 0;
               if (td->handle_count > 0)
               {
                  tw = hdl_wr_sum;
                  th = td->handle_count;
                  for (int r = 0; r < 4; ++r)
                     wrt[r] = hdl_wrt[r];
               }
               else
               {
                  LONG i = 0;
                  while (i < tn)
                  {
                     LONG j = i + 1;
                     while (j < tn && td->e[j].handle == td->e[i].handle)
                        ++j;
                     int bucket = 3;
                     for (int r = 0; r < 3; ++r)
                        if (g_shit_rt_cnt[r] != 0 && td->e[i].rt0 == g_shit_rt[r])
                           bucket = r;
                     LONG run_w = 0;
                     for (LONG k = i; k < j; ++k)
                     {
                        fsum += (uint32_t)(td->e[k].offset >> 4);
                        fxor ^= (uint32_t)(td->e[k].offset ^ td->e[k].rt0);
                        if (k < kStickyTableMax && (g_shit_wrote[k >> 5] & (LONG)(1u << (k & 31))))
                           ++run_w;
                     }
                     if (run_w > 0)
                     {
                        ++th;
                        wrt[bucket] += run_w;
                        tw += run_w;
                     }
                     i = j;
                  }
               }
               SYSTEMTIME st;
               GetLocalTime(&st);
               const LONG dw0 = InterlockedExchange(&g_shit_dw[0], 0);
               const LONG dw1 = InterlockedExchange(&g_shit_dw[1], 0);
               const LONG rts = InterlockedExchange(&g_shit_rt_skip, 0);
               const LONG sfx = InterlockedExchange(&g_shit_stale_fix, 0);   // 68: refprev corrections
               const LONG swx = InterlockedExchange(&g_shit_struct_wr, 0);   // 68: structid writes
               const LONG srx = InterlockedExchange(&g_shit_struct_rej, 0);  // 68: structid rejects
               LONG dr[6];
               for (int b = 0; b < 6; ++b)
                  dr[b] = InterlockedExchange(&g_shit_dref[b], 0);
               char td_line[640];
               sprintf_s(td_line, "[Luma] SR: tablediag f=%ld %02d:%02d:%02d.%03d w=%ld h=%ld e=%ld cov=%ld miss=%ld g=%lld wrts=%ld,%ld,%ld,o%ld fs=%08lX fx=%08lX rtq=%llX:%ld,%llX:%ld,%llX:%ld dw=%ld,%ld rts=%ld fwmin=%ld fwavg=%ld sf=%ld sw=%ld srej=%ld dr=%ld,%ld,%ld,%ld,%ld,%ld",
                  (long)frame, (int)st.wHour, (int)st.wMinute, (int)st.wSecond, (int)st.wMilliseconds,
                  (long)tw, (long)th, (long)tn, (long)fc, (long)fm, (long long)gt,
                  (long)wrt[0], (long)wrt[1], (long)wrt[2], (long)wrt[3],
                  (unsigned long)fsum, (unsigned long)fxor,
                  (unsigned long long)g_shit_rt[0], (long)g_shit_rt_cnt[0],
                  (unsigned long long)g_shit_rt[1], (long)g_shit_rt_cnt[1],
                  (unsigned long long)g_shit_rt[2], (long)g_shit_rt_cnt[2],
                  dw0, dw1, (long)rts,
                  (long)s_fw_min, (long)((s_fw_cov > 0) ? (s_fw_sum * 100 / s_fw_cov) : 0), (long)sfx,
                  (long)swx, (long)srx,
                  (long)dr[0], (long)dr[1], (long)dr[2], (long)dr[3], (long)dr[4], (long)dr[5]);
               reshade::log::message(reshade::log::level::info, td_line);
               s_fw_min = 100;
               s_fw_sum = 0;
               s_fw_cov = 0;
            }
            // 69: tablediag.txt = 2, one line per frame. 68 read the 30 frame line as "the yaw
            // table writes nothing" but cov/miss/w there are the LAST frame of the window, so
            // the dark frames of a run could never be paired with what their own frame wrote.
            // This one can: w is the entries written in the frame that just ended, lage the age
            // of the reference it was written against (0 = refreshed in that frame), lcov how
            // many covers had passed before that refresh latched, rf two elements of the
            // reference so a frozen / jumping / drifting reference is visible frame by frame.
            if (g_tablediag == 2)
            {
               StickyTable* tf = StickyTableLive();
               const bool tf_hdl = (tf != nullptr && tf->handle_count > 0);
               LONG wp = 0;
               if (tf_hdl)
               {
                  wp = hdl_wr_sum;
               }
               else
               {
                  for (int s = 0; s < kShitSeenWords; ++s)
                  {
                     LONG v = g_shit_wrote[s];
                     while (v != 0)
                     {
                        v &= v - 1;
                        ++wp;
                     }
                  }
               }
               float cur[16];
               float pdx = 0.0f, pdy = 0.0f;
               SnapshotJitRef(cur);
               ComputeFrameMatJitDelta(ending_frame, &pdx, &pdy);
               SYSTEMTIME st;
               GetLocalTime(&st);
               // writes per pass rank, the same bucketing the 30 frame line uses. 70: also the
               // entries and the covered (seen) entries per rank, so a half written copy set can be
               // told apart from a copy set the frame never reached: en = entries, sn = covered, wrts = written.
               LONG wrt[4] = {0, 0, 0, 0};
               LONG ent[4] = {0, 0, 0, 0};
               LONG sn[4] = {0, 0, 0, 0};
               if (tf != nullptr)
               {
                  for (LONG k = 0; k < tf->n; ++k)
                  {
                     int bucket = 3;
                     for (int r = 0; r < 3; ++r)
                        if (g_shit_rt_cnt[r] != 0 && tf->e[k].rt0 == g_shit_rt[r])
                           bucket = r;
                     ++ent[bucket];
                     if (g_shit_seen[k >> 5] & (LONG)(1u << (k & 31)))
                        ++sn[bucket];
                     if (!tf_hdl && (g_shit_wrote[k >> 5] & (LONG)(1u << (k & 31))))
                        ++wrt[bucket];
                  }
                  if (tf_hdl)
                  {
                     for (int r = 0; r < 4; ++r)
                        wrt[r] = hdl_wrt[r];
                  }
               }
               // 71: per entry bitmap of the frame that just ended (bit k = table entry k written),
               // read before the clear below; tg = the frame the table was published on.
               char bm_hex[kShitSeenWords * 8 + 1];
               for (int s = 0; s < kShitSeenWords; ++s)
                  sprintf_s(bm_hex + s * 8, 9, "%08lX", (unsigned long)g_shit_wrote[s]);
               // 72: sm = SHIFTED bitmap, om = OTHER refused bitmap (same layout as bm), fs = one hex
               // digit per entry k < e: 0 not covered by the delivery, 1 written, 2 SHIFTED, 3 OTHER
               // (class of the frame's first cover of that entry). Read before the clear below.
               static const char* kDiagCls = "0123";
               char sm_hex[kShitSeenWords * 8 + 1];
               char om_hex[kShitSeenWords * 8 + 1];
               char fs_hex[kStickyTableMax + 1];
               const LONG fn = tf ? tf->n : 0;
               for (int s = 0; s < kShitSeenWords; ++s)
               {
                  sprintf_s(sm_hex + s * 8, 9, "%08lX", (unsigned long)g_shit_shifted[s]);
                  sprintf_s(om_hex + s * 8, 9, "%08lX", (unsigned long)g_shit_other[s]);
               }
               for (LONG k = 0; k < fn && k < kStickyTableMax; ++k)
                  fs_hex[k] = kDiagCls[g_shit_first_cls[k] & 3];
               fs_hex[(fn < kStickyTableMax) ? fn : kStickyTableMax] = '\0';
               char pf_line[12288 + 128];
               sprintf_s(pf_line, "[Luma] SR: tdf f=%ld %02d:%02d:%02d.%03d w=%ld e=%ld cov=%ld miss=%ld wr=%ld id=%d sc=%d lage=%ld lcov=%ld rsf=%ld ad=%ld rj=%ld jp=%ld sw=%ld sf=%ld mnear=%ld wrts=%ld,%ld,%ld,o%ld sn=%ld,%ld,%ld,%ld en=%ld,%ld,%ld,%ld px=%.3f,%.3f rf=%.5f,%.5f bm=%s tg=%ld sm=%s om=%s pre=%ld fs=%s gs=%ld ok=%ld handles=%ld",
                  (long)frame, (int)st.wHour, (int)st.wMinute, (int)st.wSecond, (int)st.wMilliseconds,
                  (long)wp, (long)(tf ? tf->n : 0), (long)fc, (long)fm, (long)fwr,
                  (int)g_sticky_identify, (int)g_shit_scanning,
                  (long)(frame - g_sticky_ref_frame),
                  InterlockedExchange(&g_shit_latch_cov, -1),
                  InterlockedExchange(&g_shit_ref_from_shift, 0),
                  InterlockedExchange(&g_shit_ad_f, 0), InterlockedExchange(&g_shit_rj_f, 0),
                  InterlockedExchange(&g_shit_jp_f, 0), InterlockedExchange(&g_shit_sweep_wr, 0),
                  InterlockedExchange(&g_shit_sf_f, 0), InterlockedExchange(&g_shit_miss_near_f, 0),
                  (long)wrt[0], (long)wrt[1], (long)wrt[2], (long)wrt[3],
                  (long)sn[0], (long)sn[1], (long)sn[2], (long)sn[3],
                  (long)ent[0], (long)ent[1], (long)ent[2], (long)ent[3],
                  pdx, pdy, cur[1], cur[3], bm_hex, (long)g_shit_pub_frame,
                  sm_hex, om_hex, (long)InterlockedExchange(&g_shit_pre_cov, 0), fs_hex,
                  (long)InterlockedExchange(&g_gate_skipped, 0),   // 73: covers the gate refused
                  (long)((g_tab_gate == 0) ? -1 : InterlockedCompareExchange(&g_gate_ok_cnt, 0, 0)),
                  (long)(tf ? tf->handle_count : 0));
               reshade::log::message(reshade::log::level::info, pf_line);
               for (int k = 0; k < kStickyTableMax; ++k)
                  g_shit_first_cls[k] = 0;   // before the bits, so "first bit set" always has a class
               for (int s = 0; s < kShitSeenWords; ++s)   // 72: only read by the line above, cleared only here
               {
                  InterlockedExchange(&g_shit_shifted[s], 0);
                  InterlockedExchange(&g_shit_other[s], 0);
                  InterlockedExchange(&g_shit_first[s], 0);
               }
            }
            // 105: record the ending frame's real VP from g_taa_cb into both history rings.
            {
               float cur_vp[16];
               bool have_vp = false;
               if (g_taa_cb_len >= kRefWindow + 16)
               {
                  memcpy(cur_vp, &g_taa_cb[kRefWindow], sizeof(cur_vp));
                  have_vp = IsValidViewProj(cur_vp);
               }
               const LONG w0 = hdl_wrt[0];
               const LONG w1 = hdl_wrt[1];
               const LONG wdiff = (w0 > w1) ? (w0 - w1) : (w1 - w0);
               const bool ref_unconfirmed = (ending_ref_frame != ending_frame);
               const bool abnormal = (hdl_wr_sum == 0) || (wdiff >= 30) || ref_unconfirmed;
               if (have_vp)
               {
                  PushJitHist(cur_vp);
                  if (abnormal)
                     PushBadVpHist(cur_vp);
               }
            }
            StickyGateTick();   // 73: tabgate, after the per frame line so gs=/ok= describe that frame
            for (int s = 0; s < kShitSeenWords; ++s)
            {
               InterlockedExchange(&g_shit_wrote[s], 0);
               const LONG prev_seen = InterlockedExchange(&g_shit_seen[s], 0);   // 70: cleared here, after the per frame line
               InterlockedExchange(&g_shit_seen_prev[s], prev_seen);
            }
         }
         StickyTable* tp_chk = StickyTableLive();
         const bool handle_mode = (tp_chk != nullptr && tp_chk->handle_count > 0);
         const bool scene_active = (ending_ref_frame == ending_frame) || (last_fc > 0);
         LONG reason = 0;
         if (frame - g_shit_last_cov_frame > kStickyDeadFrames)
            reason = 1;
         else if (frame - g_shit_pub_frame >= kStickyRescanFrames && scene_active)
            reason = 3;
         // Only this table's own deliveries count: the window counters are zeroed by the commit, so
         // the totals of the tables before it (or the reference refresh, which covers entries
         // without delivering anything) can no longer pin the ratio at 99.9% forever.
         // The clock is reset by StickyTableCommit too: a window that starts in the middle of a
         // 240 frame period used to hand the trigger a fraction of a window of samples, and cov>500
         // was then reached by the short window itself - the rebuild kept shortening the next
         // window it was decided on (50 §3.2).
         if ((InterlockedIncrement(&g_shit_miss_tick) % 240) == 0)
         {
            const LONG cov = (LONG)InterlockedExchange(&g_shit_win_cov, 0);
            const LONG miss = (LONG)InterlockedExchange(&g_shit_win_miss, 0);
            // 93: in handle-level mode, handles no longer rely on fixed offsets so never trigger
            // false offset-miss rebuild reason=4.
            if (!handle_mode && reason == 0 && cov > 500 && (long long)miss * 100 > (long long)cov * kStickyMissPct)
               reason = 4;
            const LONG win_refunc = InterlockedExchange(&g_shit_ref_unconfirmed, 0);
            // If a premature p42 promotion left us stuck on a tiny (<=2 handle) table whose
            // reference stays unconfirmed across a full 240-frame window, reset p42 and rebuild
            // only when a rescan can actually start.
            if (handle_mode && reason == 0 && tp_chk->handle_count <= 2 && win_refunc >= 20 &&
                g_shit_scanning == 0 && frame >= g_shit_scan_cooldown &&
                InterlockedCompareExchange(&g_p42_rescan_reset, 0, 0) < 4)
            {
               InterlockedIncrement(&g_p42_rescan_reset);
               StickyLog("[Luma] SR: p42 stale handle table (handles=%ld n=%ld refunc=%ld), resetting p42",
                  (long)tp_chk->handle_count, (long)tp_chk->n, (long)win_refunc);
               ResetP42Selection();
               reason = 5;
            }
            // 52: one line per window whatever the trigger decides, so the split is on record even
            // while the picture is still bad and the rebuild never fires.
            StickyLog("[Luma] SR: sticky table window cov=%ld miss=%ld(%ld%%) stale=%ld gone=%ld refunc=%ld n=%ld handles=%ld f=%ld",
               (long)cov, (long)miss, (long)((cov > 0) ? (miss * 100 / cov) : 0),
               (long)g_shit_stale, (long)g_shit_handle_gone,
               (long)win_refunc,
               (long)tp_chk->n, (long)tp_chk->handle_count, (long)frame);
         }
         if (reason != 0 && g_shit_scanning == 0 && frame >= g_shit_scan_cooldown)
         {
            StickyLog("[Luma] SR: sticky table rebuild reason=%ld cov=%lld miss=%lld stale=%ld gone=%ld f=%ld keep=1",
               (long)reason, (long long)g_shit_covered, (long long)g_shit_miss,
               (long)g_shit_stale, (long)g_shit_handle_gone, (long)frame);
            // 57: the table is NOT unpublished here. It keeps delivering while the sweep learns the
            // new addresses and only a successful commit swaps the pointer; taking it down is what
            // handed the picture to the sweep for 39% of the 56 run (26 windows, 161 s, the longest
            // 116 s at 16 fps).
            while (InterlockedCompareExchange(&g_shit_scan_lock, 1, 0) != 0)
               YieldProcessor();
            InterlockedExchange(&g_shit_scan.n, 0);
            MemoryBarrier();
            InterlockedExchange(&g_shit_scan_lock, 0);
            InterlockedExchange(&g_shit_scanning, 1);
            InterlockedExchange(&g_sticky_attempt_frame, frame - 700);
            InterlockedExchange(&g_sticky_staged, 0);
            InterlockedExchange(&g_sticky_ident_frames, 0);
         }
         // While the scan is open the table stays published, so the monitor above keeps running (the
         // tablediag line must not disappear) and the window is closed by the code below.
         if (g_shit_scanning == 0)
            return;
      }

      // A block that has not been written for 120 frames belongs to a pool that went away (scene
      // change, load screen), so the set goes and identification restarts.
      if (g_sticky_enable != 2 && g_sticky_n > 0)
      {
         LONG live = 0;
         for (int i = 0; i < 4; ++i)
         {
            if (g_sticky[i].state != 1)
               continue;
            if (frame - g_sticky[i].last_frame > 120)
            {
               memset(&g_sticky[i], 0, sizeof(StickyCam));
               continue;
            }
            ++live;
         }
         if (live == 0)
         {
            InterlockedExchange(&g_sticky_n, 0);
            InterlockedExchange(&g_sticky_staged, 0);
            InterlockedExchange(&g_sticky_ident_frames, 0);
            InterlockedExchange(&g_sticky_attempt_frame, frame - 600);
            StickyLog("[Luma] SR: sticky lost (no write for 120 frames), re-identify off0..3=%llu,%llu,%llu,%llu w=%ld maps=%ld mh=%ld mr=%ld mc=%ld",
               (unsigned long long)g_sticky[0].offset, (unsigned long long)g_sticky[1].offset,
               (unsigned long long)g_sticky[2].offset, (unsigned long long)g_sticky[3].offset,
               (long)g_sticky_writes, (long)g_sticky_regions, (long)g_sticky_miss_handle,
               (long)g_sticky_miss_region, (long)g_sticky_miss_content);
         }
      }

      // Only the ref38 writer is replaced by the sticky path, and it needs a reference matrix, so
      // the readback is forced for the identification window and dropped again afterwards.
      if (g_matjit_mode != 38)
      {
         if (g_sticky_identify != 0)
         {
            InterlockedExchange(&g_sticky_identify, 0);
            InterlockedExchange(&g_cam_readback_forced, 0);
            InterlockedExchange(&g_sticky_staged, 0);
            InterlockedExchange(&g_sticky_ident_frames, 0);
            // Re-arm at once: a switch file being rewritten (jitter_on.txt goes 3 -> 0 -> 3 for a
            // single poll) leaves the mode at 0 for a frame, and that must not cost the next 600
            // frames of identification.
            InterlockedExchange(&g_sticky_attempt_frame, frame - 600);
         }
         return;
      }

      if (g_sticky_n > 0)
         return;

      // 57: after three scan windows in a row that learned nothing, stay away from the sweep for
      // kStickyRescanFrames. The old table keeps delivering meanwhile, which is the whole point.
      if (g_sticky_enable == 2 && frame < g_shit_scan_cooldown)
         return;

      if (g_sticky_identify != 0)
      {
         // jitsticky=2: the window closes once kStickyScanFrames frames produced hits, or at the
         // deadline. The scan is the expensive sweep, so it is kept as short as the record allows.
         if (g_sticky_enable == 2)
         {
            LONG have = 0;
            LONG have_handles = 0;
            while (InterlockedCompareExchange(&g_shit_scan_lock, 1, 0) != 0)
               YieldProcessor();
            have = (g_shit_scan.n > kStickyTableMax) ? kStickyTableMax : g_shit_scan.n;
            {
               uint64_t seen[32];
               for (LONG ii = 0; ii < have; ++ii)
               {
                  const uint64_t h = g_shit_scan.e[ii].handle;
                  bool dup = false;
                  for (LONG s = 0; s < have_handles; ++s)
                     if (seen[s] == h)
                     {
                        dup = true;
                        break;
                     }
                  if (!dup && have_handles < 32)
                     seen[have_handles++] = h;
               }
            }
            MemoryBarrier();
            InterlockedExchange(&g_shit_scan_lock, 0);
            const LONG cur_binds = (LONG)g_scene_bind_count;
            if (cur_binds > g_ident_peak_binds)
               InterlockedExchange(&g_ident_peak_binds, cur_binds);
            const bool scan_truncated = (g_scan_trunc_frame == frame || g_scan_trunc_frame == frame - 1);
            if (have > 0)
               InterlockedIncrement(&g_sticky_ident_frames);
            const bool enough_clean = (have >= 8 && g_sticky_ident_frames >= kStickyScanFrames && !scan_truncated);
            const bool enough_trunc = (have >= 200 && have_handles >= 8 && g_sticky_ident_frames >= kStickyScanFrames) ||
                                      (have >= 8 && g_sticky_ident_frames >= kStickyScanFrames * 3);
            const bool enough = enough_clean || enough_trunc;
            // 86: the per frame scan budget stops the sweep part way through the pool, so a
            // window that ran out of budget gets more frames instead of being judged on a
            // fraction of the pool. Two extensions, then the window closes and the retry
            // gate at the bottom of this function takes over as before.
            if (!enough && frame >= g_sticky_deadline && have < 8 && g_scan_budget_stop != 0 &&
               g_deadline_extended < 2)
            {
               InterlockedIncrement(&g_deadline_extended);
               InterlockedExchange(&g_sticky_deadline, frame + 240);
               StickyLog("[Luma] SR: identify deadline extended to %ld (scan budget)",
                  (long)(frame + 240));
            }
            if (!enough && frame < g_sticky_deadline)
               return;
            // 57: whether this window replaced a table that is still published (a rescan) or was
            // the first identification of the session. Only the former is aborted after three
            // failures - the initial one has no table to fall back to and just retries.
            const bool had_live = (g_shit_scanning != 0);
            const bool p42_stale_ident =
               g_ref_only_rt && g_ident_probe_p42drop >= 16 && g_p42_big_n > 0 &&
               (have == 0 || have_handles <= 2) &&
               InterlockedCompareExchange(&g_p42_rescan_reset, 0, 0) < 4;
            const LONG committed = p42_stale_ident ? 0 : StickyTableCommit(frame);
            if (committed > 0)
            {
               StickyTable* live_commit = StickyTableLive();
               if (live_commit != nullptr && live_commit->handle_count > 2)
                  InterlockedExchange(&g_p42_rescan_reset, 0);
               StickyLog("[Luma] SR: sticky table committed n=%ld scan=%ld handles=%ld binds=%ld f=%ld",
                  (long)committed, (long)have, (long)(live_commit ? live_commit->handle_count : 0),
                  (long)g_ident_peak_binds, (long)frame);
               // The reference this table was accepted against, for the identfail line's refdev.
               for (int i = 0; i < 16; ++i)
                  g_ident_ref_ok[i] = g_taa_cb[kRefWindow + i];
               InterlockedExchange(&g_ident_ref_ok_valid, 1);
               InterlockedExchange(&g_shit_scan_fail, 0);
            }
            else
            {
               if (p42_stale_ident)
               {
                  InterlockedIncrement(&g_p42_rescan_reset);
                  StickyLog("[Luma] SR: p42 stale on ident (p42drop=%ld drop_rt=%llX big0=%llX big1=%llX have=%ld h=%ld), resetting p42",
                     (long)g_ident_probe_p42drop,
                     (unsigned long long)g_ident_probe_p42drop_rt,
                     (unsigned long long)g_p42_big[0],
                     (unsigned long long)((g_p42_big_n > 1) ? g_p42_big[1] : 0ull),
                     (long)have, (long)have_handles);
                  ResetP42Selection();
                  if (!had_live)
                     InterlockedExchange(&g_sticky_attempt_frame, frame - 600);
               }
               else
               {
                  const LONG fails = had_live ? InterlockedIncrement(&g_shit_scan_fail) : 0;
                  StickyLog("[Luma] SR: sticky table FAILED scan=%ld len=%ld cam=%ld binds=%d fails=%ld live=%ld blk=%ld p42drop=%ld",
                     (long)have, (long)g_taa_cb_len, (long)g_taa_cam_valid, g_scene_bind_count,
                     (long)fails, (long)(had_live ? 1 : 0), (long)g_ident_probe_blocks,
                     (long)g_ident_probe_p42drop);
                  if (g_sticky_enable == 2)
                     StickyLogIdentFail(have, fails);
                  if (had_live && fails >= 3)
                  {
                     // 57: three windows in a row learned nothing. Stop sweeping, leave the old table
                     // delivering and come back after kStickyRescanFrames instead of pinning the run at
                     // the sweep's frame rate (56: 116 s at 16 fps).
                     InterlockedExchange(&g_shit_scan_fail, 0);
                     InterlockedExchange(&g_shit_scan_cooldown, frame + kStickyRescanFrames);
                     InterlockedExchange(&g_sticky_attempt_frame, frame + kStickyRescanFrames);
                  }
                  else
                     InterlockedExchange(&g_sticky_attempt_frame, frame);
               }
            }
            InterlockedExchange(&g_shit_scanning, 0);
            InterlockedExchange(&g_sticky_identify, 0);
            InterlockedExchange(&g_cam_readback_forced, 0);
            return;
         }

         const LONG staged = g_sticky_staged;
         if (staged > 0)
            InterlockedIncrement(&g_sticky_ident_frames);
         const bool full = (staged >= 4);
         const bool settled = (staged > 0 && g_sticky_ident_frames >= 2);
         const bool expired = (frame >= g_sticky_deadline);
         if (!full && !settled && !expired)
            return;
         if (staged > 0)
         {
            for (LONG i = 0; i < staged && i < 4; ++i)
            {
               InterlockedExchange(&g_sticky[i].state, 1);
               // Stamp the entry with the frame it was found in. Without this the first staleness
               // check (last_frame == -1) throws the whole set away on the very next boundary,
               // which is exactly the "identified then lost 20 ms later" loop.
               InterlockedExchange(&g_sticky[i].last_frame, frame);
            }
            InterlockedExchange(&g_sticky_n, staged);
            StickyLog("[Luma] SR: sticky identified n=%ld h0=%llX off0=%llu", (long)staged,
               (unsigned long long)g_sticky[0].handle, (unsigned long long)g_sticky[0].offset);
         }
         else
         {
            StickyLog("[Luma] SR: sticky identify FAILED len=%ld cam=%ld p40=%d big=%d binds=%d",
               (long)g_taa_cb_len, (long)g_taa_cam_valid, g_p40_hit_rt_n, g_p42_big_n,
               g_scene_bind_count);
            InterlockedExchange(&g_sticky_attempt_frame, frame);
         }
         InterlockedExchange(&g_sticky_identify, 0);
         InterlockedExchange(&g_cam_readback_forced, 0);
         return;
      }

      if (frame - g_sticky_attempt_frame <= 600)
         return;
      // Do NOT wait for the pass table here. It is built by the unmap path out of
      // ProbeSceneCbRef40Window, which needs g_taa_cam_valid, which needs the camera readback,
      // which is only forced while this window is open: waiting closes the circle and the
      // identification never starts. Opening the window first is what unblocks all three - the
      // readback fills in the first frame, the table on the next 60 frame report, and the writer
      // only starts producing records after that (staged stays 0 meanwhile, the 180 frame
      // deadline covers one report cycle).
      if (g_ref_only_rt && g_p42_big_n == 0)
      {
         static LONG s_wait_logged = 0;
         if (InterlockedExchange(&s_wait_logged, 1) == 0)
            StickyLog("[Luma] SR: sticky window opened with an empty pass table (len=%ld cam=%ld p40=%d)",
               (long)g_taa_cb_len, (long)g_taa_cam_valid, g_p40_hit_rt_n);
      }
      InterlockedExchange(&g_sticky_attempt_frame, frame);
      InterlockedExchange(&g_sticky_staged, 0);
      InterlockedExchange(&g_sticky_ident_frames, 0);
      for (int i = 0; i < 4; ++i)
         memset(&g_sticky[i], 0, sizeof(StickyCam));
      // jitsticky=2 scans into the table, not into the four slots, and closes the window itself
      // after kStickyScanFrames record frames, so its deadline is only a fallback.
      while (InterlockedCompareExchange(&g_shit_scan_lock, 1, 0) != 0)
         YieldProcessor();
      InterlockedExchange(&g_shit_scan.n, 0);
      MemoryBarrier();
      InterlockedExchange(&g_shit_scan_lock, 0);
      IdentProbeReset();
      InterlockedExchange(&g_deadline_extended, 0);
      const LONG deadline = frame + ((g_sticky_enable == 2) ? (LONG)kStickyScanFrames * 6 : 180);
      InterlockedExchange(&g_sticky_deadline, deadline);
      InterlockedExchange(&g_sticky_identify, 1);
      {
         const bool live_ref_fresh = (g_sticky_enable == 2 && g_rescan_store == 0 &&
            StickyTableLive() != nullptr && g_taa_cb_len >= kRefWindow + 16 &&
            (frame - InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0)) <= 10);
         InterlockedExchange(&g_cam_readback_forced, live_ref_fresh ? 0 : 1);
      }
      StickyLog("[Luma] SR: sticky identify start (deadline %ld)", (long)deadline);
   }

   void OnPresent(ID3D11Device* native_device, DeviceData& device_data) override
   {
      // Re-assert the HDR10 swapchain color space/metadata before the frame is presented.
      EnforceHdr10SwapchainState(device_data, nullptr, false);
      // RC-M2: keep the sampler mip LOD bias in sync with the active render scale (steady state:
      // one float compare; switching SR off or changing sr_rate.txt automatically resets/adapts).
      {
         const bool sr_active = (device_data.sr_type != SR::Type::None) && (s_view_scale > 0.05f) && (s_view_scale < 0.99f);
         const float target_lod_bias = sr_active ? ComputeConservativeSrMipLodBias(s_view_scale) : 0.0f;
         if (std::fabs(device_data.texture_mip_lod_bias_offset - target_lod_bias) > 1e-4f)
            device_data.texture_mip_lod_bias_offset = target_lod_bias;
      }
      // Frame boundary: the only safe place to tear down and rebuild engine resources.
      ApplyPendingViewScale();
      // 86: only skip sub-pixel jitter when SR is disabled or unavailable; 1.0x DLAA still needs jitter.
      InterlockedExchange(&g_sr_bypass,
         (!g_enable_sr || device_data.sr_type == SR::Type::None) ? 1 : 0);
#if DEVELOPMENT
      MaybeAutoApplyFromFile();
      LogPostReplay();
#endif
      if (s_sr_cooldown_frames > 0)
         InterlockedDecrement(&s_sr_cooldown_frames);
      auto& game_device_data = GetGameDeviceData(device_data);

      // DIAG (HDR): one line per ~4 s describing the display path (DisplayMode / swapchain
      // upgrade / compiled encode defines / whether Luma's display composition shader made it
      // in) and why the upscaler did or did not run this session (cumulative counters).
      {
         static int s_diag_tick = 0;
         if ((++s_diag_tick % 240) == 10)
         {
            const char* bb_fmt = "UNK";
            int sc_cs = -1;
            int out_cs = -1;
            if (auto sc3 = device_data.GetMainNativeSwapchain())
            {
               DXGI_SWAP_CHAIN_DESC sc_desc = {};
               if (SUCCEEDED(sc3->GetDesc(&sc_desc)))
                  bb_fmt = DiagFmtName(sc_desc.BufferDesc.Format);
               constexpr GUID kSkidCs = { 0x18b57e4, 0x1493, 0x4953, { 0xad, 0xf2, 0xde, 0x6d, 0x99, 0xcc, 0x5, 0xe5 } };
               DXGI_COLOR_SPACE_TYPE cs_val = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
               UINT cs_sz = sizeof(cs_val);
               if (SUCCEEDED(sc3->GetPrivateData(kSkidCs, &cs_sz, &cs_val)) && cs_sz == sizeof(cs_val))
                  sc_cs = (int)cs_val;
               com_ptr<IDXGIOutput> out;
               if (SUCCEEDED(sc3->GetContainingOutput(&out)))
               {
                  com_ptr<IDXGIOutput6> out6;
                  if (SUCCEEDED(out->QueryInterface(&out6)))
                  {
                     DXGI_OUTPUT_DESC1 od1 = {};
                     if (SUCCEEDED(out6->GetDesc1(&od1)))
                        out_cs = (int)od1.ColorSpace;
                  }
               }
            }
            char diag_buffer[768];
            sprintf_s(diag_buffer,
               "[Luma] DIAG: mode=%d upgrade=%d upgType=%d su=%d bb=%s cs=%d outCs=%d hdrSup=%d hdrEn=%d paper=%.0f peak=%.0f hdrPaper=%.0f hdrPeak=%.0f post=%d vanilla=%d gamma=%d gamut=%d early=%d ui=%d dispComp=%d compRan=%d pp=%d | SR calls=%ld drawn=%ld noCapture=%ld cooldown=%ld noRtv=%ld size=%ld updSet=%ld drawFail=%ld",
               (g_no_swapchain_upgrade ? 0 : (int)cb_luma_global_settings.DisplayMode), (int)swapchain_upgrade_type,
               (int)swapchain_format_upgrade_type, (int)g_no_swapchain_upgrade, bb_fmt, sc_cs, out_cs,
               hdr_supported_display ? 1 : 0, hdr_enabled_display ? 1 : 0,
               cb_luma_global_settings.ScenePaperWhite, cb_luma_global_settings.ScenePeakWhite,
               s_hdr_paper_white, s_hdr_peak_white,
               (int)GetShaderDefineCompiledNumericalValue(POST_PROCESS_SPACE_TYPE_HASH),
               (int)GetShaderDefineCompiledNumericalValue(VANILLA_ENCODING_TYPE_HASH),
               (int)GetShaderDefineCompiledNumericalValue(GAMMA_CORRECTION_TYPE_HASH),
               (int)GetShaderDefineCompiledNumericalValue(GAMUT_MAPPING_TYPE_HASH),
               (int)GetShaderDefineCompiledNumericalValue(EARLY_DISPLAY_ENCODING_HASH),
               (int)GetShaderDefineCompiledNumericalValue(UI_DRAW_TYPE_HASH),
               device_data.native_pixel_shaders.contains(CompileTimeStringHash("Display Composition")) ? 1 : 0,
               device_data.display_composition_texture.get() != nullptr ? 1 : 0,
               device_data.has_drawn_main_post_processing ? 1 : 0,
               (long)g_up_calls, (long)g_up_drawn, (long)g_up_no_capture, (long)g_up_cooldown,
               (long)g_up_no_rtv, (long)g_up_size, (long)g_up_settings, (long)g_up_draw_fail);
            reshade::log::message(reshade::log::level::info, diag_buffer);
         }
      }
#if DEVELOPMENT
      // DIAG (HDR): every 240th frame, mirror what the replacement composite shader wrote
      // and read it back. Blocking (CopyResource + Map), so it must never ship in release.
      {
         static int s_hdr_tick = 0;
         if ((++s_hdr_tick % 240) == 40)
         {
            com_ptr<ID3D11DeviceContext> immediate_context;
            native_device->GetImmediateContext(&immediate_context);
            DiagLogCompositeTarget(native_device, immediate_context.get(),
               game_device_data.upscale.composite_target.get(), game_device_data.upscale.composite_readback);

            // What is actually bound at b13 right now, and does it match Luma's buffer?
            if (immediate_context.get() != nullptr)
            {
               com_ptr<ID3D11Buffer> bound;
               immediate_context->PSGetConstantBuffers(13, 1, &bound);
               DiagLogF("HDRDIAG: b13 bound=%p luma=%p match=%d", (void*)bound.get(),
                  (void*)device_data.luma_global_settings.get(),
                  bound.get() != nullptr && bound.get() == device_data.luma_global_settings.get());
            }
         }
      }
#endif // DEVELOPMENT
      // A panel switch between DLSS and FSR keeps our upscale state (a full size
      // output texture plus a captured MV/depth pair) from the previous backend.
      // Drop it so the new backend starts from a clean capture instead of being
      // handed resources laid out for the other one.
      {
         static int s_last_sr_type = -1;
         if ((int)device_data.sr_type != s_last_sr_type)
         {
            if (s_last_sr_type != -1)
            {
               auto& st = game_device_data.upscale;
               st.captured = false;
               st.scene_w = 0;
               st.scene_h = 0;
               st.mv_copy.reset();
               st.depth_copy.reset();
               st.mv_copy_uav.reset();
               st.mv_copy_uav_owner = nullptr;
               st.depth_copy_uav.reset();
               st.depth_copy_uav_owner = nullptr;
               st.fallback_depth_raw.reset();
               st.fallback_depth_srv.reset();
               st.fallback_depth_srv_owner = nullptr;
               st.fallback_w = 0;
               st.fallback_h = 0;
               st.fallback_depth_ready = false;
               st.fallback_cam_prev_ready = false;
               st.upscale_out.reset();
               st.upscale_srv.reset();
               st.upscale_srv_owner = nullptr;
               st.logged = false;
               DiagLogF("SRTYPE: switched %d -> %d, upscale state cleared", s_last_sr_type, (int)device_data.sr_type);
               // Release builds have no diag trace. Runtime backend switches are the one
               // thing that has ever deadlocked this addon (switching SR backends mid-session), so the
               // switch itself has to show up in ReShade.log.
               {
                  char switch_buffer[160];
                  sprintf_s(switch_buffer, "[Luma] SR: backend switched %d -> %d at runtime", s_last_sr_type, (int)device_data.sr_type);
                  reshade::log::message(reshade::log::level::info, switch_buffer);
               }
            }
            s_last_sr_type = (int)device_data.sr_type;
         }
      }
      if (InterlockedExchange(&s_sr_recreate_pending, 0) != 0)
      {
#if ENABLE_SR
         RecreateSrInstance(native_device, device_data, game_device_data);
#endif
      }

#if DEVELOPMENT
      // Frame time average, so the stage 2 resolution drop can be measured from the log.
      {
         static LARGE_INTEGER s_frequency = {};
         static LARGE_INTEGER s_previous = {};
         static double s_total_seconds = 0.0;
         static int s_frames = 0;
         if (s_frequency.QuadPart == 0)
            QueryPerformanceFrequency(&s_frequency);
         LARGE_INTEGER now = {};
         QueryPerformanceCounter(&now);
         if (s_previous.QuadPart != 0)
         {
            s_total_seconds += (double)(now.QuadPart - s_previous.QuadPart) / (double)s_frequency.QuadPart;
            ++s_frames;
            if (s_frames >= 120)
            {
               DiagLogF("PERF: %.2f ms avg over %d frames (%.1f fps), render %ux%u out %ux%u", s_total_seconds * 1000.0 / s_frames, s_frames,
                  (double)s_frames / s_total_seconds, (unsigned)device_data.render_resolution.x, (unsigned)device_data.render_resolution.y,
                  (unsigned)device_data.output_resolution.x, (unsigned)device_data.output_resolution.y);
               s_total_seconds = 0.0;
               s_frames = 0;
            }
         }
         s_previous = now;
      }
#endif

#if DEVELOPMENT
      // Cost split probe: fold this frame into a 120 frame average so it reports on the
      // same cadence as PERF.
      {
         if (g_cost_freq.QuadPart == 0)
            QueryPerformanceFrequency(&g_cost_freq);
         const double freq = (double)g_cost_freq.QuadPart;
         static double s_submit_sum = 0.0;
         static double s_hook_sum = 0.0;
         static long s_draw_sum = 0;
         static int s_cost_frames = 0;

         if (g_cost_draws > 0)
         {
            s_submit_sum += (double)(g_cost_last_qpc - g_cost_first_qpc) * 1000.0 / freq;
            s_hook_sum += (double)g_cost_hook_qpc * 1000.0 / freq;
            s_draw_sum += g_cost_draws;
            ++s_cost_frames;
         }
         g_cost_draws = 0;
         g_cost_hook_qpc = 0;
         g_cost_first_qpc = 0;
         g_cost_last_qpc = 0;

         if (s_cost_frames >= 120)
         {
            DiagLogF("COST: %.0f draws/frame, submit %.2f ms, our hook %.2f ms over %d frames",
               (double)s_draw_sum / (double)s_cost_frames, s_submit_sum / (double)s_cost_frames,
               s_hook_sum / (double)s_cost_frames, s_cost_frames);
            DiagLogF("CBUPD: update=%ld (hits %ld, %ld KB) map=%ld (hits %ld) taa_cb=%p",
               (long)g_cb_update_calls, (long)g_cb_update_hits, (long)g_cb_update_bytes,
               (long)g_cb_map_calls, (long)g_cb_map_hits, (void*)g_cam_cb_native);
            s_submit_sum = 0.0;
            s_hook_sum = 0.0;
            s_draw_sum = 0;
            s_cost_frames = 0;
         }
      }
#endif

#if DEVELOPMENT
      if (g_probe_mode > 0)
      ProbeFlushEntries();
      FlushViewSizeStats();
      LogViewStateSlot();
#endif

#if DEVELOPMENT
      // Plan A probe: frame boundary for the pass dump. Opened here so the draws that
      // follow land in the file (the engine builds and draws the whole graph between two
      // presents) and closed at the next present. The A1 constant buffer readbacks run
      // here, before the file is closed and with the GPU idle.
      // A2 probe: trigger the one-off scan of the big upload buffer on a full scene frame.
      if (!g_matrix_scan_done && g_pass_frame_id > 300 &&
         g_frame_draw_index > 4000 && g_frame_draw_index < 5600)
         InterlockedExchange(&g_matrix_scan_request, 1);

      FlushPendingCbCopies(native_device);
      if (g_pass_dump_file != nullptr)
         PassDumpEnd();
      else if (!g_pass_dump_done && g_pass_frame_id > 300 &&
         g_frame_draw_index > 4000 && g_frame_draw_index < 5600)
         PassDumpBegin(); // Gameplay only, and only a full scene frame: the draw count
                          // swings from ~50 (menus) to ~6500 (transitions).
      if (g_matjit_mode == 8 || g_matjit_mode == 9 || g_matjit_mode == 10 || g_matjit_mode == 15 ||
         g_matjit_mode == 13 || g_matjit_mode == 16 || g_matjit_mode == 17 || g_matjit_mode == 18 ||
         g_matjit_mode == 19 || g_matjit_mode == 20 || g_matjit_mode == 21 || g_matjit_mode == 22 ||
         g_matjit_mode == 23)
         TickScenePlan();
      // Mode 24 heartbeat: the exits are silent, so one short line every 15 frames is the only
      // record of how far the frame that killed the process got. It also reports how many
      // threads reached the hooks, which is the first thing to check when a table read by one
      // hook is written by another.
      if (g_matjit_mode == 24 && (g_pass_frame_id % 15) == 0)
      {
         char draw_tids[64];
         char unmap_tids[64];
         FormatDiagThreads(draw_tids, sizeof(draw_tids), g_diag_draw_threads);
         FormatDiagThreads(unmap_tids, sizeof(unmap_tids), g_diag_unmap_threads);
         DiagLogF("MATJIT beat f=%ld draws=%ld binds=%d calls=%ld wrote=%ld px=%.3f %.3f dthreads=[%s] uthreads=[%s]",
            (long)g_pass_frame_id, (long)g_frame_draw_index, g_scene_bind_count,
            (long)g_patch_calls, (long)g_patch_written, g_matjit_px[0], g_matjit_px[1],
            draw_tids, unmap_tids);
      }
      g_rebind_this_frame = 0;
      g_cur_draw_index = -1;
      g_frame_draw_index = 0;
#endif
#if !DEVELOPMENT
      // Frame boundary for the release delivery. The binding table is rebuilt every frame, so
      // the draw counter restarts here, and the same two toggle files the development build
      // uses are read here so a released build can be A/B tested without a rebuild.
      g_patch_draw_index = 0;
#endif
      game_device_data.upscale.captured = false;
      game_device_data.upscale.fallback_depth_ready = false;
      // 94: Compute and atomically publish next_frame's Halton jitter into g_frame_jitter[next_frame & 15],
      // game_device_data.jitter_px, and g_matjit_px BEFORE incrementing g_pass_frame_id and BEFORE
      // running StickyTick() (which performs slow ReShade.log I/O). Worker threads that start
      // recording next_frame during StickyTick() immediately read next_frame's exact jitter,
      // eliminating the mixed jitter(N)/jitter(N+1) race.
      const LONG ending_frame = g_pass_frame_id;
      const LONG next_frame = ending_frame + 1;
      StickyUpdateMotionGate(next_frame);

      // Advance the jitter phase once per frame. Quantised to 1/16 px because the D3D11
      // rasterizer snaps the viewport origin to a fixed-point sub-pixel grid, so anything
      // finer would be silently rounded and would no longer match what we tell DLSS.
      // g_jitter_hold pins the sequence to one index, so the geometry offset is identical on
      // every frame and any motion left in the output is DLSS failing to compensate it.
      if (g_jitter_hold <= 0)
         ++game_device_data.jitter_frame;
      const uint32_t jitter_index = (g_jitter_hold > 0) ? (uint32_t)g_jitter_hold
                                                        : game_device_data.jitter_frame;
      const float jx = HaltonSeq(jitter_index, 2) - 0.5f;
      const float jy = HaltonSeq(jitter_index, 3) - 0.5f;
      // Whatever we hand DLSS must match what was actually applied to the rasterizer,
      // so both go to zero together.
      //
      // Camera motion gate: a standing camera has no history for the jitter to fight, so
      // jittering it only makes DLSS resample a still image - which is exactly the residual
      // shimmer 43 measured (on 2.14..2.33 vs off 1.53). The unjittered matrix is compared frame
      // to frame while the sticky blocks are live, so "did the camera move" costs nothing.
      // Two frames of grace, otherwise stopping would snap the jitter off between two frames
      // drawn with different offsets, which is a visible jump.
      bool motion_allows_jitter = true;
      const LONG sticky_motion_mode = g_sticky_motion_mode;
      if (sticky_motion_mode == 1)
         motion_allows_jitter = true;
      else if (sticky_motion_mode == 2)
         motion_allows_jitter = false;
      else
      {
         // Bootstrap: the gate is fed by the sticky blocks, and the sticky blocks can only be
         // identified from a writer that actually shifts (dx != 0), so the identification window
         // itself has to count as moving. Only the window, though: after a failed window
         // (g_sticky_n still 0, identify 0) jitter must be off, otherwise DLSS is told about a
         // sub-pixel offset the geometry never received - a ghost compensation, worse than no
         // jitter at all.
         const bool ident_opening = (g_sticky_enable != 0 && g_matjit_mode == 38 &&
            g_sticky_n == 0 && (g_sticky_enable != 2 || StickyTableLive() == nullptr) &&
            (next_frame - g_sticky_attempt_frame) > 600 &&
            (g_sticky_enable != 2 || next_frame >= g_shit_scan_cooldown));
         motion_allows_jitter = (g_sticky_identify != 0) || ident_opening ||
            (next_frame - g_cam_moved_frame) <= 2;
      }
      const bool use_jitter = g_inject_jitter && !g_jitter_force_zero && motion_allows_jitter;
      // g_jitter_scale multiplies the amplitude on both sides at once (the geometry patch reads
      // the same jitter_px this hands to DLSS). A large amplitude is the cheapest way to tell
      // "DLSS compensates the jitter" (image stays sharp and still) from "DLSS ignores it" (the
      // whole frame visibly slides by that many pixels).
      // 93: active frames must never emit quantized (0, 0) jitter (otherwise freshly written
      // slots become indistinguishable from unjittered tails). Advance Halton index once if both
      // quantized axes land on 0.
      float qx = roundf(jx * 16.f) / 16.f * g_jitter_scale;
      float qy = roundf(jy * 16.f) / 16.f * g_jitter_scale;
      if (use_jitter && !JitterForcedOff() && g_jitter_hold <= 0 && qx == 0.f && qy == 0.f)
      {
         ++game_device_data.jitter_frame;
         const uint32_t next_idx = game_device_data.jitter_frame;
         const float jx2 = HaltonSeq(next_idx, 2) - 0.5f;
         const float jy2 = HaltonSeq(next_idx, 3) - 0.5f;
         qx = roundf(jx2 * 16.f) / 16.f * g_jitter_scale;
         qy = roundf(jy2 * 16.f) / 16.f * g_jitter_scale;
      }
      const float next_jx = use_jitter ? qx : 0.f;
      const float next_jy = use_jitter ? qy : 0.f;
      game_device_data.jitter_px[0] = next_jx;
      game_device_data.jitter_px[1] = next_jy;
      game_device_data.jitter_used_this_frame = false;

      // Matrix jitter: the camera patch below (matjit mode 8) gets the exact number DLSS is
      // told, so the sample really sits where DLSS assumes it does. Set here, read during the
      // next frame's draws, i.e. the same value the DLSS draw of that frame passes on.
      if (g_jitter_via_matrix)
      {
         // The delivery mode now comes from matjit.txt like any other (it used to be forced to
         // mode 24 here, which is why A9 jitter only ever ran the dead path); only the pixel
         // offset is taken from the jitter, so the file cannot fight DLSS for it.
         // With no matjit.txt the delivery falls back to 44 (every heavy pass, column shift),
         // so turning jitter on is a single file: jitter_on.txt = 3.
         if (g_matjit_mode == 0)
         {
            ApplyMatJitModeSettings(44);
            g_matjit_mode_auto = true;
         }
         g_matjit_px[0] = next_jx;
         g_matjit_px[1] = next_jy;
         FrameJitterEntry& fj = g_frame_jitter[(uint32_t)next_frame & 15u];
         fj.jx = next_jx;
         fj.jy = next_jy;
         MemoryBarrier();
         InterlockedExchange(&fj.frame, next_frame);
      }
      else
      {
         if (g_matjit_mode_auto)
         {
            // The auto mode existed only to serve the jitter; leaving it on with a stale pixel
            // offset would freeze the picture at the last shifted matrix.
            InterlockedExchange(&g_matjit_mode, 0);
            g_matjit_mode_auto = false;
         }
         FrameJitterEntry& fj = g_frame_jitter[(uint32_t)next_frame & 15u];
         if (g_matjit_mode == 0)
         {
            fj.jx = next_jx;
            fj.jy = next_jy;
            MemoryBarrier();
            InterlockedExchange(&fj.frame, next_frame);
         }
         else
         {
            // Manual matjit.txt mode: leave slot invalidated so ComputeFrameMatJitDelta falls
            // back to g_matjit_px while DLSS falls back to game_device_data.jitter_px.
            InterlockedExchange(&fj.frame, -1);
         }
      }

      const LONG ending_ref_frame = InterlockedCompareExchange(&g_sticky_ref_frame, 0, 0);
      InterlockedExchange(&g_frame_geom_jit_writes[(uint32_t)next_frame & 15u], 0);
      MemoryBarrier();
      InterlockedExchange(&g_pass_frame_id, next_frame);
      StickyTick(ending_ref_frame);

#if !DEVELOPMENT
      {
         // The release build has no diag trace, so the only proof that the patch is live has to
         // go to ReShade.log: one line every ~4 s (the same convention the view size hook uses).
         static int s_report_tick = 0;
         if ((++s_report_tick % 240) == 0)
         {
            float rep_jx = g_matjit_px[0], rep_jy = g_matjit_px[1];
            GetFrameJitterPx((uint32_t)ending_frame, rep_jx, rep_jy);
            char buffer[192];
            sprintf_s(buffer, "[Luma] SR: camera patch mode=%ld px=%.3f %.3f binds=%d writes=%ld patch_off=%ld",
               (long)g_matjit_mode, rep_jx, rep_jy, g_scene_bind_count,
               (long)g_patch_written, (long)g_patch_off);
            reshade::log::message(reshade::log::level::info, buffer);
            // 44: the one line that says whether the jitter is really running. writes is the ref38
            // writer's count since the last report (a full scene is a few thousand blocks per
            // frame, so a value in the single digits means the patch is only hitting a handful),
            // ref is the reference matrix length (>0 proves the readback ran), active is the
            // offset that was applied on the frame just rendered.
            {
               char jit_buffer[448];
               const int jit_active = (rep_jx != 0.0f || rep_jy != 0.0f) ? 1 : 0;
               const LONG jit_writes = InterlockedExchange(&g_ref38_written, 0);
               // 68: who wrote. "writes" above only counts the ref38 sweep and the table; mode 35
               // has its own counters, and without them a clean run cannot be told apart from a
               // run that silently wrote nothing at all (both look like zero dark frames).
               const LONG jit_v2w = (LONG)InterlockedExchange((volatile LONG*)&g_v2_written, 0);
               const LONG jit_v2b = (LONG)InterlockedExchange((volatile LONG*)&g_v2_blocks, 0);
               const LONG jit_v2h = (LONG)InterlockedExchange((volatile LONG*)&g_v2_hits, 0);
               // 65: torn = reader attempts that overlapped a reference publish and were retried.
               // Non-zero proves the race this build removes was actually firing.
               const LONG jit_torn = InterlockedExchange(&g_jit_ref_tears, 0);
               const LONG jit_spins = InterlockedExchange(&g_jit_ref_spins, 0);
               const LONG jit_refused = InterlockedExchange(&g_jit_ref_refused, 0);
               const LONG jit_jumps = InterlockedExchange(&g_jit_ref_jumps, 0);
               // 66: distance from the live reference, in half-decade buckets (0.5 / 2 / 5 / 20 /
               // 50 / above), plus the threshold actually in force in hundredths of a percent.
               LONG d0 = InterlockedExchange(&g_jit_ref_dhist[0], 0);
               LONG d1 = InterlockedExchange(&g_jit_ref_dhist[1], 0);
               LONG d2 = InterlockedExchange(&g_jit_ref_dhist[2], 0);
               LONG d3 = InterlockedExchange(&g_jit_ref_dhist[3], 0);
               LONG d4 = InterlockedExchange(&g_jit_ref_dhist[4], 0);
               LONG d5 = InterlockedExchange(&g_jit_ref_dhist[5], 0);
               // 78: gad / gae - handles the groupall verdict dropped whole and the entries those
               // handles would have stored (see g_group_all). Both 0 with groupall=1 means no set
               // was ever split, i.e. the pre-pass never had to fire.
               const LONG ga_handles = InterlockedExchange(&g_shit_group_drop_handles, 0);
               const LONG ga_entries = (LONG)InterlockedExchange64(&g_shit_group_drop_entries, 0);
               sprintf_s(jit_buffer, "[Luma] SR: jit mode=%ld writes=%ld v2w=%ld v2b=%ld v2h=%ld tabw=%ld moved=%ld active=%d ref=%ld torn=%ld spins=%ld jrej=%ld jjmp=%ld jp=%ld d=%ld,%ld,%ld,%ld,%ld,%ld gad=%ld gae=%ld",
                  (long)g_matjit_mode, (long)jit_writes, (long)jit_v2w, (long)jit_v2b, (long)jit_v2h,
                  (long)InterlockedExchange64(&g_shit_writes, 0),
                  (long)g_cam_moved_frame, jit_active,
                  (long)g_taa_cb_len, (long)jit_torn, (long)jit_spins, (long)jit_refused, (long)jit_jumps,
                  (long)g_jit_ref_jump_x1e4, d0, d1, d2, d3, d4, d5, ga_handles, ga_entries);
               reshade::log::message(reshade::log::level::info, jit_buffer);
            }
            // 44: the sticky delivery has to be verifiable in a release build, which has no diag
            // log. active = the offset that was actually applied on the frame just rendered.
            char sticky_buffer[320];
            const int sticky_active = (rep_jx != 0.0f || rep_jy != 0.0f) ? 1 : 0;
            // The miss counters are per map x entry, so their absolute value is meaningless; the
            // change over one report is what says which assumption broke. Same for the gate:
            // "ms>0 && mv==0" is a gate that really closes, "ms==0" is a starved gate.
            const LONG period_mh = InterlockedExchange(&g_sticky_miss_handle, 0);
            const LONG period_mr = InterlockedExchange(&g_sticky_miss_region, 0);
            const LONG period_mc = InterlockedExchange(&g_sticky_miss_content, 0);
            const LONG period_ms = InterlockedExchange(&g_sticky_samples, 0);
            const LONG period_mv = InterlockedExchange(&g_sticky_moved_events, 0);
            sprintf_s(sticky_buffer, "[Luma] SR: sticky n=%d h0=%llX off0=%llu active=%d moved=%ld len=%ld cam=%ld p40=%d big=%d staged=%ld ident=%ld w=%ld maps=%ld mh=%ld mr=%ld mc=%ld ms=%ld mv=%ld",
               (int)g_sticky_n, (unsigned long long)g_sticky[0].handle,
               (unsigned long long)g_sticky[0].offset, sticky_active, (long)g_cam_moved_frame,
               (long)g_taa_cb_len, (long)g_taa_cam_valid, g_p40_hit_rt_n, g_p42_big_n,
               (long)g_sticky_staged, (long)g_sticky_identify,
               (long)g_sticky_writes, (long)g_sticky_regions,
               (long)period_mh, (long)period_mr, (long)period_mc, (long)period_ms, (long)period_mv);
            reshade::log::message(reshade::log::level::info, sticky_buffer);
            // 47: the hit table path. n = published entries, cov/miss are lifetime counters (the
            // rebuild trigger compares them over 240 frame windows), w = blocks written from the
            // table. "cov" not moving means no map covers a single entry, i.e. the handles rotated.
            if (g_sticky_enable == 2)
            {
               char table_buffer[448];
               StickyTable* live = StickyTableLive();
               // 52: n is now one frame of writes (~400) instead of four, cov/miss are 64 bit, and
               // the miss is split into content / stale / handle gone so a bad window says why.
               // 57: pubstale = frames since the published table was committed. It is the one number
               // that says the run is delivering from an old table while a scan is open (pubstale
               // climbing with scan=1) instead of having lost the table entirely (pub=0).
               // 66: wd = how far the blocks that were written sat from the reference (identical /
               // within 1e-3 / within the old 2% / beyond), band = refusals the old 2% gate would
               // have written. wd1 climbing means the new tolerance is still doing work; band > 0
               // means the loose gate really was feeding writes.
               const LONG pubstale = (g_shit_pub_frame > 0) ? ((LONG)g_pass_frame_id - (LONG)g_shit_pub_frame) : -1;
               const LONG wd0 = InterlockedExchange(&g_shit_wd[0], 0);
               const LONG wd1 = InterlockedExchange(&g_shit_wd[1], 0);
               const LONG wd2 = InterlockedExchange(&g_shit_wd[2], 0);
               const LONG wd3 = InterlockedExchange(&g_shit_wd[3], 0);
               const LONG band = InterlockedExchange(&g_shit_band, 0);
               sprintf_s(table_buffer, "[Luma] SR: sticky table n=%ld handles=%ld cov=%lld miss=%lld alrdy=%lld w=%lld pub=%ld pubstale=%ld scan=%ld fails=%ld lastcov=%ld win=%ld/%ld stale=%ld gone=%ld refunc=%ld wd=%ld,%ld,%ld,%ld band=%ld eps=%ld",
                  (long)((live != nullptr) ? live->n : 0), (long)((live != nullptr) ? live->handle_count : 0),
                  (long long)g_shit_covered, (long long)g_shit_miss,
                  (long long)g_shit_already, (long long)g_shit_writes, (long)g_shit_pub_frame,
                  (long)pubstale, (long)g_shit_scanning, (long)g_shit_scan_fail,
                  (long)g_shit_last_cov_frame, (long)g_shit_win_cov, (long)g_shit_win_miss,
                  (long)g_shit_stale, (long)g_shit_handle_gone, (long)g_shit_ref_unconfirmed,
                  wd0, wd1, wd2, wd3, band, (long)g_ref_match_x1e6);
               reshade::log::message(reshade::log::level::info, table_buffer);
            }
         }
      }
#endif

      game_device_data.has_drawn_tonemap = false;
      device_data.has_drawn_main_post_processing = true;

      // The camera we just rendered with becomes the reprojection source next frame.
      game_device_data.cam_previous = game_device_data.cam_current;

      // Debug toggle driven by a file, because injected keyboard input never reaches the
      // game (it uses DirectInput8 and filters SendInput). Lets us A/B without touching
      // the ImGui panel by hand.
      static int s_toggle_tick = 0;
      ++s_toggle_tick;
      if (s_toggle_tick == 1 || (s_toggle_tick % 120) == 0)
      {
         // [Luma SR] switches: existing legacy .txt files override the ini/default values.
         ApplyLegacySrSwitchOverrides();

         // 55: hard write switch. Read after jitsticky so a run can say "table on, writes off".
         FILE* patch_off_toggle = nullptr;
         if (SwitchOpen(&patch_off_toggle, "patch_off.txt", "r"))
         {
            int value = 0;
            // Tracks the file both ways: the A/B flips it inside one game session, and a latch
            // that only ever set the flag left every "off" group silently still off.
            if (fscanf_s(patch_off_toggle, "%d", &value) == 1)
               g_patch_off = (value != 0) ? 1 : 0;
            fclose(patch_off_toggle);
         }

         // 56: tablediag. Not a behaviour switch: it only decides whether the frame boundary prints
         // the table delivery line. Two way, so it can be flipped inside one session.
         FILE* tablediag_toggle = nullptr;
         if (SwitchOpen(&tablediag_toggle, "tablediag.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(tablediag_toggle, "%d", &value) == 1)
               g_tablediag = (value == 2) ? 2 : (value != 0) ? 1 : 0;   // 69: 2 = per frame line
            fclose(tablediag_toggle);
         }

         // 67: writer attribution. Two switches, read like every other one (both ways), that leave
         // the path reading and recording but stop it storing. Only a debug knob: the product runs
         // with both files at 0.
         FILE* sweep_off_toggle = nullptr;
         if (SwitchOpen(&sweep_off_toggle, "sweepoff.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(sweep_off_toggle, "%d", &value) == 1)
               InterlockedExchange(&g_sweep_off, (value != 0) ? 1 : 0);
            fclose(sweep_off_toggle);
         }
         FILE* rescan_store_toggle = nullptr;
         if (SwitchOpen(&rescan_store_toggle, "rescanstore.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(rescan_store_toggle, "%d", &value) == 1)
               InterlockedExchange(&g_rescan_store, (value != 0) ? 1 : 0);
            fclose(rescan_store_toggle);
         }
         FILE* deliver_off_toggle = nullptr;
         if (SwitchOpen(&deliver_off_toggle, "deliveroff.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(deliver_off_toggle, "%d", &value) == 1)
               InterlockedExchange(&g_deliver_off, (value != 0) ? 1 : 0);
            fclose(deliver_off_toggle);
         }
         // 68: the sweep uses the delivery's identity (see g_sweep_tight).
         FILE* sweep_tight_toggle = nullptr;
         if (SwitchOpen(&sweep_tight_toggle, "sweeptight.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(sweep_tight_toggle, "%d", &value) == 1)
               InterlockedExchange(&g_sweep_tight, (value != 0) ? 1 : 0);
            fclose(sweep_tight_toggle);
         }
         // 68: the sweep as the only writer (see g_sweep_sole).
         FILE* sweep_sole_toggle = nullptr;
         if (SwitchOpen(&sweep_sole_toggle, "sweepsole.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(sweep_sole_toggle, "%d", &value) == 1)
               InterlockedExchange(&g_sweep_sole, (value != 0) ? 1 : 0);
            fclose(sweep_sole_toggle);
         }
         // 69: scanwin.txt / refskip.txt (see g_scan_win, g_ref_skip).
         FILE* scanwin_toggle = nullptr;
         if (SwitchOpen(&scanwin_toggle, "scanwin.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(scanwin_toggle, "%d", &value) == 1)
               InterlockedExchange(&g_scan_win, (value != 0) ? 1 : 0);
            fclose(scanwin_toggle);
         }
         FILE* refskip_toggle = nullptr;
         if (SwitchOpen(&refskip_toggle, "refskip.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(refskip_toggle, "%d", &value) == 1)
               InterlockedExchange(&g_ref_skip, (value != 0) ? 1 : 0);
            fclose(refskip_toggle);
         }
         // 68: accept a block that holds ref(frame-1) and rewrite it (see g_ref_prev_ok).
         FILE* refprev_toggle = nullptr;
         if (SwitchOpen(&refprev_toggle, "refprev.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(refprev_toggle, "%d", &value) == 1)
               InterlockedExchange(&g_ref_prev_ok, (value != 0) ? 1 : 0);
            fclose(refprev_toggle);
         }
         // 68: structural identity + in-place shift (see g_struct_id).
         FILE* struct_toggle = nullptr;
         if (SwitchOpen(&struct_toggle, "structid.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(struct_toggle, "%d", &value) == 1)
               InterlockedExchange(&g_struct_id, (value != 0) ? 1 : 0);
            fclose(struct_toggle);
         }
         // 67: which pass's copies the delivery is allowed to write (see StickyRtAllowed).
         FILE* rtmask_toggle = nullptr;
         if (SwitchOpen(&rtmask_toggle, "rtmask.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(rtmask_toggle, "%d", &value) == 1 && value >= 0 && value <= 4)
               InterlockedExchange(&g_rt_mask, value);
            fclose(rtmask_toggle);
         }
         // 67: keep the table's coverage monotone across rebuilds.
         FILE* union_toggle = nullptr;
         if (SwitchOpen(&union_toggle, "tableunion.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(union_toggle, "%d", &value) == 1)
               InterlockedExchange(&g_table_union, (value != 0) ? 1 : 0);
            fclose(union_toggle);
         }
         // 67: run the sweep on every map (fills the holes the table leaves inside one frame).
         FILE* sweepmap_toggle = nullptr;
         if (SwitchOpen(&sweepmap_toggle, "sweepmap.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(sweepmap_toggle, "%d", &value) == 1)
               InterlockedExchange(&g_force_sweep_map, (value != 0) ? 1 : 0);
            fclose(sweepmap_toggle);
         }

         // 56: the coverage gate's threshold, in percent of a map's decidable entries. 0 (and a
         // missing file) disables it, so the product can A/B it inside one session like every other
         // switch here. Written both ways on purpose - see the patch_off latch of 55.
         FILE* minpct_toggle = nullptr;
         if (SwitchOpen(&minpct_toggle, "tabledeliver_minpct.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(minpct_toggle, "%d", &value) == 1)
               g_tabledeliver_minpct = (value > 0 && value <= 100) ? value : 0;
            fclose(minpct_toggle);
         }

         if (g_matjit_mode == 12)
            DiagLogF("MATJIT querycost draws=%ld hits=%ld binds=%d",
               (long)g_cb_query_draws, (long)g_cb_query_hits, g_scene_bind_count);

         if (g_matjit_mode == 13 || g_matjit_mode == 16 || g_matjit_mode == 17 ||
            g_matjit_mode == 18 || g_matjit_mode == 19 || g_matjit_mode == 20 ||
            g_matjit_mode == 21)
         {
            int captured = 0;
            for (int i = 0; i < g_scene_bind_count; ++i)
               captured += g_scene_binds[i].captured ? 1 : 0;
            DiagLogF("MATJIT rebind binds=%d captured=%d created=%ld draws=%ld uploads=%ld",
               g_scene_bind_count, captured, (long)g_rebind_created, (long)g_rebind_draws,
               (long)g_rebind_uploads);
         }

         if (g_matjit_mode == 8 || g_matjit_mode == 15 || g_matjit_mode == 9 || g_matjit_mode == 22 ||
            g_matjit_mode == 23 || g_matjit_mode == 24 || g_matjit_mode == 25 ||
            g_matjit_mode == 26 || g_matjit_mode == 27 || g_matjit_mode == 28 ||
            g_matjit_mode == 29 || g_matjit_mode == 30 || g_matjit_mode == 32 ||
            g_matjit_mode == 33 || g_matjit_mode == 34 || g_matjit_mode == 35 ||
            g_matjit_mode == 36 || g_matjit_mode == 37 || g_matjit_mode == 38 ||
            g_matjit_mode == 40)
         {
            int mapseen = 0, hit = 0, miss = 0;
            for (int i = 0; i < g_scene_bind_count; ++i)
            {
               mapseen += g_scene_binds[i].mapseen ? 1 : 0;
               hit += (g_scene_binds[i].state == 1) ? 1 : 0;
               miss += (g_scene_binds[i].state == 2) ? 1 : 0;
            }
            DiagLogF("MATJIT binds=%d mapseen=%d hit=%d miss=%d dropped=%ld unmap_ev=%ld patched=%ld calls=%ld resolved=%ld wrote=%ld",
               g_scene_bind_count, mapseen, hit, miss, (long)g_bind_dropped, (long)g_bind_unmap_events,
               (long)g_bind_patch_count, (long)g_patch_calls, (long)g_patch_resolved,
               (long)g_patch_written);
            g_patch_calls = 0;
            g_patch_resolved = 0;
            g_patch_written = 0;
         }

         // Mode 25 report: which slot holds the camera, at which constant inside the window,
         // and which pass the camera carrying binds feed. Every 60 frames keeps it readable.
         if (g_matjit_mode == 25 && (g_pass_frame_id % 60) == 0)
            LogSlotProbe();
         if (g_matjit_mode == 29 && (g_pass_frame_id % 120) == 0)
            LogMatchProbe();
         if (g_matjit_mode == 30 && (g_pass_frame_id % 120) == 0)
            LogRotationProbe();
         if (g_matjit_mode == 31 && (g_pass_frame_id % 120) == 0)
            LogVpHistogram();
         if (g_matjit_mode == 36 && (g_pass_frame_id % 60) == 0)
            LogRefProbe();
         if (g_matjit_mode == 37 && (g_pass_frame_id % 120) == 0)
            LogRef37Probe();
         if (g_matjit_mode == 38 && (g_pass_frame_id % 120) == 0)
            LogRef38Probe();
         if (g_matjit_mode == 40 && (g_pass_frame_id % 120) == 0)
            LogP40Probe();
         // Same report, but produced while a restricted writer is already running, so the pass
         // table it fills is the one that writer needs.
         if (g_matjit_mode == 38 && g_ref_only_rt && g_p42_big_n == 0 &&
            (g_pass_frame_id % 60) == 0)
            LogP40Probe();
         if (g_matjit_mode >= 33 && g_matjit_mode <= 35 && (g_pass_frame_id % 120) == 0)
            LogV2Probe();

#if DEVELOPMENT
         EngineSettings::Tick(device_data.output_resolution.x, device_data.output_resolution.y);
#endif
         // Cost probe switches (see g_cam_readback / g_taa_dump).
         {
            FILE* cam_file = nullptr;
            if (SwitchOpen(&cam_file, "camread.txt", "r"))
            {
               int value = 1;
               if (fscanf_s(cam_file, "%d", &value) == 1)
                  g_cam_readback = (value != 0);
               fclose(cam_file);
            }

            FILE* taa_file = nullptr;
            if (SwitchOpen(&taa_file, "taadump.txt", "r"))
            {
               int value = 0;
               if (fscanf_s(taa_file, "%d", &value) == 1)
                  g_taa_dump = (value != 0);
               fclose(taa_file);
            }
         }
      }

   }

   void LoadConfigs() override
   {
      reshade::api::effect_runtime* runtime = nullptr;

      // ReShade.ini is ready here, so load its values.
      reshade::get_config_value(runtime, NAME, "FSRSharpness", s_fsr_sharpness);
      s_fsr_sharpness = std::clamp(s_fsr_sharpness, 0.f, 1.f);

      // HDR parameters (handoff 37, section 3). On first run, i.e. no [Luma HDR] section yet, seed
      // them from whatever Luma ended up with so the picture does not change on its own; after
      // that the ini is the only source.
      // Nothing is written back here: a value only lands in the ini once the user moves the
      // slider, so these stay a "not configured yet" path and the seed is re-evaluated per
      // session instead of freezing whatever happened to be read the first time.
      if (!reshade::get_config_value(runtime, s_hdr_config_section, "PaperWhite", s_hdr_paper_white) ||
          s_hdr_paper_white < 1.f)
      {
         // Seed from the literal ScenePaperWhite in the ini, NOT from the cbuffer: at this point
         // Luma's own load has already been through the use_os_reference_white_level branch and
         // can report 203 while the file says 365/390 (handoff 37, section 3.2). 250 is the
         // fallback when the key is absent too (the old 390/700 values compensated the broken EOTF).
         float luma_paper_white = 0.f;
         if (!reshade::get_config_value(runtime, "Luma", "ScenePaperWhite", luma_paper_white) ||
             luma_paper_white < 1.f)
            luma_paper_white = 250.f;
         s_hdr_paper_white = luma_paper_white;
      }
      if (!reshade::get_config_value(runtime, s_hdr_config_section, "PeakWhite", s_hdr_peak_white) ||
          s_hdr_peak_white < 1.f)
         s_hdr_peak_white = 1000.f;
      if (!reshade::get_config_value(runtime, s_hdr_config_section, "Contrast", s_hdr_contrast) ||
          s_hdr_contrast <= 0.f)
         s_hdr_contrast = 1.f;
      if (!reshade::get_config_value(runtime, s_hdr_config_section, "Gamma", s_hdr_gamma) ||
          s_hdr_gamma <= 0.f)
         s_hdr_gamma = 1.f;
      if (!reshade::get_config_value(runtime, s_hdr_config_section, "Tonemap", s_hdr_tonemap) ||
          s_hdr_tonemap < 0 || s_hdr_tonemap > 4)
         s_hdr_tonemap = 0;
   }

   void DrawImGuiSettings(DeviceData& device_data) override
   {
      reshade::api::effect_runtime* runtime = nullptr;

      // ---- upscale quality (render scale) ----
      // The hooked function (NDSEffectPassResource::vfunc+0xA0) is a self contained
      // "rebuild every post chain resource for this size", so a scale change no longer
      // needs a restart: the slider updates the live scale, writes [Luma SR] RenderScale
      // in ReShade.ini (what a fresh start reads) and asks OnPresent to replay the engine's own rebuild at the
      // next frame boundary once the value has been stable for a moment. FSR re-creates
      // its context on its own (UpdateSettings), DLSS takes the sizes per frame.
      static float s_scale_slider = -1.0f;
      if (s_scale_slider < 0.0f)
         s_scale_slider = s_view_scale;
      ImGui::Text("Upscale quality");
      if (ImGui::SliderFloat("##sr_render_scale", &s_scale_slider, 0.5f, 1.0f, "%.3f") && !s_panel_slider_off)
      {
         s_view_scale = s_scale_slider;
         WriteSrRateFile(s_scale_slider);
         s_scale_pending = true;
         if (s_live_apply_enabled)
         {
            InterlockedExchange(&s_apply_change_tick, (LONG)GetTickCount());
            InterlockedExchange(&s_apply_pending, 1);
         }
      }
      ImGui::Text("  render %ux%u -> output %ux%u  (%.2fx)", (unsigned)g_graph_width,
         (unsigned)g_graph_height, (unsigned)device_data.output_resolution.x,
         (unsigned)device_data.output_resolution.y,
         (s_scale_slider > 0.0f) ? (1.0f / s_scale_slider) : 1.0f);
      ImGui::Text(s_live_apply_enabled ? (s_scale_pending ? "  applying at the next frame boundary"
                                                          : "  applied immediately (saved to ReShade.ini [Luma SR] for the next launch)")
                                       : "  takes effect after a restart of the game (live_apply.txt = 0)");
      ImGui::Separator();

#if ENABLE_SR
      if (device_data.sr_type == SR::Type::FSR)
      {
         if (ImGui::SliderFloat("FSR Sharpness", &s_fsr_sharpness, 0.f, 1.f, "%.2f"))
            reshade::set_config_value(runtime, NAME, "FSRSharpness", s_fsr_sharpness);
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("RCAS sharpening applied after FSR 3 upscaling.\n0 = no sharpening, 1 = maximum.");
      }
#endif

      // ---- HDR picture (handoff 37, section 3) ----
      // Stored by the addon in [Luma HDR] of ReShade.ini and pushed to the replacement composite
      // shader every frame, so a drag is visible immediately and the value survives a restart.
      // Both curve parameters are applied in the linear scene domain and the paper white scaling
      // happens after them, which keeps the contrast pivot at the engine's 0.18 scene grey.
      // 1.0 is an exact no-op for contrast and gamma, so the calibrated image is unchanged.
      ImGui::Separator();
      ImGui::Text("HDR picture");
      {
         int display_mode = (int)cb_luma_global_settings.DisplayMode;
         if (display_mode < 0 || display_mode > 1)
            display_mode = 1;
         if (ImGui::Combo("Display Mode", &display_mode, "SDR\0HDR\0"))
         {
            cb_luma_global_settings.DisplayMode = (DisplayModeType)display_mode;
            device_data.cb_luma_global_settings_dirty = true;
            reshade::set_config_value(runtime, "Luma", "DisplayMode", display_mode);
            InterlockedExchange(&g_hdr10_sc_enforce_countdown, 4);
         }
         if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("SDR writes gamma 2.2 into G22_NONE_P709; HDR switches the swapchain\n"
                              "to HDR10 BT.2020 PQ (R10G10B10A2 + G2084_NONE_P2020).");
      }
      if (ImGui::SliderFloat("Paper white (nit)", &s_hdr_paper_white, 80.f, 600.f, "%.0f"))
         reshade::set_config_value(runtime, s_hdr_config_section, "PaperWhite", s_hdr_paper_white);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("Scene value 1.0 lands here in HDR mode. 203 is the SDR reference;\n"
                           "250 is the calibrated starting point for this game. Ignored in SDR mode.");
      if (ImGui::SliderFloat("Peak white (nit)", &s_hdr_peak_white, 400.f, 4000.f, "%.0f"))
         reshade::set_config_value(runtime, s_hdr_config_section, "PeakWhite", s_hdr_peak_white);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("HDR10 peak luminance ceiling (MaxMasteringLuminance / MaxCLL\n"
                           "metadata) and the white point of the highlight curve: output\n"
                           "nits are clamped to this value.");
      if (ImGui::SliderFloat("Contrast", &s_hdr_contrast, 0.5f, 2.0f, "%.3f"))
         reshade::set_config_value(runtime, s_hdr_config_section, "Contrast", s_hdr_contrast);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("pow(c / 0.18, contrast) * 0.18 in linear light: the formula the\n"
                           "engine's own composite used. 1.0 = off.");
      if (ImGui::SliderFloat("Gamma", &s_hdr_gamma, 0.5f, 2.0f, "%.3f"))
         reshade::set_config_value(runtime, s_hdr_config_section, "Gamma", s_hdr_gamma);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("pow(c, 1 / gamma) in linear light, before the paper white scale.\n"
                           "1.0 = off, above 1 lifts mid tones, below 1 deepens them.");
      if (ImGui::Combo("Highlight curve", &s_hdr_tonemap, s_hdr_tonemap_names))
         reshade::set_config_value(runtime, s_hdr_config_section, "Tonemap", s_hdr_tonemap);
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
         ImGui::SetTooltip("HDR only, applied after contrast / gamma and before the paper white scale.\n"
                           "Every curve is normalised through 18%% grey, so mid tones stay put and only the\n"
                           "range above them is bent. Peak white is the white point, i.e. how much room the\n"
                           "curve has: with peak 1000 and paper 365 the ceiling is 2.74x SDR white.\n"
                           "Reinhard / ACES are the calm ones, Hable and GT have a harder shoulder.");
      ImGui::Text("  display mode %u (%s), saved under [%s]", (unsigned)cb_luma_global_settings.DisplayMode,
         (int)cb_luma_global_settings.DisplayMode == 0 ? "SDR: paper white ignored" : "HDR",
         s_hdr_config_section);
   }

   void PrintImGuiAbout() override
   {
      // Remember to credit Luma developers, the game mod creators, and all third party code that is used (plus, optionally, testers too)
      ImGui::Text("Digimon Story Time Stranger Luma mod - HDR10 / scRGB, DLSS & FSR 3.1 super resolution.\nBuilt with Luma Framework by Filoppi and contributors.");
   }
};

// DIAG: temporary instrumentation (startup only, compiled out of release builds)
#if DEVELOPMENT
static void DiagLog(const char* step)
{
   FILE* f = nullptr;
   if (SwitchOpen(&f, "dllmain_trace.txt", "a"))
   {
      fprintf(f, "%s\n", step);
      fclose(f);
   }
}

static void DiagLogPtr(const char* tag, const void* ptr)
{
   FILE* f = nullptr;
   if (SwitchOpen(&f, "dllmain_trace.txt", "a"))
   {
      fprintf(f, "%s ptr=%p\n", tag, ptr);
      fclose(f);
   }
}

static void DiagLogInt(const char* tag, int v)
{
   FILE* f = nullptr;
   if (SwitchOpen(&f, "dllmain_trace.txt", "a"))
   {
      fprintf(f, "%s val=%d\n", tag, v);
      fclose(f);
   }
}
#else
#define DiagLog(x) ((void)0)
#define DiagLogPtr(x, y) ((void)0)
#define DiagLogInt(x, y) ((void)0)
#endif // DEVELOPMENT

// This is where everything starts from, the very first call to the dll.
BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
   if (ul_reason_for_call != DLL_PROCESS_ATTACH)
   {
      BOOL r = CoreMain(hModule, ul_reason_for_call, lpReserved);
      if (ul_reason_for_call == DLL_PROCESS_DETACH && lpReserved == nullptr)
      {
#if DEVELOPMENT
         RemoveDiagExceptionLogger();
#endif
         MH_DisableHook(MH_ALL_HOOKS);
         MH_Uninitialize();
      }
      return r;
   }

   DiagLog("1 attach");
   {
      DiagLogPtr("1i project_name", (const void*)PROJECT_NAME);
      const char* project_name = PROJECT_NAME;
      DiagLogInt("1j first char", (int)project_name[0]);
      const char* cleared_project_name = (project_name[0] == '_') ? (project_name + 1) : project_name; // Remove the potential "_" at the beginning. This can include spaces!

      uint32_t mod_version = 4; // Increase this to reset the game settings and shader binaries after making large changes to your mod
      Globals::SetGlobals(cleared_project_name, "Digimon Story Time Stranger Luma mod", "", mod_version);
      DiagLog("1a setglobals ok");

      // The following can be toggled in the dev settings (it generally only fully applies after changing the game's resolution).
      // Default these to "false" for the mod to not do "anything" that might cause issues with the game by default.
      // S3b: noscupgrade.txt (game folder / Binaries) opted out of taking the swapchain over. Read once here
      // because the upgrade can only be chosen when the swapchain is created ("core.hpp" comment: it can't be
      // switched back to None at runtime), and both variables have to move together: the copy redirection
      // paths test "swapchain_upgrade_type > None" on their own. The composite replacement
      // (Composite_0xC0858664) already outputs the final encoded image (SDR gamma 2.2 / HDR10 PQ /
      // scRGB); see the DisplayMode override in RunFinalUpscale.
      bool no_swapchain_upgrade = false;
      {
         FILE* upgrade_toggle = nullptr;
         if (SwitchOpen(&upgrade_toggle, "noscupgrade.txt", "r"))
         {
            int value = 0;
            if (fscanf_s(upgrade_toggle, "%d", &value) == 1)
               no_swapchain_upgrade = (value != 0);
            fclose(upgrade_toggle);
         }
      }
      InterlockedExchange(&g_no_swapchain_upgrade, no_swapchain_upgrade ? 1 : 0);
      swapchain_format_upgrade_type = no_swapchain_upgrade ? TextureFormatUpgradesType::None : TextureFormatUpgradesType::AllowedEnabled;
      swapchain_upgrade_type        = no_swapchain_upgrade ? SwapchainUpgradeType::None : SwapchainUpgradeType::HDR10;
      // Composite_0xC0858664 already outputs the final encoded image (SDR gamma 2.2 / HDR10 PQ /
      // scRGB), even when noscupgrade.txt=1 leaves the RGBA8 back buffer un-upgraded. Luma's
      // Display Composition must stay off or it would gamma encode the image a second time.
      force_disable_display_composition = true;
      texture_format_upgrades_type = TextureFormatUpgradesType::AllowedEnabled;
      // Texture upgrades (8 bit unorm and 11 bit float etc to 16 bit float)
      texture_upgrade_formats = {
            reshade::api::format::r8g8b8a8_unorm,
            reshade::api::format::r8g8b8a8_unorm_srgb,
            reshade::api::format::r8g8b8a8_typeless,
            reshade::api::format::r8g8b8x8_unorm,
            reshade::api::format::r8g8b8x8_unorm_srgb,
            reshade::api::format::b8g8r8a8_unorm,
            reshade::api::format::b8g8r8a8_unorm_srgb,
            reshade::api::format::b8g8r8a8_typeless,
            reshade::api::format::b8g8r8x8_unorm,
            reshade::api::format::b8g8r8x8_unorm_srgb,
            reshade::api::format::b8g8r8x8_typeless,

            reshade::api::format::r10g10b10a2_unorm,
            reshade::api::format::r10g10b10a2_typeless,

            //reshade::api::format::r16g16b16a16_unorm,

            reshade::api::format::r11g11b10_float,
      };
      // Set this to the size and type of the main color grading LUT you might want to upgrade (optional)
      DiagLog("1b upgrade settings start");
      texture_format_upgrades_lut_size = 32;
      texture_format_upgrades_lut_dimensions = LUTDimensions::_2D;
		// In case the textures failed to upgrade, tweak the filtering conditions to be more lenient (e.g. aspect ratio checks etc).
      texture_format_upgrades_2d_size_filters = 0 | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainResolution | (uint32_t)TextureFormatUpgrades2DSizeFilters::SwapchainAspectRatio;

      // Update samples to override the bias, based on the rendering resolution etc
      // Upgrade world ANISOTROPIC samplers to 16x AF + conservative negative MipLODBias
      // (0.5 * log2(render/output), clamped to [-0.5, 0.0]) to restore texture crispness
      // under 0.5x DLSS without triggering high-frequency distant-wall moire.
      enable_samplers_upgrade = true;
      force_upgrade_linear_samplers = false;
      // The game bakes a -2.0 MipLODBias into 7/9 anisotropic and 2 world LINEAR samplers.
      // mode=5 overwrites it with the clean SR conservative bias (-0.5) instead of stacking
      // on top of it (Build 107 reached -2.5, a 5.6x overshoot), while the world 3D
      // MIN_MAG_MIP_LINEAR samplers are upgraded to 16x AF.
      samplers_upgrade_mode = 5;
      force_upgrade_world_linear_samplers = true;
      // Build 109: default the DLSS render preset to K (11). A value stored in ReShade.ini's
      // [Luma] DLSSRenderPreset still overrides this when the user changes it in the ReShade UI.
      dlss_render_preset = 11;

      // Create your game sub-class instance (it will be automatically destroyed on exit).
      // You do not need to do this if you have no custom data to store.
      DiagLog("1e before new DigimonSTTSGame");
      game = new DigimonSTTSGame();
      DiagLog("2 pre-coremain");
   }

   BOOL r = CoreMain(hModule, ul_reason_for_call, lpReserved);
   DiagLog(r ? "3 coremain TRUE" : "3 coremain FALSE");

   return TRUE;
}
