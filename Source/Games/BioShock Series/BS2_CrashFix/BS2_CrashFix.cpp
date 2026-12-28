// -----------------------------------------------------------------------------
// This code is based on work by gir489
// Source: https://bitbucket.org/gir489/bioshock2crashfix/
// -----------------------------------------------------------------------------

// Adds logging and a stack walker
//#define LOGGING_ENABLED

#include "BS2_CrashFix.h"

#include <windows.h>
#include <fstream>
#include <intrin.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>

#include "../../../Core/utils/system.h"

#ifdef LOGGING_ENABLED
#include <dbghelp.h>
#include <sstream>
#include <format>

#pragma comment(lib, "DbgHelp.lib")
#endif

// Luma: the original project disable "4996" but that doesn't seem to be needed
// TODO: find clang equivalent, but it doesn't seem to send any warnings
#pragma warning(disable: 4731)

static_assert(sizeof(void*) == sizeof(DWORD), "BioShock 2 Remastered is a 32 bit game, the patches below write 32 bit addresses");

namespace
{
	HANDLE fix_thread = NULL;
	std::atomic<bool> fix_thread_done{ false };
	CrashFixLogFunction crash_fix_log_function = nullptr;

	DWORD crash_one_failure_return;
	DWORD crash_one_return;
	DWORD crash_three_failure_return;
	DWORD crash_three_return;
	DWORD crash_four_return;
	DWORD crash_five_failure_return;
	DWORD crash_five_return;
	DWORD crash_six_return;
	DWORD crash_seven_return;
	DWORD crash_seven_failure_return;

	using System::BytePattern;
	using System::ANY;

	// Code patterns of the patched game functions.
	// Absolute addresses and branch offsets are wildcarded, so the same pattern is found in every build that has the same code.
	// "2017" is the original remaster build ("Version.ini" ChangeNumber 122864), "2026" is the December 2026 update (ChangeNumber 29840).

	// FMOD occlusion callback, reads "Level->Actors(0)" to find the zone of the listener and the sound.
	// The 2017 build got the level through the viewport actor, the 2026 build gets it through the engine and dropped the null checks on the level model and actors.
	constexpr BytePattern crash_one_pattern_2017[] = {
		0x8B, 0xB8, 0x10, 0x01, 0x00, 0x00,       // mov edi, [eax+110h]
		0x85, 0xFF,                               // test edi, edi
		0x0F, 0x84, ANY, ANY, ANY, ANY,           // je skip
		0x83, 0xBF, 0xC0, 0x00, 0x00, 0x00, 0x00, // cmp dword ptr [edi+0C0h], 0
		0x0F, 0x84, ANY, ANY, ANY, ANY,           // je skip
		0x8B, 0x47, 0x44,                         // mov eax, [edi+44h]          <- hook (6 bytes)
		0x83, 0x38, 0x00,                         // cmp dword ptr [eax], 0
		0x0F, 0x84, ANY, ANY, ANY, ANY,           // je skip                     <- return
	};
	constexpr size_t crash_one_hook_offset_2017 = 0x1B;
	constexpr size_t crash_one_skip_branch_offset_2017 = 0x21;

	constexpr BytePattern crash_one_pattern_2026[] = {
		0x8B, 0xF8,                               // mov edi, eax
		0x85, 0xFF,                               // test edi, edi
		0x0F, 0x84, ANY, ANY, ANY, ANY,           // je skip
		0x8B, 0x4D, 0xDC,                         // mov ecx, [ebp-24h]          <- hook (6 bytes)
		0x8D, 0x45, 0xC4,                         // lea eax, [ebp-3Ch]
		0x6A, 0x00, 0x6A, 0x00, 0x6A, 0x00,       // push 0 (x3)                 <- return
		0x50,                                     // push eax
		0xE8, ANY, ANY, ANY, ANY,                 // call
		0x8B, 0x47, 0x44,                         // mov eax, [edi+44h]
		0x83, 0xEC, 0x0C,                         // sub esp, 0Ch
		0x8B, 0xCC,                               // mov ecx, esp
		0x8B, 0x10,                               // mov edx, [eax]
	};
	constexpr size_t crash_one_hook_offset_2026 = 0x0A;
	constexpr size_t crash_one_skip_branch_offset_2026 = 0x04;

