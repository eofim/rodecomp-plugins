// Change GoldPC Max Points (WARP: ChangeGoldPCMaxPoints).
//
// In the official client, the maximum Gold PC / Mileage points (UIMileageWnd) is capped at 300.
// When points reach 300:
//   1. The point string is formatted with max 300 (push 300 at UIMileageWnd text formatting method).
//   2. The window OnDraw checks if points < 300 (cmp [edi+98h], 300) to display the countdown timer or "MAX".
//   3. The window OnProcess checks if points < 300 (cmp [esi+98h], 300) to keep updating the remaining seconds.
//
// This plugin reads the desired maximum points from plugins\ChangeGoldPCMaxPoints.ini (default 1000, max 99999)
// and updates all 3 sites in memory.

#include "RoPlugin.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <windows.h>

namespace {
  const RoHostApi* g_host = nullptr;

  struct PatternByte {
    uint8_t byte;
    bool isWildcard;
  };

  std::vector<PatternByte> ParsePattern(const char* str) {
    std::vector<PatternByte> pattern;
    const char* p = str;
    while (*p) {
      while (*p == ' ') p++;
      if (!*p) break;
      if (*p == '?') {
        pattern.push_back({0, true});
        while (*p == '?') p++;
      } else {
        char hex[3] = {p[0], p[1], 0};
        pattern.push_back({static_cast<uint8_t>(std::strtoul(hex, nullptr, 16)), false});
        p += 2;
      }
    }
    return pattern;
  }

  const uint8_t* FindPattern(const uint8_t* start, size_t size, const char* patternStr) {
    const std::vector<PatternByte> pattern = ParsePattern(patternStr);
    if (pattern.empty() || size < pattern.size()) return nullptr;
    const size_t maxOffset = size - pattern.size();
    for (size_t i = 0; i <= maxOffset; ++i) {
      bool match = true;
      for (size_t j = 0; j < pattern.size(); ++j) {
        if (!pattern[j].isWildcard && start[i + j] != pattern[j].byte) {
          match = false;
          break;
        }
      }
      if (match) return start + i;
    }
    return nullptr;
  }

  bool PatchDword(void* address, uint32_t value) {
    DWORD oldProtect;
    if (!VirtualProtect(address, sizeof(uint32_t), PAGE_EXECUTE_READWRITE, &oldProtect)) {
      return false;
    }
    *reinterpret_cast<uint32_t*>(address) = value;
    VirtualProtect(address, sizeof(uint32_t), oldProtect, &oldProtect);
    FlushInstructionCache(GetCurrentProcess(), address, sizeof(uint32_t));
    return true;
  }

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

  uint32_t ReadConfigMaxPoints() {
    const char* path = ConfigPath();
    if (!path) return 1000;

    int points = GetPrivateProfileIntA("ChangeGoldPCMaxPoints", "MaxPoints", -1, path);
    if (points == -1) {
      // Create default file if it doesn't exist
      WritePrivateProfileStringA("ChangeGoldPCMaxPoints", "MaxPoints", "1000", path);
      points = 1000;
    }

    if (points < 1) points = 1;
    if (points > 99999) points = 99999;
    return static_cast<uint32_t>(points);
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;

  const uint32_t maxPoints = ReadConfigMaxPoints();
  g_host->Log("ChangeGoldPCMaxPoints: target max points = %u", maxPoints);

  HMODULE exe = GetModuleHandleA(nullptr);
  if (!exe) {
    g_host->Log("ChangeGoldPCMaxPoints: failed to get exe module handle");
    return false;
  }

  const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
    g_host->Log("ChangeGoldPCMaxPoints: invalid DOS header");
    return false;
  }

  const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(exe) + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) {
    g_host->Log("ChangeGoldPCMaxPoints: invalid NT headers");
    return false;
  }

  const uint8_t* codeBase = reinterpret_cast<const uint8_t*>(exe) + nt->OptionalHeader.BaseOfCode;
  const size_t codeSize = nt->OptionalHeader.SizeOfCode;

  // Site 1: PUSH 300 (UIMileageWnd text format)
  // Pattern: 68 2C 01 00 00 68 3B 0A 00 00 E8 ?? ?? ?? ??
  const uint8_t* site1 = FindPattern(codeBase, codeSize, "68 2C 01 00 00 68 3B 0A 00 00 E8");
  if (!site1) {
    g_host->Log("ChangeGoldPCMaxPoints: Patch #1 pattern (PUSH 300) not found");
    return false;
  }

  // Site 2: CMP [EDI+98], 300 (UIMileageWnd::OnDraw)
  // Primary: 81 BF 98 00 00 00 2C 01 00 00
  // Fallback: 81 BF ?? ?? ?? ?? 2C 01 00 00 0F 8C
  const uint8_t* site2 = FindPattern(codeBase, codeSize, "81 BF 98 00 00 00 2C 01 00 00");
  if (!site2) {
    site2 = FindPattern(codeBase, codeSize, "81 BF ?? ?? ?? ?? 2C 01 00 00 0F 8C");
  }
  if (!site2) {
    g_host->Log("ChangeGoldPCMaxPoints: Patch #2 pattern (CMP [EDI+??], 300) not found");
    return false;
  }

  // Site 3: CMP [ESI+98], 300 (UIMileageWnd::OnProcess)
  // Primary: 81 BE 98 00 00 00 2C 01 00 00
  // Fallback: 81 BE ?? ?? ?? ?? 2C 01 00 00 7D 73
  const uint8_t* site3 = FindPattern(codeBase, codeSize, "81 BE 98 00 00 00 2C 01 00 00");
  if (!site3) {
    site3 = FindPattern(codeBase, codeSize, "81 BE ?? ?? ?? ?? 2C 01 00 00 7D 73");
  }
  if (!site3) {
    g_host->Log("ChangeGoldPCMaxPoints: Patch #3 pattern (CMP [ESI+??], 300) not found");
    return false;
  }

  // Apply patches
  void* patchAddr1 = const_cast<void*>(reinterpret_cast<const void*>(site1 + 1));
  void* patchAddr2 = const_cast<void*>(reinterpret_cast<const void*>(site2 + 6));
  void* patchAddr3 = const_cast<void*>(reinterpret_cast<const void*>(site3 + 6));

  if (!PatchDword(patchAddr1, maxPoints) ||
      !PatchDword(patchAddr2, maxPoints) ||
      !PatchDword(patchAddr3, maxPoints)) {
    g_host->Log("ChangeGoldPCMaxPoints: failed to write memory patches");
    return false;
  }

  g_host->Log("ChangeGoldPCMaxPoints: patched 3 locations (0x%p, 0x%p, 0x%p) to %u",
              patchAddr1, patchAddr2, patchAddr3, maxPoints);
  return true;
}
