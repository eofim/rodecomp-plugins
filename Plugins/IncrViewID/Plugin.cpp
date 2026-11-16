// Increase headgear viewID limit (WARP: IncrViewID).
//
// In the official client, the headgear accessory table (CSession::m_accessoryNames)
// is resized to a hardcoded limit (3000 in modern clients, 1000/2000 in older clients)
// and queried from Lua via "ReqAccName" for each ID in [1, limit).
// Headgears with View IDs >= limit cannot resolve their sprite names and fall back to
// default ("_병아리모자").
//
// This plugin raises that limit (default 32000, configurable in plugins\IncrViewID.ini)
// by updating the allocation and loop limit constants in CSession::InitResourceNameTables.

#include "RoPlugin.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <windows.h>

namespace {
  const RoHostApi* g_host = nullptr;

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

  uint32_t ReadConfigLimit() {
    const char* path = ConfigPath();
    if (!path) return 32000;

    int limit = GetPrivateProfileIntA("IncrViewID", "ViewIDLimit", -1, path);
    if (limit == -1) {
      WritePrivateProfileStringA("IncrViewID", "ViewIDLimit", "32000", path);
      limit = 32000;
    }

    if (limit < 1000) limit = 1000;
    if (limit > 65535) limit = 65535;
    return static_cast<uint32_t>(limit);
  }

  const uint8_t* FindBytes(const uint8_t* start, size_t size, const uint8_t* pattern, size_t patternSize) {
    if (!start || size < patternSize || patternSize == 0) return nullptr;
    const size_t maxOffset = size - patternSize;
    for (size_t i = 0; i <= maxOffset; ++i) {
      if (std::memcmp(start + i, pattern, patternSize) == 0) {
        return start + i;
      }
    }
    return nullptr;
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;

  const uint32_t newLimit = ReadConfigLimit();
  g_host->Log("IncrViewID: target viewID limit = %u", newLimit);

  HMODULE exe = GetModuleHandleA(nullptr);
  if (!exe) {
    g_host->Log("IncrViewID: failed to get exe module handle");
    return false;
  }

  const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
    g_host->Log("IncrViewID: invalid DOS header");
    return false;
  }

  const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(exe) + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) {
    g_host->Log("IncrViewID: invalid NT headers");
    return false;
  }

  const uint8_t* base = reinterpret_cast<const uint8_t*>(exe);
  const uint8_t* codeBase = base + nt->OptionalHeader.BaseOfCode;
  const size_t codeSize = nt->OptionalHeader.SizeOfCode;
  const size_t imageSize = nt->OptionalHeader.SizeOfImage;

  // 1. Locate the string "ReqAccName" in the binary image
  const char kReqAccName[] = "ReqAccName";
  const uint8_t* strPtr = FindBytes(base, imageSize, reinterpret_cast<const uint8_t*>(kReqAccName), sizeof(kReqAccName));
  if (!strPtr) {
    // Also try without null terminator in case of length-prefixed or obfuscated packing
    strPtr = FindBytes(base, imageSize, reinterpret_cast<const uint8_t*>(kReqAccName), sizeof(kReqAccName) - 1);
  }

  if (!strPtr) {
    g_host->Log("IncrViewID: 'ReqAccName' string not found in executable");
    return false;
  }

  const uint32_t strVa = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(strPtr));
  g_host->Log("IncrViewID: 'ReqAccName' found at VA 0x%08X", strVa);

  // 2. Locate PUSH <strVa> in the code section: opcode 0x68 followed by strVa
  uint8_t pushPattern[5];
  pushPattern[0] = 0x68;
  std::memcpy(pushPattern + 1, &strVa, sizeof(strVa));

  const uint8_t* pushAddr = FindBytes(codeBase, codeSize, pushPattern, sizeof(pushPattern));
  if (!pushAddr) {
    g_host->Log("IncrViewID: PUSH ReqAccName instruction not found in code section");
    return false;
  }

  g_host->Log("IncrViewID: PUSH ReqAccName found at VA 0x%08X",
              static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pushAddr)));

  // 3. Search around PUSH ReqAccName for occurrences of the old limit (default 3000, fallback 2000, 1000)
  const uint32_t candidateLimits[] = {3000, 2000, 1000};
  uint32_t detectedOldLimit = 0;
  std::vector<void*> patchTargets;

  const uint8_t* windowStart = (pushAddr >= codeBase + 0x100) ? (pushAddr - 0x100) : codeBase;
  const uint8_t* windowEnd = ((pushAddr + 0x100) <= (codeBase + codeSize)) ? (pushAddr + 0x100) : (codeBase + codeSize);
  const size_t windowSize = static_cast<size_t>(windowEnd - windowStart);

  for (uint32_t candidate : candidateLimits) {
    patchTargets.clear();
    const uint8_t candidateBytes[4] = {
      static_cast<uint8_t>(candidate & 0xFF),
      static_cast<uint8_t>((candidate >> 8) & 0xFF),
      static_cast<uint8_t>((candidate >> 16) & 0xFF),
      static_cast<uint8_t>((candidate >> 24) & 0xFF)
    };

    for (size_t i = 0; i + 4 <= windowSize; ++i) {
      if (std::memcmp(windowStart + i, candidateBytes, 4) == 0) {
        // Validate preceding opcode:
        // PUSH imm32: 68 [candidate] (offset i-1)
        // CMP reg, imm32: 81 fb [candidate] (offset i-2) or 81 f8..ff (offset i-2) or 81 38..3f (offset i-2)
        // MOV reg, imm32: b8..bf [candidate] (offset i-1)
        bool valid = false;
        if (i >= 1 && windowStart[i - 1] == 0x68) {
          valid = true;
        } else if (i >= 2 && windowStart[i - 2] == 0x81) {
          valid = true;
        } else if (i >= 1 && windowStart[i - 1] >= 0xB8 && windowStart[i - 1] <= 0xBF) {
          valid = true;
        } else if (i >= 1 && windowStart[i - 1] == 0x3D) { // CMP EAX, imm32
          valid = true;
        }

        if (valid) {
          patchTargets.push_back(const_cast<void*>(reinterpret_cast<const void*>(windowStart + i)));
        }
      }
    }

    if (patchTargets.size() >= 2 && patchTargets.size() <= 4) {
      detectedOldLimit = candidate;
      break;
    }
  }

  if (detectedOldLimit == 0 || patchTargets.empty()) {
    g_host->Log("IncrViewID: failed to identify old limit instructions around PUSH ReqAccName");
    return false;
  }

  g_host->Log("IncrViewID: detected old limit %u at %u locations", detectedOldLimit,
              static_cast<unsigned>(patchTargets.size()));

  // 4. Patch all matched locations to newLimit
  for (size_t idx = 0; idx < patchTargets.size(); ++idx) {
    void* target = patchTargets[idx];
    if (!PatchDword(target, newLimit)) {
      g_host->Log("IncrViewID: failed to patch memory at 0x%p", target);
      return false;
    }
    g_host->Log("IncrViewID: patched location #%u at 0x%p (%u -> %u)",
                static_cast<unsigned>(idx + 1), target, detectedOldLimit, newLimit);
  }

  g_host->Log("IncrViewID: successfully applied viewID limit %u", newLimit);
  return true;
}