	// ALT+TAB: reads the first viewport of the engine client
	constexpr BytePattern crash_three_pattern[] = {
		0x53,                                     // push ebx
		0x8B, 0x40, 0x4C,                         // mov eax, [eax+4Ch]
		0x56,                                     // push esi
		0x57,                                     // push edi
		0x8B, 0xF9,                               // mov edi, ecx
		0x8B, 0x40, 0x44,                         // mov eax, [eax+44h]          <- hook (5 bytes)
		0x8B, 0x08,                               // mov ecx, [eax]
		0x8B, 0x01,                               // mov eax, [ecx]              <- return
		0xFF, 0x90, 0x28, 0x01, 0x00, 0x00,       // call dword ptr [eax+128h]
		0x8B, 0xF0,                               // mov esi, eax
		0xFF, 0x15, ANY, ANY, ANY, ANY,           // call dword ptr [import]
		0x3B, 0xF0,                               // cmp esi, eax
		0x0F, 0x85, ANY, ANY, ANY, ANY,           // jne skip
	};
	constexpr size_t crash_three_hook_offset = 0x08;
	constexpr size_t crash_three_skip_branch_offset = 0x1F;

	// Memory release: looks up a hash bucket entry
	constexpr BytePattern crash_four_pattern[] = {
		0x8B, 0xC6,                               // mov eax, esi
		0x8B, 0xD6,                               // mov edx, esi
		0xC1, 0xE8, 0x10,                         // shr eax, 10h
		0xC1, 0xEA, 0x18,                         // shr edx, 18h
		0x0F, 0xB6, 0xC8,                         // movzx ecx, al
		0x8D, 0x87, 0xFC, 0x01, 0x00, 0x00,       // lea eax, [edi+1FCh]
		0xC1, 0xE1, 0x05,                         // shl ecx, 5
		0x03, 0x8C, 0x97, 0x08, 0x02, 0x00, 0x00, // add ecx, [edi+edx*4+208h]   <- hook (10 bytes)
		0x39, 0x41, 0x10,                         // cmp [ecx+10h], eax
		0x74, ANY,                                // je                          <- return
	};
	constexpr size_t crash_four_hook_offset = 0x16;

	// "ID3D11DeviceContext::End()" on a query that failed to be created.
	// The 2026 build handles device removal around it, but still calls it with a null query if "CreateQuery()" failed for any other reason.
	constexpr BytePattern crash_five_pattern[] = {
		0x8B, 0x46, 0x0C,                         // mov eax, [esi+0Ch]          <- hook (5 bytes)
		0xFF, 0x37,                               // push dword ptr [edi]
		0x50,                                     // push eax                    <- return
		0x8B, 0x08,                               // mov ecx, [eax]
		0xFF, 0x51, 0x70,                         // call dword ptr [ecx+70h]
		0x53,                                     // push ebx                    <- skip
		0xFF, 0x15, ANY, ANY, ANY, ANY,           // call dword ptr [LeaveCriticalSection]
		0x5F,                                     // pop edi
		0x5B,                                     // pop ebx
		0x8B, 0x4D, 0xF4,                         // mov ecx, [ebp-0Ch]
		0x5E,                                     // pop esi
	};
	constexpr size_t crash_five_skip_offset = 0x0B;

	// Reverb: the "jne" becomes an unconditional "jmp"
	constexpr BytePattern reverb_pattern[] = {
		0x85, 0xC0,                               // test eax, eax
		0x89, 0x43, 0x04,                         // mov [ebx+4], eax
		0x64, 0xA1, 0x2C, 0x00, 0x00, 0x00,       // mov eax, fs:[2Ch]
		0x8B, 0x0C, 0x88,                         // mov ecx, [eax+ecx*4]
		0x0F, 0x85, ANY, ANY, ANY, ANY,           // jne                         <- patch (2 bytes)
		0xA1, ANY, ANY, ANY, ANY,                 // mov eax, [global]
		0x3B, 0x81, 0x08, 0x01, 0x00, 0x00,       // cmp eax, [ecx+108h]
		0x0F, 0x8F,                               // jg
	};
	constexpr size_t reverb_patch_offset = 0x0E;

