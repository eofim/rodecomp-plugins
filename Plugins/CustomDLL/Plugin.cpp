// Add custom DLLs (WARP: CustomDLL).
//
// WARP's patch adds entries to the exe's import table so Windows loads extra DLLs at process start (their DllMain
// runs: anticheat, custom rendering, server-specific modules). A plugin reaches the same effect more simply and
// without touching the import table: at startup it LoadLibrary's each configured DLL (running its DllMain) and
// optionally calls named exports. No exe function is replaced.
//
// Config: plugins\CustomDLL.ini, section [CustomDLL], one line per DLL:
//     <dll filename> = <comma-separated exported functions to call>   (the function list is optional)
// e.g.
//     [CustomDLL]
//     myanticheat.dll =
//     customfeature.dll = Initialize, Start
// Each listed function is called as `void function(void)`. Paths are relative to the client folder. When a DLL fails
// to load or an export is missing, the reason is both logged and shown in a message box (set HideErrors = 1 to
// silence the popup).
#include "RoPlugin.h"

#include <cstring>
#include <vector>
#include <windows.h>

namespace {
  const RoHostApi* g_host;
  bool g_showErrors = true;
  bool g_abortOnFailure = true;

  using VoidFunction = void(__cdecl*)();

  // plugins\CustomDLL.ini, next to this DLL.
  const char* ConfigPath() {
    static char path[MAX_PATH];
    if (!path[0]) {
      HMODULE self = nullptr;
      GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCSTR>(&ConfigPath), &self);
      const DWORD length = GetModuleFileNameA(self, path, MAX_PATH);
      char* dot = std::strrchr(path, '.');
      if (length == 0 || length >= MAX_PATH || !dot) {
        path[0] = '\0';
        return nullptr;
      }
      strcpy_s(dot, path + MAX_PATH - dot, ".ini");
    }
    return path;
  }

  // Log the problem and, unless suppressed, show it so a broken DLL is never silent. When aborting is enabled (the
  // default), the game is stopped before it opens once the message box is dismissed.
  void Report(const char* detail) {
    g_host->Log("CustomDLL: %s", detail);
    if (g_showErrors) {
      const char* suffix = g_abortOnFailure ? "\n\nThe game will not start." : "";
      char text[640];
      _snprintf_s(text, sizeof(text), _TRUNCATE, "%s%s", detail, suffix);
      MessageBoxA(nullptr, text, "CustomDLL", MB_OK | MB_ICONERROR | MB_TOPMOST);
    }
    if (g_abortOnFailure) {
      g_host->Log("CustomDLL: aborting startup");
      ExitProcess(1);
    }
  }

  // Human-readable text for a GetLastError() code, written into `out`.
  void SystemError(DWORD code, char* out, size_t size) {
    const DWORD length = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code,
                                        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), out, static_cast<DWORD>(size), nullptr);
    if (length == 0) {
      _snprintf_s(out, size, _TRUNCATE, "error %lu", code);
      return;
    }
    // Trim the trailing CR/LF FormatMessage appends.
    char* end = out + std::strlen(out);
    while (end > out && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ' || end[-1] == '.')) {
      *--end = '\0';
    }
  }

  // Trim leading and trailing blanks in place, returning the start.
  char* Trim(char* text) {
    while (*text == ' ' || *text == '\t') {
      ++text;
    }
    char* end = text + std::strlen(text);
    while (end > text && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) {
      *--end = '\0';
    }
    return text;
  }

  // Call each comma-separated export named in `functions` on an already-loaded module.
  void CallExports(HMODULE module, const char* dll, char* functions) {
    char* cursor = functions;
    while (cursor && *cursor) {
      char* comma = std::strchr(cursor, ',');
      if (comma) {
        *comma = '\0';
      }
      char* name = Trim(cursor);
      if (*name) {
        if (FARPROC proc = GetProcAddress(module, name)) {
          reinterpret_cast<VoidFunction>(proc)();
          g_host->Log("CustomDLL: called %s!%s", dll, name);
        } else {
          char detail[320];
          _snprintf_s(detail, sizeof(detail), _TRUNCATE, "%s has no exported function '%s'.", dll, name);
          Report(detail);
        }
      }
      cursor = comma ? comma + 1 : nullptr;
    }
  }

  void LoadConfiguredDlls() {
    const char* path = ConfigPath();
    if (!path) {
      return;
    }

    g_showErrors = GetPrivateProfileIntA("CustomDLL", "HideErrors", 0, path) == 0;
    g_abortOnFailure = GetPrivateProfileIntA("CustomDLL", "ContinueOnError", 0, path) == 0;

    std::vector<char> buffer(16384);
    const DWORD read = GetPrivateProfileSectionA("CustomDLL", buffer.data(), static_cast<DWORD>(buffer.size()), path);
    if (read == 0) {
      g_host->Log("CustomDLL: no DLLs configured in %s", path);
      return;
    }

    for (char* entry = buffer.data(), *next = nullptr; *entry; entry = next) {
      // Parsing and Trim mutate the entry; retain the next MULTI_SZ boundary first.
      next = entry + std::strlen(entry) + 1;
      char* equals = std::strchr(entry, '=');
      char* functions = nullptr;
      if (equals) {
        *equals = '\0';
        functions = equals + 1;
      }
      char* dll = Trim(entry);
      if (!*dll || _stricmp(dll, "HideErrors") == 0 || _stricmp(dll, "ContinueOnError") == 0) {
        continue;  // Blank line or an option key, not a DLL.
      }

      const HMODULE module = LoadLibraryA(dll);
      if (!module) {
        const DWORD code = GetLastError();
        char reason[256];
        SystemError(code, reason, sizeof(reason));
        char detail[320 + MAX_PATH];
        _snprintf_s(detail, sizeof(detail), _TRUNCATE, "Failed to load '%s' (error %lu): %s", dll, code, reason);
        Report(detail);
        continue;
      }
      g_host->Log("CustomDLL: loaded %s", dll);
      CallExports(module, dll, functions);
    }
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  LoadConfiguredDlls();
  return true;
}
