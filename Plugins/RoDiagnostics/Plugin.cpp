// RoDiagnostics: find out why the client dies.
//
// Three independent aids, each toggleable in plugins\RoDiagnostics.ini (section [RoDiagnostics]):
//   CrashDump            A vectored exception handler runs the instant a fatal exception is raised (before the exe's
//                        own top-level filter), and writes the exception code, the faulting module+offset, the CPU
//                        registers, a stack back-trace (each frame as module+offset) and the last resources the game
//                        asked for. That pins down a crash that otherwise just closes the window.
//   FatalErrors          The client's own fatal paths (bad GRF, Direct3D init failure, audio, ...) go through
//                        ShowErrorDialog. Both standalone overloads are replaced to log the message before showing it,
//                        so the reason survives even if the dialog is missed.
//   LogMissingResources  PakRegistry::Read is the one point every resource read passes through. The replacement keeps
//                        a ring buffer of recent names (for the crash dump) and logs the ones that resolve to nothing.
//                        DataFolderFirst optionally flips its lookup order (loose data folder before the GRF).
//
// Map faulting module+offset against build\exe\Ragexe.map to name the function. The exe is fixed-base, so its offsets
// line up with the map addresses.
#include "RoPlugin.h"

#include "Archive/PakRegistry.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <windows.h>

// Exported exe functions reused / replaced (not in a public header with these exact signatures).
int ShowErrorDialog(const std::string& text, const UINT& type);
int ShowErrorDialog(const char* text, UINT type);

extern "C" WORD NTAPI RtlCaptureStackBackTrace(DWORD framesToSkip, DWORD framesToCapture, PVOID* backTrace, PDWORD backTraceHash);

namespace {
  const RoHostApi* g_host;

  bool g_crashDump = true;
  bool g_fatalErrors = true;
  bool g_logMissing = true;
  bool g_dataFolderFirst = false;

  CRITICAL_SECTION g_lock;
  char g_logPath[MAX_PATH];

  // Ring buffer of the most recent resource names, for the crash dump.
  constexpr int kRecentCount = 48;
  char g_recent[kRecentCount][160];
  int g_recentNext = 0;
  long g_crashesLogged = 0;

  // <this dll path> with its extension swapped for `ext` (".log" / ".ini").
  bool SelfPath(const char* ext, char* out) {
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&SelfPath), &self);
    const DWORD length = GetModuleFileNameA(self, out, MAX_PATH);
    char* dot = std::strrchr(out, '.');
    if (length == 0 || length >= MAX_PATH || !dot) {
      out[0] = '\0';
      return false;
    }
    strcpy_s(dot, out + MAX_PATH - dot, ext);
    return true;
  }

  void WriteLine(const char* text) {
    HANDLE file = CreateFileA(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      return;
    }
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
    CloseHandle(file);
  }

  void Log(const char* format, ...) {
    char line[1024];
    SYSTEMTIME now;
    GetLocalTime(&now);
    const int head = std::snprintf(line, sizeof(line), "[%04u-%02u-%02u %02u:%02u:%02u] ", now.wYear, now.wMonth,
                                   now.wDay, now.wHour, now.wMinute, now.wSecond);
    va_list args;
    va_start(args, format);
    int body = std::vsnprintf(line + head, sizeof(line) - head - 2, format, args);
    va_end(args);
    if (body < 0) {
      body = 0;
    }
    int end = head + body;
    if (end > static_cast<int>(sizeof(line)) - 2) {
      end = static_cast<int>(sizeof(line)) - 2;
    }
    line[end] = '\n';
    line[end + 1] = '\0';
    EnterCriticalSection(&g_lock);
    WriteLine(line);
    LeaveCriticalSection(&g_lock);
  }

  // "module.dll+0x1234" (or "0xADDRESS" when no owning module) into `out`.
  void DescribeAddress(void* address, char* out, size_t size) {
    HMODULE module = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(address), &module) && module) {
      char path[MAX_PATH];
      if (GetModuleFileNameA(module, path, MAX_PATH)) {
        const char* name = std::strrchr(path, '\\');
        name = name ? name + 1 : path;
        const uintptr_t offset = reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module);
        std::snprintf(out, size, "%s+0x%IX", name, offset);
        return;
      }
    }
    std::snprintf(out, size, "0x%p", address);
  }

  void RecordResource(const char* name) {
    EnterCriticalSection(&g_lock);
    strncpy_s(g_recent[g_recentNext], sizeof(g_recent[0]), name ? name : "(null)", _TRUNCATE);
    g_recentNext = (g_recentNext + 1) % kRecentCount;
    LeaveCriticalSection(&g_lock);
  }

  const char* ExceptionName(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "ACCESS_VIOLATION";
    case EXCEPTION_STACK_OVERFLOW: return "STACK_OVERFLOW";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "ILLEGAL_INSTRUCTION";
    case EXCEPTION_PRIV_INSTRUCTION: return "PRIV_INSTRUCTION";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "INT_DIVIDE_BY_ZERO";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "FLT_DIVIDE_BY_ZERO";
    case EXCEPTION_IN_PAGE_ERROR: return "IN_PAGE_ERROR";
    default: return nullptr;
    }
  }

  void DumpCrash(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* record = info->ExceptionRecord;
    const char* name = ExceptionName(record->ExceptionCode);
    if (!name) {
      return;  // Not a fatal fault; leave first-chance C++/SEH exceptions alone.
    }
    if (InterlockedIncrement(&g_crashesLogged) > 20) {
      return;  // Guard against a storm of handled faults.
    }

    char where[MAX_PATH + 32];
    DescribeAddress(record->ExceptionAddress, where, sizeof(where));
    Log("---- CRASH: %s (0x%08lX) at %s ----", name, record->ExceptionCode, where);

    if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2) {
      const char* verb = record->ExceptionInformation[0] == 1 ? "writing" : "reading";
      Log("  %s address 0x%IX", verb, record->ExceptionInformation[1]);
    }

    const CONTEXT* context = info->ContextRecord;