	// "appError()": logs the error and then deliberately crashes
	constexpr BytePattern app_error_pattern[] = {
		0x55,                                     // push ebp                    <- hook (5 bytes)
		0x8B, 0xEC,                               // mov ebp, esp
		0xB8, 0x00, 0x20, 0x00, 0x00,             // mov eax, 2000h
		0xE8, ANY, ANY, ANY, ANY,                 // call _chkstk
		0x8D, 0x45, 0x0C,                         // lea eax, [ebp+0Ch]
		0x50,                                     // push eax
		0x8D, 0x45, 0x08,                         // lea eax, [ebp+8]
		0x50,                                     // push eax
		0x8D, 0x85, 0x00, 0xE0, 0xFF, 0xFF,       // lea eax, [ebp-2000h]
		0x68, 0x00, 0x10, 0x00, 0x00,             // push 1000h
		0x50,                                     // push eax
		0xE8, ANY, ANY, ANY, ANY,                 // call (format)
		0x8D, 0x85, 0x00, 0xE0, 0xFF, 0xFF,       // lea eax, [ebp-2000h]
		0x50,                                     // push eax
		0x68, ANY, ANY, ANY, ANY,                 // push L"*** APP_ERROR ***: %s"
		0x6A, 0x01,                               // push 1
		0x68, 0xF8, 0x02, 0x00, 0x00,             // push 2F8h
	};

	// Texture lock (used by Bink movies) called with a null texture. The 2026 build compiled out the asserts, which changed the code after the prologue.
	constexpr BytePattern crash_six_pattern_2017[] = {
		0x55,                                     // push ebp                    <- hook (5 bytes)
		0x8B, 0xEC,                               // mov ebp, esp
		0x6A, 0xFF,                               // push -1
		0x68, ANY, ANY, ANY, ANY,                 // push SEH handler            <- return
		0x64, 0xA1, 0x00, 0x00, 0x00, 0x00,       // mov eax, fs:[0]
		0x50,                                     // push eax
		0x64, 0x89, 0x25, 0x00, 0x00, 0x00, 0x00, // mov fs:[0], esp
		0x81, 0xEC, 0x88, 0x00, 0x00, 0x00,       // sub esp, 88h
		0x53,                                     // push ebx
		0x89, 0x4D, 0xE8,                         // mov [ebp-18h], ecx
		0x8D, 0x95, 0x6C, 0xFF, 0xFF, 0xFF,       // lea edx, [ebp-94h]
		0x8B, 0x4D, 0x08,                         // mov ecx, [ebp+8]
		0x56,                                     // push esi
		0x57,                                     // push edi
		0x52,                                     // push edx
		0x8B, 0x01,                               // mov eax, [ecx]
		0x51,                                     // push ecx
		0xFF, 0x50, 0x28,                         // call dword ptr [eax+28h] (ID3D11Texture2D::GetDesc())
	};
	constexpr BytePattern crash_six_pattern_2026[] = {
		0x55,                                     // push ebp                    <- hook (5 bytes)
		0x8B, 0xEC,                               // mov ebp, esp
		0x6A, 0xFF,                               // push -1
		0x68, ANY, ANY, ANY, ANY,                 // push SEH handler            <- return
		0x64, 0xA1, 0x00, 0x00, 0x00, 0x00,       // mov eax, fs:[0]
		0x50,                                     // push eax
		0x64, 0x89, 0x25, 0x00, 0x00, 0x00, 0x00, // mov fs:[0], esp
		0x81, 0xEC, 0x88, 0x00, 0x00, 0x00,       // sub esp, 88h
		0x89, 0x4D, 0xE8,                         // mov [ebp-18h], ecx
		0x8D, 0x95, 0x6C, 0xFF, 0xFF, 0xFF,       // lea edx, [ebp-94h]
		0x8B, 0x4D, 0x08,                         // mov ecx, [ebp+8]
		0x52,                                     // push edx
		0x51,                                     // push ecx
		0x8B, 0x01,                               // mov eax, [ecx]
		0xFF, 0x50, 0x28,                         // call dword ptr [eax+28h] (ID3D11Texture2D::GetDesc())
	};

