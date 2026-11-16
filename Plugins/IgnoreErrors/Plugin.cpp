#include "RoPlugin.h"
#include "UI/Chat/UINewChatWnd.h"
#include "UI/Window/UIEnums.h"

#include <windows.h>
#include <intrin.h>
#include <cstring>
#include <cstdio>

namespace {
  const RoHostApi* g_host;
  bool g_flags[5];
  bool g_ready;
  const char* const kKeys[] = {"IgnoreRsrcErr", "IgnorePalErr", "IgnoreLuaErr", "IgnoreQuestErr", "IgnoreEntryQueueErr"};
  using MessageBoxFn = int (WINAPI*)(HWND, LPCSTR, LPCSTR, UINT);
  MessageBoxFn g_original;
  struct Range { DWORD begin, end; bool lua; };
  Range g_ranges[16];
  unsigned g_rangeCount;
  BYTE* g_base;
  CRITICAL_SECTION g_queueLock;
  constexpr unsigned kCapacity = 64;
  struct Notice { char text[768]; int kind; };
  Notice g_queue[kCapacity];
  Notice g_recent[kCapacity];
  ULONGLONG g_recentTime[kCapacity];
  unsigned g_head, g_count, g_recentNext, g_dropped;
  LONG g_delivering;
  UINT_PTR g_timer;

  void Enqueue(int kind, const char* text) {
    Notice notice = {};
    notice.kind = kind;
    strncpy_s(notice.text, text ? text : "(null)", _TRUNCATE);
    for (char* p = notice.text; *p; ++p) {
      if (*p == '\r' || *p == '\n' || *p == '\t') *p = ' ';
    }
    const ULONGLONG now = GetTickCount64();
    EnterCriticalSection(&g_queueLock);
    for (unsigned i = 0; i < kCapacity; ++i) {
      if (g_recentTime[i] && now - g_recentTime[i] < 5000 && g_recent[i].kind == kind &&
          std::strcmp(g_recent[i].text, notice.text) == 0) {
        LeaveCriticalSection(&g_queueLock);
        return;
      }
    }
    if (g_count == kCapacity) {
      ++g_dropped;
    } else {
      g_queue[(g_head + g_count++) % kCapacity] = notice;
      g_recent[g_recentNext] = notice;
      g_recentTime[g_recentNext] = now;
      g_recentNext = (g_recentNext + 1) % kCapacity;
    }
    LeaveCriticalSection(&g_queueLock);
  }

  void CALLBACK DeliverChat(HWND, UINT, UINT_PTR, DWORD) {
    // This timer runs on the entry/UI thread, after the exe CRT has initialized.
    // Startup errors wait here until the in-game chat has been created.
    if (InterlockedCompareExchange(&g_delivering, 1, 0) != 0) return;
    UINewChatWnd* chat = ChatWindow();
    if (chat && !chat->m_tabs.empty()) {
      const char* const labels[] = {"Resource", "Palette", "Lua", "Quest", "Entry Queue"};
      for (int i = 0; i < 4; ++i) {
        Notice notice = {};
        EnterCriticalSection(&g_queueLock);
        const bool available = g_count != 0;
        if (available) {
          notice = g_queue[g_head];
          g_head = (g_head + 1) % kCapacity;
          --g_count;
        }
        const unsigned dropped = !available ? g_dropped : 0;
        if (!available) g_dropped = 0;
        LeaveCriticalSection(&g_queueLock);
        char line[864];
        if (available) {
          std::snprintf(line, sizeof(line), "[IgnoreErrors/%s] %s", labels[notice.kind], notice.text);
        } else if (dropped) {
          std::snprintf(line, sizeof(line), "[IgnoreErrors] %u additional errors omitted (queue full).", dropped);
        } else {
          break;
        }
        chat->SendMsg(nullptr, UM_ADDCHAT, reinterpret_cast<std::intptr_t>(line), 0x80BFFF, 25, 0);
      }
    }
    InterlockedExchange(&g_delivering, 0);
  }

  bool Starts(const char* text, const char* prefix) {
    return text && std::strncmp(text, prefix, std::strlen(prefix)) == 0;
  }

  bool Suppress(int kind, const char* text) {
    if (!g_flags[kind]) return false;
    Enqueue(kind, text);
    return true;
  }

  // Palette errors stay independent of the common resource error switch.
  bool ResourceError(const char* text) {
    return Suppress(Starts(text, "CPaletteRes :: Cannot find File : ") ? 1 : 0, text);
  }

  int WINAPI Filter(HWND window, LPCSTR text, LPCSTR caption, UINT type) {
    const auto caller = reinterpret_cast<BYTE*>(_ReturnAddress());
    const auto rva = reinterpret_cast<uintptr_t>(caller) - reinterpret_cast<uintptr_t>(g_base);
    bool resource = false, lua = false;
    for (unsigned i = 0; i < g_rangeCount; ++i) {
      if (rva >= g_ranges[i].begin && rva < g_ranges[i].end) {
        if (g_ranges[i].lua) lua = true;
        else resource = true;
      }
    }
    if (Starts(text, "CPaletteRes :: Cannot find File : ")) {
      if (Suppress(1, text)) return 0;
    } else if (Starts(text, "Not found Quest Info = ")) {
      if (Suppress(3, text)) return 0;
    } else if (text && caption && std::strcmp(text, "Data\\Table\\EntryQueue.bex") == 0 &&
               std::strcmp(caption, "Load Failed") == 0) {
      if (Suppress(4, text)) return 0;
    } else if (lua || (caption && _stricmp(caption, "Lua error") == 0)) {
      if (Suppress(2, text)) return 0;
    } else if ((resource || Starts(text, "ResourceError : Can't find file ") ||
                (text && std::strstr(text, "Cannot find File : "))) && ResourceError(text)) {
      return 0;
    }
    return g_original(window, text, caption, type);
  }

