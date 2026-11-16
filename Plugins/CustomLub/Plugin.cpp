// Customize lub files (WARP: CustomItemInfoLub, CustomTownInfoLub, CustomMapInfoLub, CustomAchieveLub, ... most of
// the "Customize *.lub" family in one plugin).
//
// Each of those WARP patches swaps one hardcoded lua filename in the exe for a custom one. This plugin does the same
// for every supported file at once, remapping the requested name to whatever plugins\CustomLub.ini says before the
// load happens, at the two loaders the client funnels these files through:
//
//   luaL_loadfile(L, name)                 disk/GRF loader (Lua 5.1 standard). Covers Iteminfo, Towninfo, MapInfo,
//                                          Achievement_list, CheckAttendance, ChangeMaterial, monster_size_effect,
//                                          PetEvolutionCln, tipbox, PrivateAirplane, and QuestClassificationInfo
//                                          (the last reaches it through CLuaInstance::LoadFile). The replacement
//                                          delegates to LoadLuaResource, which reads the same path from the GRF or
//                                          the loose data folder (PakRegistry::Read) and compiles it, so behaviour
//                                          matches the original fopen path plus a GRF fallback.
//   LuaScript::Load(name, resPath, loose)  LuaFiles514 loader. Covers OngoingQuestInfoList / RecommendedQuestInfoList
//                                          (names passed without extension).
//
// Not covered: spopup and System\Rune\*.lub load through LoadLuaResource directly. Because the luaL_loadfile
// replacement already delegates to LoadLuaResource, replacing LoadLuaResource too would form a load cycle, so those
// files are left to the client. Every other name with no .ini entry loads unchanged.
//
// The plugin loader exports luaL_loadfile under the stable alias RoLuaLoadFile,
// resolved from each executable's linker map. Everything the replacements call
// (LoadLuaResource, LuaScript::Load, LuaScript::Execute, CFile, ResourceExists, PakRegistry) is an exported C++
// symbol resolved through Ragexe.lib as usual.
#include "RoPlugin.h"

#include "Archive/PakRegistry.h"
#include "File/File.h"
#include "File/ResourcePath.h"
#include "Script/LuaFileOperations.h"
#include "Script/LuaScript.h"

#include <cctype>
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include <windows.h>

namespace {
  const RoHostApi* g_host;

  // plugins\CustomLub.ini, next to this DLL (same scheme as RendererDX12.ini).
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

  std::string NormalizeKey(const char* name) {
    std::string key(name);
    for (char& c : key) {
      if (c == '/') {
        c = '\\';
      } else {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
    }
    return key;
  }

  // original (normalized) -> replacement (as written in the ini).
  const std::map<std::string, std::string>& Mappings() {
    static std::map<std::string, std::string> mappings;
    static bool loaded = false;
    if (!loaded) {
      loaded = true;
      if (const char* path = ConfigPath()) {
        std::vector<char> buffer(32768);
        const DWORD read = GetPrivateProfileSectionA("CustomLub", buffer.data(),
                                                     static_cast<DWORD>(buffer.size()), path);
        if (read > 0) {
          for (const char* entry = buffer.data(); *entry; entry += std::strlen(entry) + 1) {
            const char* equals = std::strchr(entry, '=');
            if (!equals || equals == entry) {
              continue;
            }
            std::string original(entry, equals);
            std::string replacement(equals + 1);
            while (!original.empty() && (original.back() == ' ' || original.back() == '\t')) {
              original.pop_back();
            }
            const std::size_t start = replacement.find_first_not_of(" \t");
            replacement = start == std::string::npos ? std::string() : replacement.substr(start);
            if (!replacement.empty()) {
              mappings[NormalizeKey(original.c_str())] = replacement;
            }
          }
        }
      }
      g_host->Log("CustomLub: %zu mapping(s) loaded from %s", mappings.size(), ConfigPath() ? ConfigPath() : "(none)");
    }
    return mappings;
  }

  // Replacement name for a requested lua file, or the original when there is no mapping.
  std::string Remap(const char* name) {
    const std::map<std::string, std::string>& mappings = Mappings();
    const auto found = mappings.find(NormalizeKey(name));
    if (found == mappings.end()) return std::string(name);
    g_host->Log("CustomLub: remap %s -> %s", name, found->second.c_str());
    return found->second;
  }

  // Replacement for the C function luaL_loadfile(lua_State*, const char*): remap the name and load it through the
  // exe's own LoadLuaResource, which leaves the compiled chunk on the lua stack exactly as luaL_loadfile does and
  // returns non-zero on failure.
  int LoadFileRemap(lua_State* state, const char* filename) {
    if (!filename) return 1;
    return LoadLuaResource(state, Remap(filename), 1) ? 0 : 1;
  }

  // Remap counterpart of LuaScript::Load (LuaFiles514 loader). m_state is protected, so a derived stand-in reaches it,
  // and Execute (an exported member) performs the load+run the original did with luaL_loadbuffer + lua_pcall.
  struct LuaScriptRemap : LuaScript {
    bool Load(const char* name, bool resourcePath, bool looseOnly) {
      if (!this->m_state) {
        return false;
      }

      const std::string mapped = Remap(name);
      const std::string prefix = looseOnly ? std::string() : std::string("LuaFiles514\\");
      std::string path = prefix + mapped + ".lub";

      const auto exists = [&](const char* candidate) {
        return resourcePath ? ResourceExists(candidate, looseOnly) : g_pakRegistry.Exists(candidate, looseOnly);
      };
      if (!exists(path.c_str())) {
        path = prefix + mapped + ".lua";
        if (!exists(path.c_str())) {
          return false;
        }
      }

      CFile file;
      if (!file.Open(path.c_str(), 0, resourcePath, looseOnly)) {
        return false;
      }

      const bool loaded = this->Execute(file.GetData(), file.GetSize());
      file.Close();
      return loaded;
    }
  };

  template <class Function>
  void* FunctionAddress(Function* function) {
    return reinterpret_cast<void*>(function);
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  constexpr const char* name = "CustomLub";

  void* target = host->Resolve("RoLuaLoadFile");
  if (!target) {
    host->Log("CustomLub: missing RoLuaLoadFile export; rebuild the executable with the updated plugin loader");
    return false;
  }
  const bool loadFile = host->Replace(target, FunctionAddress(&LoadFileRemap), name);
  if (!host->Replace(ro::Address(&LuaScript::Load), ro::Address(&LuaScriptRemap::Load), name)) {
    host->Log("CustomLub: LuaScript::Load not hooked; Ongoing/Recommended quest list remaps are inactive");
  }
  return loadFile;
}