	// Walks the chains of a hash table, reading the head of each bucket.
	// The hook is on the bucket read, not on the null check after it, as the chain walk loops back to the compare right after the null check,
	// which would otherwise land in the middle of the jump.
	constexpr BytePattern crash_seven_pattern[] = {
		0x8B, 0x04, 0xB9,                         // mov eax, [ecx+edi*4]        <- hook (5 bytes)
		0x85, 0xC0,                               // test eax, eax
		0x74, ANY,                                // je next_bucket
		0x39, 0x78, 0x0C,                         // cmp [eax+0Ch], edi          <- return (and chain loop target)
		0x75, 0x05,                               // jne
		0x8B, 0x70, 0x14,                         // mov esi, [eax+14h]
		0xEB, 0x03,                               // jmp
		0x8B, 0x70, 0x18,                         // mov esi, [eax+18h]
		0x83, 0x00, 0xFF,                         // add dword ptr [eax], -1
		0x75, 0x0B,                               // jne
		0x6A, 0x1C,                               // push 1Ch
		0x50,                                     // push eax
		0xE8, ANY, ANY, ANY, ANY,                 // call (free)
		0x83, 0xC4, 0x08,                         // add esp, 8
		0x8B, 0xC6,                               // mov eax, esi
		0x85, 0xF6,                               // test esi, esi
		0x75, ANY,                                // jne (to the compare)
	};
	constexpr size_t crash_seven_skip_branch_offset = 0x05;
	constexpr size_t crash_seven_return_offset = 0x07;
}

#ifdef LOGGING_ENABLED
static std::string get_stack_trace(const CONTEXT* ctx = nullptr)
{
	const auto process = GetCurrentProcess();
	const auto hThread = GetCurrentThread();

	CONTEXT context{};

	if (ctx) {
		context = *ctx;
	}
	else {
		RtlCaptureContext(&context);
	}

	STACKFRAME frame{};
	frame.AddrPC.Offset = context.Eip;
	frame.AddrPC.Mode = AddrModeFlat;
	frame.AddrStack.Offset = context.Esp;
	frame.AddrStack.Mode = AddrModeFlat;
	frame.AddrFrame.Offset = context.Ebp;
	frame.AddrFrame.Mode = AddrModeFlat;

	const auto handle = ImageNtHeader(GetModuleHandle(nullptr));
	const auto image_type = handle->FileHeader.Machine;

	SymInitialize(process, nullptr, TRUE);
	SymSetOptions(SYMOPT_LOAD_LINES);

	std::stringstream str;

	for (auto i = 0; i < 16; i++)
	{
		if (!StackWalk(image_type, process, hThread, &frame, &context, nullptr, SymFunctionTableAccess, SymGetModuleBase, nullptr))
			break;

		if (frame.AddrPC.Offset == 0)
			break;

		HMODULE module = nullptr;
#ifdef UNICODE // TODO: broken with UNICODE, "frame.AddrPC.Offset" isn't a wchar
		wchar_t buffer[MAX_PATH];
		if (GetModuleHandleEx(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(frame.AddrPC.Offset), &module))
#else
		char buffer[MAX_PATH];
		if (GetModuleHandleEx(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(frame.AddrPC.Offset), &module))
#endif
		{
			GetModuleFileName(module, buffer, MAX_PATH - 1);
		}

		DWORD displacement;
#ifdef UNICODE
		IMAGEHLP_LINEW line;
		if (module && SymGetLineFromAddrW(GetCurrentProcess(), frame.AddrPC.Offset, &displacement, &line))
#else
		IMAGEHLP_LINE line;
		if (module && SymGetLineFromAddr(GetCurrentProcess(), frame.AddrPC.Offset, &displacement, &line))
#endif
		{
			// Do we have symbols?
			str << std::format("{}: Line {}", line.FileName, line.LineNumber) << std::endl;
		}
		// Is the address in a module?
		else if (module) {
			str << std::format("{}+0x{:X} [0x{:X}]", buffer, frame.AddrPC.Offset - reinterpret_cast<DWORD>(module), frame.AddrPC.Offset) << std::endl;
		}
		// No symbols or module, just use address.
		else
		{
			str << std::format("0x{:X} [0x{:X}]", frame.AddrPC.Offset - reinterpret_cast<DWORD>(module), frame.AddrPC.Offset) << std::endl;
		}
	}

	SymCleanup(process);

	return str.str();
};