  bool Install() {
    g_base = reinterpret_cast<BYTE*>(GetModuleHandleA(nullptr));
    const auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(g_base);
    const auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(g_base + dos->e_lfanew);
    const auto& exports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!exports.VirtualAddress) return false;
    const auto table = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(g_base + exports.VirtualAddress);
    const auto names = reinterpret_cast<DWORD*>(g_base + table->AddressOfNames);
    const auto ordinals = reinterpret_cast<WORD*>(g_base + table->AddressOfNameOrdinals);
    const auto functions = reinterpret_cast<DWORD*>(g_base + table->AddressOfFunctions);
    // Derive bounds from this rebuilt executable's exports, never from WARP's original VAs.
    for (DWORD i = 0; i < table->NumberOfNames; ++i) {
      const char* name = reinterpret_cast<const char*>(g_base + names[i]);
      const bool resource = Starts(name, "?ShowErrorDialog@@");
      const bool lua = Starts(name, "?Error@LuaScript@@") || Starts(name, "?Execute@CLuaInstance@@") ||
                       Starts(name, "?LoadFile@CLuaInstance@@");
      if (!resource && !lua) continue;
      if (g_rangeCount == sizeof(g_ranges) / sizeof(g_ranges[0])) return false;
      DWORD begin = functions[ordinals[i]], end = nt->OptionalHeader.SizeOfImage;
      for (DWORD j = 0; j < table->NumberOfFunctions; ++j) {
        if (functions[j] > begin && functions[j] < end) end = functions[j];
      }
      g_ranges[g_rangeCount++] = {begin, end, lua};
    }
    if (!g_rangeCount) return false;
    const auto& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!imports.VirtualAddress) return false;
    auto descriptor = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(g_base + imports.VirtualAddress);
    for (; descriptor->Name; ++descriptor) {
      if (_stricmp(reinterpret_cast<const char*>(g_base + descriptor->Name), "user32.dll") != 0) continue;
      if (!descriptor->OriginalFirstThunk) return false;
      auto name = reinterpret_cast<IMAGE_THUNK_DATA*>(g_base + descriptor->OriginalFirstThunk);
      auto slot = reinterpret_cast<IMAGE_THUNK_DATA*>(g_base + descriptor->FirstThunk);
      for (; name->u1.AddressOfData; ++name, ++slot) {
        if (IMAGE_SNAP_BY_ORDINAL(name->u1.Ordinal)) continue;
        auto imported = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(g_base + name->u1.AddressOfData);
        if (std::strcmp(reinterpret_cast<const char*>(imported->Name), "MessageBoxA") != 0) continue;
        DWORD oldProtect;
        if (!VirtualProtect(&slot->u1.Function, sizeof(slot->u1.Function), PAGE_READWRITE, &oldProtect)) return false;
        g_original = reinterpret_cast<MessageBoxFn>(slot->u1.Function);
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&slot->u1.Function), reinterpret_cast<LONG>(&Filter));
        DWORD ignored;
        if (!VirtualProtect(&slot->u1.Function, sizeof(slot->u1.Function), oldProtect, &ignored))
          g_host->Log("IgnoreErrors: could not restore IAT page protection (%lu)", GetLastError());
        return true;
      }
    }
    return false;
  }
}

// Optional cooperation with RoDiagnostics, whose dialog replacements run in a separate DLL.
RO_PLUGIN_EXPORT bool IgnoreErrors_ResourceDialog(const char* text) {
  return g_ready && ResourceError(text);
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  char path[MAX_PATH];
  HMODULE self = nullptr;
  if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCSTR>(&RoPlugin_Init), &self)) return false;
  DWORD length = GetModuleFileNameA(self, path, MAX_PATH);
  if (!length || length >= MAX_PATH) return false;
  char* dot = std::strrchr(path, '.');
  if (!dot) return false;
  strcpy_s(dot, path + MAX_PATH - dot, ".ini");
  bool enabled = false;
  for (int i = 0; i < 5; ++i) {
    g_flags[i] = GetPrivateProfileIntA("IgnoreErrors", kKeys[i], 0, path) != 0;
    enabled |= g_flags[i];
    host->Log("IgnoreErrors: %s=%d", kKeys[i], g_flags[i]);
  }
  if (!enabled) return true;
  InitializeCriticalSection(&g_queueLock);
  g_timer = SetTimer(nullptr, 0, 250, DeliverChat);
  if (!g_timer) {
    host->Log("IgnoreErrors: could not create the UI-thread chat delivery timer (%lu)", GetLastError());
    return false;
  }
  if (Install()) {
    g_ready = true;
    return true;
  }
  KillTimer(nullptr, g_timer);
  host->Log("IgnoreErrors: required exports or MessageBoxA import unavailable; initialization failed");
  return false;
}