#if defined(_M_IX86)
    Log("  EAX=%08lX EBX=%08lX ECX=%08lX EDX=%08lX", context->Eax, context->Ebx, context->Ecx, context->Edx);
    Log("  ESI=%08lX EDI=%08lX EBP=%08lX ESP=%08lX EIP=%08lX", context->Esi, context->Edi, context->Ebp, context->Esp,
        context->Eip);
#endif

    void* frames[32];
    const WORD count = RtlCaptureStackBackTrace(0, 32, frames, nullptr);
    Log("  stack (%u frames):", count);
    for (WORD i = 0; i < count; ++i) {
      char frame[MAX_PATH + 32];
      DescribeAddress(frames[i], frame, sizeof(frame));
      Log("    #%02u %s", i, frame);
    }

    Log("  recent resources:");
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < kRecentCount; ++i) {
      const char* entry = g_recent[(g_recentNext + i) % kRecentCount];
      if (entry[0]) {
        WriteLine("      ");
        WriteLine(entry);
        WriteLine("\n");
      }
    }
    LeaveCriticalSection(&g_lock);
    Log("---- end crash ----");
  }

  LONG NTAPI VectoredHandler(EXCEPTION_POINTERS* info) {
    DumpCrash(info);
    return EXCEPTION_CONTINUE_SEARCH;  // Never swallow: let the exe's own handler run as usual.
  }

  // Replacements for the two standalone ShowErrorDialog overloads: log, then show the box.
  bool IgnoreResourceDialog(const char* text) {
    const HMODULE module = GetModuleHandleA("IgnoreErrors.dll");
    if (!module) return false;
    using Filter = bool (__cdecl*)(const char*);
    const auto filter = reinterpret_cast<Filter>(GetProcAddress(module, "IgnoreErrors_ResourceDialog"));
    return filter && filter(text);
  }

  int ShowErrorDialogStringLogged(const std::string& text, const UINT& type) {
    Log("FATAL ERROR DIALOG: %s", text.c_str());
    if (IgnoreResourceDialog(text.c_str())) return 0;
    return MessageBoxA(nullptr, text.c_str(), "Error", type);
  }

  int ShowErrorDialogCharLogged(const char* text, UINT type) {
    Log("FATAL ERROR DIALOG: %s", text ? text : "(null)");
    if (IgnoreResourceDialog(text)) return 0;
    return MessageBoxA(nullptr, text, "Error", type);
  }

  // Replacement for PakRegistry::Read: record the name, read it (optionally data-folder-first), log a miss.
  struct PakRegistryDiag : PakRegistry {
    void* Read(const char* filename, std::uint32_t* size, int option) {
      RecordResource(filename);

      void* result;
      if (g_dataFolderFirst) {
        result = this->ReadLooseResource(filename, size);
        if (!result) {
          result = this->ReadArchive(filename, size);
        }
      } else {
        result = this->ReadArchive(filename, size);
        if (!result) {
          result = this->ReadLooseResource(filename, size);
        }
      }

      if (!result && g_logMissing) {
        Log("MISSING RESOURCE: %s", filename ? filename : "(null)");
      }
      return result;
    }
  };

  template <class Function>
  void* FunctionAddress(Function* function) {
    return reinterpret_cast<void*>(function);
  }

  // A toggle: when no ini exists yet, use the built-in default; once the ini exists, an absent key means off.
  bool Flag(const char* iniPath, bool iniExists, const char* key, bool defaultNoIni) {
    if (!iniExists) {
      return defaultNoIni;
    }
    return GetPrivateProfileIntA("RoDiagnostics", key, 0, iniPath) != 0;
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  InitializeCriticalSection(&g_lock);
  SelfPath(".log", g_logPath);

  char iniPath[MAX_PATH];
  const bool iniExists = SelfPath(".ini", iniPath) && GetFileAttributesA(iniPath) != INVALID_FILE_ATTRIBUTES;
  g_crashDump = Flag(iniPath, iniExists, "CrashDump", true);
  g_fatalErrors = Flag(iniPath, iniExists, "FatalErrors", true);
  g_logMissing = Flag(iniPath, iniExists, "LogMissingResources", true);
  g_dataFolderFirst = Flag(iniPath, iniExists, "DataFolderFirst", false);

  Log("RoDiagnostics %s starting (crash=%d fatal=%d missing=%d dataFirst=%d)", "1.0.1", g_crashDump, g_fatalErrors,
      g_logMissing, g_dataFolderFirst);

  constexpr const char* name = "RoDiagnostics";
  bool ok = true;
  if (g_crashDump) {
    AddVectoredExceptionHandler(1, VectoredHandler);
  }
  if (g_fatalErrors) {
    host->Replace(FunctionAddress(static_cast<int (*)(const std::string&, const UINT&)>(&ShowErrorDialog)),
                  FunctionAddress(&ShowErrorDialogStringLogged), name);
    host->Replace(FunctionAddress(static_cast<int (*)(const char*, UINT)>(&ShowErrorDialog)),
                  FunctionAddress(&ShowErrorDialogCharLogged), name);
  }
  if (g_logMissing || g_dataFolderFirst) {
    ok = host->Replace(ro::Address(&PakRegistry::Read), ro::Address(&PakRegistryDiag::Read), name);
    if (!ok) {
      host->Log("RoDiagnostics: PakRegistry::Read already replaced (e.g. by DataFolderFirst); resource logging is off");
      ok = true;  // Crash and fatal-error logging still work.
    }
  }
  return ok;
}