int crash_one_times{};
int crash_three_times{};
int crash_four_times{};
int crash_five_times{};
int crash_six_times{};
int crash_seven_times{};
#endif

#define HEX_TO_UPPER(value) "0x" << std::hex << std::uppercase << (DWORD)value << std::dec << std::nouppercase

bool __fastcall
#if defined(__clang__)
__attribute__((fastcall))
#endif
isReadableWritablePointer(PVOID p)
{
	MEMORY_BASIC_INFORMATION info;
	if (VirtualQuery(p, &info, sizeof(info)) == sizeof(info)) {
		if (info.State == MEM_COMMIT) {
			DWORD protect = info.Protect;
			if (!(protect & PAGE_GUARD) && !(protect & PAGE_NOACCESS)) {
				if (protect & PAGE_READONLY || protect & PAGE_READWRITE ||
					protect & PAGE_WRITECOPY || protect & PAGE_EXECUTE_READ ||
					protect & PAGE_EXECUTE_READWRITE || protect & PAGE_EXECUTE_WRITECOPY) {
					return true;
				}
			}
		}
	}
	return false;
}

__declspec(naked)
#if defined(__clang__)
__attribute__((naked))
#endif
void crash_one_fix_2017()
{
	__asm
	{
		mov eax, [edi+0x44]
		pushad
		mov ecx, eax
		call isReadableWritablePointer
		test al, al
		popad
		jz crash_one_2017_failure_return_label
		cmp dword ptr[eax], 0
	jmp crash_one_return
crash_one_2017_failure_return_label:
#ifdef LOGGING_ENABLED
		inc crash_one_times
#endif
		jmp crash_one_failure_return
	}
}

// Same checks as the 2017 build (vanilla and fixed), on the level fetched by the 2026 build
__declspec(naked)
#if defined(__clang__)
__attribute__((naked))
#endif
void crash_one_fix_2026()
{
	__asm
	{
		mov eax, [edi+0x44]
		pushad
		mov ecx, eax
		call isReadableWritablePointer
		test al, al
		popad
		jz crash_one_2026_failure_return_label
		cmp dword ptr[eax], 0
		je crash_one_2026_skip_label
		cmp dword ptr[edi+0xC0], 0
		je crash_one_2026_skip_label
		mov ecx, [ebp-0x24]
		lea eax, [ebp-0x3C]
	jmp crash_one_return
crash_one_2026_failure_return_label:
#ifdef LOGGING_ENABLED
		inc crash_one_times
#endif
crash_one_2026_skip_label:
		jmp crash_one_failure_return
	}
}

__declspec(naked)
#if defined(__clang__)
__attribute__((naked))
#endif
void crash_three_fix()
{
	__asm
	{
		mov eax, [eax+0x44]
		pushad
		mov ecx, eax
		call isReadableWritablePointer
		test al, al
		popad
		jz crash_three_failure_return_label
		mov ecx, [eax]
	jmp crash_three_return
crash_three_failure_return_label:
#ifdef LOGGING_ENABLED
		inc crash_three_times
#endif
		jmp crash_three_failure_return
	}
}

