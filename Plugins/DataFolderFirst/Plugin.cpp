// Read data folder first (WARP: DataFolderFirst).
//
// The game resolves every resource through PakRegistry::Read, which tries the opened GRF archives first and only
// falls back to a loose file on disk when the archive lookup misses. This plugin reverses that order: a loose file
// under the data\ folder wins over the same path inside a GRF. That lets you drop custom sprites, textures or lua
// files into data\ and see them in game without repacking the GRF, exactly like WARP's DataFolderFirst patch.
//
// Replaced exe function (not inlined into its callers in the built exe; each caller calls it):
//   PakRegistry::Read   the single resource-read entry point. ReadArchive (GRF lookup) and ReadLooseResource
//                       (CreateFileA on the path) are the exe's own helpers, called here in the opposite order.
#include "RoPlugin.h"

#include "Archive/PakRegistry.h"

namespace {
  const RoHostApi* g_host;

  // Stands in for the __thiscall member PakRegistry::Read: same layout, same calling convention.
  struct PakRegistryDataFirst : PakRegistry {
    void* Read(const char* filename, std::uint32_t* size, int) {
      void* result = this->ReadLooseResource(filename, size);
      if (result) {
        return result;
      }

      return this->ReadArchive(filename, size);
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  return host->Replace(ro::Address(&PakRegistry::Read), ro::Address(&PakRegistryDataFirst::Read), "DataFolderFirst");
}
