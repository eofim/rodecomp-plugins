// Increase zoom out (WARP: Zoom75Percent / IncrZoom).
//
// The camera's zoom-out limit is the global g_serviceOptionJitterScale: the clamp sites in CGameMode use it as the
// maximum camera distance. The client sets it to 730 when the "expand sight" / zoom-out option is on and to 400
// (g_jitterDistanceScale) when off. ApplyServiceOptionJitterScale is the action GameSettings::SetOption dispatches
// for that option (id 0xF1 = TT_EXPAND_SIGHT_ON_OFF), both when the player toggles it and when saved settings are
// applied. This plugin replaces it so the expanded cap becomes a configurable distance (plugins\IncreaseZoom.ini,
// default 840 = WARP's Zoom75Percent), leaving the 400 "off" arm untouched so the client keeps its own setting.
//
// Replaced exe function: ApplyServiceOptionJitterScale (standalone; its address is stored in the settings action
// table and called from GameSettings::SetOption).
#include "RoPlugin.h"

#include "Contents/Configuration/ServiceOptions.h"

#include <cstring>
#include <windows.h>

// Exported exe helpers used by the replacement (not declared in a public header).
void NotifyServiceOption(unsigned char enabled, int enabledMessage, int disabledMessage, int color);
void ApplyServiceOptionJitterScale(int id, unsigned char value, bool notify, int enabledMessage, int disabledMessage);

namespace {
  const RoHostApi* g_host;

  // g_jitterDistanceScale (the "off" arm) has internal linkage in the exe, so its value is used directly.
  constexpr float kDefaultJitterScale = 400.0f;

  // plugins\IncreaseZoom.ini, next to this DLL.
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

  // The configured expanded zoom-out distance (default 840), read once.
  float ExpandedDistance() {
    static float distance = 0.0f;
    if (distance == 0.0f) {
      const char* path = ConfigPath();
      const int value = path ? GetPrivateProfileIntA("IncreaseZoom", "Distance", 840, path) : 840;
      distance = value > 0 ? static_cast<float>(value) : 840.0f;
      g_host->Log("IncreaseZoom: expanded zoom-out distance %.0f", distance);
    }
    return distance;
  }

  void ApplyServiceOptionJitterScaleZoom(int id, unsigned char value, bool notify, int enabledMessage, int disabledMessage) {
    if (value != g_serviceOptions.Get(id)) {
      g_serviceOptions.Set(id, value);
      if (notify) {
        NotifyServiceOption(value, enabledMessage, disabledMessage, 0x64FFFF);
      }
    }

    g_serviceOptionJitterScale = value ? ExpandedDistance() : kDefaultJitterScale;
  }

  template <class Function>
  void* FunctionAddress(Function* function) {
    return reinterpret_cast<void*>(function);
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  return host->Replace(FunctionAddress(&ApplyServiceOptionJitterScale), FunctionAddress(&ApplyServiceOptionJitterScaleZoom),
                       "IncreaseZoom");
}