__declspec(naked)
#if defined(__clang__)
__attribute__((naked))
#endif
void crash_four_fix()
{
	__asm
	{
		add ecx, [edi+edx*4+0x208]
		pushad
		call isReadableWritablePointer
		test al, al
		popad
		jz crash_four_failure_return_label
		cmp[ecx+0x10], eax
	jmp crash_four_return
crash_four_failure_return_label:
#ifdef LOGGING_ENABLED
		inc crash_four_times
#endif
		jmp crash_four_return
	}
}

__declspec(naked)
#if defined(__clang__)
__attribute__((naked))
#endif
void crash_five_fix()
{
	__asm
	{
		mov eax, [edi]
		pushad
		mov ecx, eax
		call isReadableWritablePointer
		test al, al
		popad
		mov eax, [esi+0x0C]
		jz crash_five_failure_return_label
		push [edi]
	jmp crash_five_return
crash_five_failure_return_label:
#ifdef LOGGING_ENABLED
		inc crash_five_times
#endif
		jmp crash_five_failure_return
	}
}

__declspec(naked)
#if defined(__clang__)
__attribute__((naked))
#endif
void crash_six_fix()
{
	__asm
	{
		mov eax, [esp+4]
		test eax, eax
		jz crash_six_failure_return_label
		push ebp
		mov ebp, esp
		push -01
		jmp crash_six_return
crash_six_failure_return_label:
#ifdef LOGGING_ENABLED
		inc crash_six_times
#endif
		retn 0x14
	}
}

__declspec(naked)
#if defined(__clang__)
__attribute__((naked))
#endif
void crash_seven_fix()
{
	__asm
	{
		mov eax, [ecx+edi*4]
		test eax, eax
		je crash_seven_failure_return_label_no_log
		pushad
		mov ecx, eax
		call isReadableWritablePointer
		test al, al
		popad
		jz crash_seven_failure_return_label
		jmp crash_seven_return
crash_seven_failure_return_label:
#ifdef LOGGING_ENABLED
		inc crash_seven_times
#endif
crash_seven_failure_return_label_no_log:
		jmp crash_seven_failure_return
	}
}

#ifdef LOGGING_ENABLED
void log_crash(std::string crash_type)
{
	static std::ofstream log("CrashFix.log", std::ios::app);

	auto now = std::chrono::system_clock::now();
	auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
	auto timer = std::chrono::system_clock::to_time_t(now);
	auto local_time = *std::localtime(&timer);

	log << "[" << std::put_time(&local_time, "%m/%d/%Y %I:%M:%S") << ":" << std::setfill('0') << std::setw(3) << ms.count() << " " << std::put_time(&local_time, "%p") << "] Caught " << crash_type << " crash." << std::endl;
}
#endif

void error_logger_function(const wchar_t* a1, ...)
{
#ifdef LOGGING_ENABLED
	wchar_t Buffer[4096];
	va_list ArgList;

	va_start(ArgList, a1);
	vswprintf(Buffer, 4096, a1, ArgList);
	va_end(ArgList);

	std::wstring wstr(Buffer);
	std::wstring_convert<std::codecvt_utf8<wchar_t>, wchar_t> converter;
	std::string str = converter.to_bytes(wstr);

	std::ostringstream o;
	o << "[ERROR_LOGGER]: message " << str << std::endl <<" Stack Trace: " << std::endl << get_stack_trace();
	log_crash(o.str());
#endif
}

namespace
{
	// Returns the match only if the pattern was found exactly once in the game's code
	std::byte* FindUniquePattern(std::span<const BytePattern> pattern)
	{
		const std::vector<std::byte*> matches = System::ScanModuleForPattern(pattern);
		return matches.size() == 1 ? matches[0] : nullptr;
	}

