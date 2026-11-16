// Restore Bard/Dancer Song Effects (WARP: RestoreSongsEffect / Old Song Patch).
//
// In modern Ragnarok Online clients (post-2018 Renewal), the visual ground circles and
// grid effects for Bard and Dancer songs, dances, and ensembles were removed from
// CSkill::OnProcess().
//
// This plugin restores those visual ground effects for all 18 classic Bard and Dancer skills
// by replicating the ground effect launching logic of LandProtector (UNT_LANDPROTECTOR)
// with each skill's respective EF_BOTTOM_* effect ID.

#include "RoPlugin.h"
#include "vendor/minhook/include/MinHook.h"

#include "Contents/Actors/Skill.h"
#include "Contents/Effects/Core/EffectTypes.h"
#include "Contents/Effects/Core/MsgEffect.h"
#include "Contents/Effects/Core/RagEffect.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <windows.h>

namespace {
  const RoHostApi* g_host = nullptr;

  using OnProcessFn = bool (__thiscall*)(CSkill* self);
  OnProcessFn g_originalOnProcess = nullptr;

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

  bool IsEnabled() {
    const char* path = ConfigPath();
    if (!path) return true;
    const int val = GetPrivateProfileIntA("RestoreSongsEffect", "Enabled", -1, path);
    if (val == -1) {
      WritePrivateProfileStringA("RestoreSongsEffect", "Enabled", "1", path);
      return true;
    }
    return val != 0;
  }

  int ReadDurationOffset() {
    const char* path = ConfigPath();
    if (!path) return 21;
    const int val = GetPrivateProfileIntA("RestoreSongsEffect", "DurationOffset", -1, path);
    if (val == -1) {
      WritePrivateProfileStringA("RestoreSongsEffect", "DurationOffset", "21", path);
      return 21;
    }
    return val;
  }

  // Maps song unit IDs (158 to 175) to their corresponding visual bottom effect ID.
  int GetSongEffectId(int unitJob) {
    switch (unitJob) {
      case 158: return EF_BOTTOM_LULLABY;          // 278 - Lullaby
      case 159: return EF_BOTTOM_RICHMANKIM;        // 279 - Mr. Kim A Rich Man
      case 160: return EF_BOTTOM_ETERNALCHAOS;      // 280 - Eternal Chaos
      case 161: return EF_BOTTOM_DRUMBATTLEFIELD;   // 281 - Drum on the Battlefield
      case 162: return EF_BOTTOM_RINGNIBELUNGEN;    // 282 - Ring of Nibelungen
      case 163: return EF_BOTTOM_ROKISWEIL;         // 283 - Loki's Weil
      case 164: return EF_BOTTOM_INTOABYSS;         // 284 - Into the Abyss
      case 165: return EF_BOTTOM_SIEGFRIED;         // 285 - Invulnerable Siegfried
      case 166: return EF_BOTTOM_DISSONANCE;        // 277 - Dissonance
      case 167: return EF_BOTTOM_WHISTLE;           // 286 - A Whistle
      case 168: return EF_BOTTOM_ASSASSINCROSS;     // 287 - Assassin Cross at Sunset
      case 169: return EF_BOTTOM_POEMBRAGI;         // 288 - Poem of Bragi
      case 170: return EF_BOTTOM_APPLEIDUN;         // 289 - Apple of Idun
      case 171: return EF_BOTTOM_UGLYDANCE;         // 290 - Ugly Dance
      case 172: return EF_BOTTOM_HUMMING;           // 291 - Humming
      case 173: return EF_BOTTOM_DONTFORGETME;      // 292 - Please Don't Forget Me
      case 174: return EF_BOTTOM_FORTUNEKISS;       // 293 - Fortune's Kiss
      case 175: return EF_BOTTOM_SERVICEFORYOU;     // 294 - Service for You
      default:  return 0;
    }
  }

  struct SkillHook : public CSkill {
    bool OnProcess_Hook() {
      static const bool enabled = IsEnabled();
      static const int durationOffset = ReadDurationOffset();

      if (enabled) {
        const int job = this->GetEffectiveJob(-1);
        if (job >= 158 && job <= 175) {
          this->UpdateGaugePositions();
          this->ProcessDamageMessages();

          const int effectId = GetSongEffectId(job);
          if (effectId != 0) {
            if (!this->m_effect) {
              this->m_effect = this->LaunchEffect(effectId, vector3d{0.0f, 0.0f, 0.0f}, 0.0f);
            }
            if (this->m_effect) {
              const int duration = this->m_effect->GetDuration();
              this->m_effect->SetStateDuration(duration + durationOffset);
            }
          }
          return true;
        }
      }

      return g_originalOnProcess(this);
    }
  };

  void* FollowThunk(void* address) {
    auto* bytes = static_cast<unsigned char*>(address);
    if (bytes && bytes[0] == 0xFF && bytes[1] == 0x25) { // jmp dword ptr [iat]
      auto* target = *reinterpret_cast<void**>(bytes + 2);
      return *reinterpret_cast<void**>(target);
    }
    if (bytes && bytes[0] == 0xE9) { // jmp rel32
      const auto offset = *reinterpret_cast<std::int32_t*>(bytes + 1);
      return bytes + 5 + offset;
    }
    return address;
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;

  if (MH_Initialize() != MH_OK) {
    g_host->Log("RestoreSongsEffect: MH_Initialize failed");
    return false;
  }

  void* target = FollowThunk(ro::Address(&CSkill::OnProcess));
  void* replacement = ro::Address(&SkillHook::OnProcess_Hook);

  const auto status = MH_CreateHook(target, replacement, reinterpret_cast<void**>(&g_originalOnProcess));
  if (status != MH_OK) {
    g_host->Log("RestoreSongsEffect: MH_CreateHook failed: %s (target %p)",
                MH_StatusToString(status), target);
    MH_Uninitialize();
    return false;
  }

  const auto enableStatus = MH_EnableHook(target);
  if (enableStatus != MH_OK) {
    g_host->Log("RestoreSongsEffect: MH_EnableHook failed: %s", MH_StatusToString(enableStatus));
    MH_Uninitialize();
    return false;
  }

  g_host->Log("RestoreSongsEffect: hooked CSkill::OnProcess at %p successfully (all 18 song effects restored)", target);
  return true;
}