	// Returns the destination of a relative "jmp", "call" or conditional jump
	DWORD GetBranchTarget(const std::byte* instruction)
	{
		const auto* code = reinterpret_cast<const uint8_t*>(instruction);
		const DWORD address = reinterpret_cast<DWORD>(instruction);
		int32_t offset_32;
		if (code[0] == 0xE8 || code[0] == 0xE9)
		{
			std::memcpy(&offset_32, code + 1, sizeof(offset_32));
			return address + 5 + offset_32;
		}
		if (code[0] == 0x0F && (code[1] & 0xF0) == 0x80)
		{
			std::memcpy(&offset_32, code + 2, sizeof(offset_32));
			return address + 6 + offset_32;
		}
		if (code[0] == 0xEB || (code[0] & 0xF0) == 0x70)
		{
			return address + 2 + static_cast<int8_t>(code[1]);
		}
		return 0;
	}

	// Replaces "size" bytes of code with a jump to "destination" (the rest is filled with nops, which are never executed)
	bool WriteJump(std::byte* location, const void* destination, size_t size)
	{
		std::array<uint8_t, 16> code;
		if (location == nullptr || size < 5 || size > code.size())
			return false;
		code.fill(0x90);
		code[0] = 0xE9;
		const DWORD relative_address = reinterpret_cast<DWORD>(destination) - (reinterpret_cast<DWORD>(location) + 5);
		std::memcpy(&code[1], &relative_address, sizeof(relative_address));
		return System::PatchMemory(location, code.data(), size);
	}

	void LogCrashFixMessage(bool warning, const char* message)
	{
		if (crash_fix_log_function)
			crash_fix_log_function(warning, message);
	}
}

// Call this once the game is running, after the last load of the DLL. Once the fix has applied, there's nothing else to be done and it can't be de-applied.
void ApplyCrashFix(CrashFixLogFunction log_function)
{
	crash_fix_log_function = log_function;

	fix_thread = CreateThread(nullptr, 0, [](PVOID) -> DWORD {
		std::string failed_patches;
		const auto try_patch = [&failed_patches](bool success, const char* name)
		{
			if (!success)
			{
				failed_patches += failed_patches.empty() ? "" : ", ";
				failed_patches += name;
			}
		};

		// Each patch sets the return addresses of its stub before writing the jump to it, as the game is running
		{
			std::byte* crash_one_location = nullptr;
			const void* crash_one_stub = nullptr;
			if (std::byte* match_2026 = FindUniquePattern(crash_one_pattern_2026))
			{
				crash_one_location = match_2026 + crash_one_hook_offset_2026;
				crash_one_failure_return = GetBranchTarget(match_2026 + crash_one_skip_branch_offset_2026);
				crash_one_stub = reinterpret_cast<const void*>(&crash_one_fix_2026);
			}
			else if (std::byte* match_2017 = FindUniquePattern(crash_one_pattern_2017))
			{
				crash_one_location = match_2017 + crash_one_hook_offset_2017;
				crash_one_failure_return = GetBranchTarget(match_2017 + crash_one_skip_branch_offset_2017);
				crash_one_stub = reinterpret_cast<const void*>(&crash_one_fix_2017);
			}
			if (crash_one_location)
				crash_one_return = reinterpret_cast<DWORD>(crash_one_location + 6);
			try_patch(WriteJump(crash_one_location, crash_one_stub, 6), "FMOD");
		}

		{
			std::byte* crash_three_location = nullptr;
			if (std::byte* match = FindUniquePattern(crash_three_pattern))
			{
				crash_three_location = match + crash_three_hook_offset;
				crash_three_return = reinterpret_cast<DWORD>(crash_three_location + 5);
				crash_three_failure_return = GetBranchTarget(match + crash_three_skip_branch_offset);
			}
			try_patch(WriteJump(crash_three_location, reinterpret_cast<const void*>(&crash_three_fix), 5), "ALT+TAB");
		}

		{
			std::byte* crash_four_location = nullptr;
			if (std::byte* match = FindUniquePattern(crash_four_pattern))
			{
				crash_four_location = match + crash_four_hook_offset;
				crash_four_return = reinterpret_cast<DWORD>(crash_four_location + 10);
			}
			try_patch(WriteJump(crash_four_location, reinterpret_cast<const void*>(&crash_four_fix), 10), "Memory release");
		}

		{
			std::byte* crash_five_location = FindUniquePattern(crash_five_pattern);
			if (crash_five_location)
			{
				crash_five_return = reinterpret_cast<DWORD>(crash_five_location + 5);
				crash_five_failure_return = reinterpret_cast<DWORD>(crash_five_location + crash_five_skip_offset);
			}
			try_patch(WriteJump(crash_five_location, reinterpret_cast<const void*>(&crash_five_fix), 5), "D3D11DeviceContext_End");
		}

		{
			bool success = false;
			if (std::byte* match = FindUniquePattern(reverb_pattern))
			{
				constexpr uint8_t reverb_bytes[] = { 0x90, 0xE9 }; // "jne rel32" to "nop" + "jmp rel32", the offset stays valid as both end at the same address
				success = System::PatchMemory(match + reverb_patch_offset, reverb_bytes, sizeof(reverb_bytes));
			}
			try_patch(success, "Reverb");
		}

		try_patch(WriteJump(FindUniquePattern(app_error_pattern), reinterpret_cast<const void*>(&error_logger_function), 5), "App error");

		{
			std::byte* crash_six_location = FindUniquePattern(crash_six_pattern_2026);
			if (!crash_six_location)
				crash_six_location = FindUniquePattern(crash_six_pattern_2017);
			if (crash_six_location)
				crash_six_return = reinterpret_cast<DWORD>(crash_six_location + 5);
			try_patch(WriteJump(crash_six_location, reinterpret_cast<const void*>(&crash_six_fix), 5), "BinkCopyToBuffer");
		}

		{
			std::byte* crash_seven_location = FindUniquePattern(crash_seven_pattern);
			if (crash_seven_location)
			{
				crash_seven_return = reinterpret_cast<DWORD>(crash_seven_location + crash_seven_return_offset);
				crash_seven_failure_return = GetBranchTarget(crash_seven_location + crash_seven_skip_branch_offset);
			}
			try_patch(WriteJump(crash_seven_location, reinterpret_cast<const void*>(&crash_seven_fix), 5), "FMOD::EventGroupI::getEventByIndex");
		}

		if (failed_patches.empty())
		{
			LogCrashFixMessage(false, "BioShock 2 Remastered Crash Fix: all patches applied");
		}
		else
		{
			const std::string message = "BioShock 2 Remastered Crash Fix: the game code didn't match (unknown game version?), these crashes are not fixed: " + failed_patches;
			LogCrashFixMessage(true, message.c_str());
		}

#ifdef LOGGING_ENABLED
		while (TRUE)
		{
			static int last_crash_one_times{}, last_crash_three_times{}, last_crash_four_times{}, last_crash_five_times{},
				last_crash_six_times, last_crash_seven_times{};

			if (last_crash_one_times != crash_one_times)
			{
				log_crash("FMOD");
				last_crash_one_times = crash_one_times;
			}

			if (last_crash_three_times != crash_three_times)
			{
				log_crash("ALT+TAB");
				last_crash_three_times = crash_three_times;
			}

			if (last_crash_four_times != crash_four_times)
			{
				log_crash("Memory release");
				last_crash_four_times = crash_four_times;
			}

			if (last_crash_five_times != crash_five_times)
			{
				log_crash("D3D11DeviceContext_End");
				last_crash_five_times = crash_five_times;
			}

			if (last_crash_six_times != crash_six_times)
			{
				log_crash("BinkCopyToBuffer");
				last_crash_six_times = crash_six_times;
			}

			if (last_crash_seven_times != crash_seven_times)
			{
				log_crash("FMOD::EventGroupI::getEventByIndex crash");
				last_crash_seven_times = crash_seven_times;
			}

			Sleep(100);
		}
#endif

		fix_thread_done = true;

		ExitThread(0);
		}, nullptr, 0, nullptr);
}

// This does not de-apply the fix, it simply makes sure the thread has stopped. Call on "DLL_PROCESS_DETACH"
void CloseCrashFix()
{
	if (fix_thread != NULL)
	{
		while (!fix_thread_done) { }
		fix_thread = NULL;
	}
}
