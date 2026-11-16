#include "RoPlugin.h"
#include "AffinityRules.h"
#include "vendor/minhook/include/MinHook.h"

#include "Client/Mode/CGameMode.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/ModeDragState.h"
#include "Client/Session/Session.h"
#include "Contents/Items/ItemInfo.h"
#include "Contents/Messenger/ClientMessenger.h"
#include "Resource/Bitmap/BitmapResource.h"
#include "Resource/Bitmap/TextureNames.h"
#include "Resource/ResourceMgr.h"
#include "Script/LuaScript.h"
#include "UI/Items/UIEquipWnd.h"
#include "UI/Items/UISwapEquipmentWnd.h"
#include "UI/Window/UIWindowMgr.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/WindowId.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

int GetEquipLocationMask(const int& location);
namespace EquipmentProperties {
  // Same method-only declaration used by rodecomp's Session.cpp.
  class CEquipmentPropertiesMgr {
  public:
    static CEquipmentPropertiesMgr* GetInstance();
    void RefreshWearable(const std::uint32_t& key);
  };
}

namespace {
  const RoHostApi* g_host;
  struct State {
    ITEM_INFO items[6];
    int unlocked = 3;
  };
  State* g_state;
  State& Data() {
    // Init runs before the exe CRT. Construct exe-owned item types only on first use.
    if (!g_state) g_state = new State;
    return *g_state;
  }

  void Refresh() {
    if (g_windowMgr.equipWnd) g_windowMgr.equipWnd->Invalidate();
  }
  void Clear() {
    for (auto& item : Data().items) item.Reset();
  }
  void Save(const ITEM_INFO& item) {
    const int slot = affinity::Slot(item.identity[3]);
    if (slot < 0) return;
    for (int i = 0; i < 6; ++i) {
      if (i != slot && Data().items[i].identity[1] == item.identity[1]) Data().items[i].Reset();
    }
    Data().items[slot] = item;
    Data().items[slot].quantity = 1;
    Refresh();
  }

  template<class Member> Member As(void* pointer) {
    static_assert(sizeof(Member) == sizeof(pointer), "single inheritance only");
    Member member;
    std::memcpy(&member, &pointer, sizeof(member));
    return member;
  }

  void *oLoad, *oEquip, *oUnequip, *oGet, *oSet, *oFind, *oReplacement, *oSlots, *oAlternate, *oSwap;
  void *oReset, *oInventoryReset, *oStatus, *oMaskToId, *oIdToMask;
  void *oCreate, *oPaint, *oMessage, *oIcon, *oEntry, *oDrop, *oStore;

  struct Session : CSession {
    bool Load(const ITEM_INFO& item, const char* name) {
      Save(item);
      return (this->*As<decltype(&CSession::EquipInventoryItem)>(oLoad))(item, name);
    }
    bool Equipped(ITEM_INFO& item) {
      if (affinity::Slot(item.identity[3]) >= 0 && item.bindOnEquip == 1) item.bindOnEquip = 2;
      Save(item);
      return (this->*As<decltype(&CSession::OnItemEquipped)>(oEquip))(item);
    }
    bool Unequip(int location, std::uint32_t identity) {
      const int slot = affinity::Slot(location);
      if (slot >= 0) {
        ITEM_INFO& equipped = Data().items[slot];
        if (equipped.identity[1] && identity && equipped.identity[1] != identity) return true;
        if (equipped.identity[1] && (!identity || equipped.identity[1] == identity)) {
          ITEM_INFO item(equipped);
          item.identity[3] = 0;
          this->AddInventoryItem(item, 1);
          equipped.Reset();
          Refresh();
        }
      }
      return (this->*As<decltype(&CSession::UnequipItem)>(oUnequip))(location, identity);
    }
    ITEM_INFO Get(int index) const {
      if (index >= 16 && index < 22) return Data().items[index - 16];
      return (this->*As<decltype(&CSession::GetEquippedItemAt)>(oGet))(index);
    }
    void Set(unsigned int index, const ITEM_INFO& item) {
      if (index >= 16 && index < 22) {
        Data().items[index - 16] = item;
        EquipmentProperties::CEquipmentPropertiesMgr::GetInstance()->RefreshWearable(item.identity[3]);
        Refresh();
        return;
      }
      (this->*As<decltype(&CSession::SetEquippedItem)>(oSet))(index, item);
    }
    ITEM_INFO Find(std::uint32_t identity, int* index) const {
      if (identity) for (int i = 0; i < 6; ++i) {
        if (Data().items[i].identity[1] == identity) {
          *index = 16 + i;
          return Data().items[i];
        }
      }
      return (this->*As<decltype(&CSession::FindEquippedItem)>(oFind))(identity, index);
    }
    ITEM_INFO* Replacement(const ITEM_INFO* item) {
      if (item && !item->identity[3] && (item->identity[2] & affinity::AllSlots)) {
        for (int i = 0; i < 6; ++i) {
          if ((item->identity[2] & affinity::Mask(i)) && Data().items[i].quantity) return &Data().items[i];
        }
        return nullptr;
      }
      return (this->*As<decltype(&CSession::GetEquippedItem)>(oReplacement))(item);
    }
    EquipSlots Slots(int location) {
      const int slot = affinity::Slot(location);
      if (slot >= 0) return {{-1, -1, 16 + slot}};
      return (this->*As<decltype(&CSession::GetEquipSlots)>(oSlots))(location);
    }
    bool Alternate(const ITEM_INFO& item) {
      // The native alternate/swap arrays have ten entries, never index them with 16..21.
      if (affinity::Slot(item.identity[3]) >= 0) return true;
      return (this->*As<decltype(&CSession::Equip)>(oAlternate))(item);
    }
    bool Swap(const ITEM_INFO& item) {
      if (item.identity[3] & affinity::AllSlots) return false;
      return (this->*As<decltype(&CSession::EquipSwapEquipmentItem)>(oSwap))(item);
    }
    void Reset() {
      Clear();
      (this->*As<decltype(&CSession::ResetEquipment)>(oReset))();
    }
    void InventoryReset() {
      Clear();
      Data().unlocked = 3;
      (this->*As<decltype(&CSession::ResetInventoryItems)>(oInventoryReset))();
    }
  };

  int MaskToId(const int& mask) {
    const int slot = affinity::Slot(mask);
    return slot >= 0 ? 36 + slot : reinterpret_cast<decltype(&GetEquipLocationIndex)>(oMaskToId)(mask);
  }
  int IdToMask(const int& id) {
    if (id >= 36 && id < 42) return affinity::Mask(id - 36);
    return reinterpret_cast<decltype(&GetEquipLocationMask)>(oIdToMask)(id);
  }
  struct Game : CGameMode {
    void Status(const unsigned char* packet) {
      const int count = affinity::ReadUnlock(packet);
      if (count >= 0) {
        if (count) {
          Data().unlocked = count;
          Refresh();
        } else {
          g_host->Log("Affinities: ignored malformed AFFS unlock packet");
        }
        return;
      }
      (this->*As<decltype(&CGameMode::ReceiveStatusBonus)>(oStatus))(packet);
    }
  };

  struct Position { int x, y; };
  struct Config {
    int height = 54;
    int flags = 3;
    int bgX = 0, bgY = 0;
    Position slots[6];
    char background[260] = {}, locked[260] = {}, slotImage[260] = {};
    char title[260] = "Afinidades";
  };
  bool g_creating;
  lua_State* g_luaState;
  const char kHudQuery[] =
#include "HudQuery.inc"
  ;

  bool Query(int index, int width, int (&numbers)[4], char (&path)[260]) {
    LuaScript* script = g_session.m_hotkeyScript;
    lua_State* state = script ? script->GetState() : nullptr;
    if (!state) return false;
    if (g_luaState != state) {
      if (!script->Execute(kHudQuery, sizeof(kHudQuery) - 1)) return false;
      g_luaState = state;
    }
    double values[4] = {};
    const char* text = nullptr;
    if (!script->Call("RoAffinitiesQuery", "dd>lllls", index, width, &values[0], &values[1], &values[2], &values[3], &text)) return false;
    for (int i = 0; i < 4; ++i) {
      const double value = values[i];
      if (!std::isfinite(value) || value < -4096 || value > 4096) return false;
      numbers[i] = static_cast<int>(value);
    }
    strncpy_s(path, text ? text : "", _TRUNCATE);
    return true;
  }
  Config Configuration(int width) {
    Config config;
    int numbers[4]; char path[260];
    if (Query(0, width, numbers, path)) {
      config.height = affinity::Clamp(numbers[0], 44, 256);
      config.flags = numbers[1] & 3;
      config.bgX = affinity::Clamp(numbers[2], -1024, 1024);
      config.bgY = affinity::Clamp(numbers[3], -256, 256);
      strcpy_s(config.background, path);
    }
    for (int i = 0; i < 6; ++i) {
      config.slots[i] = {affinity::Clamp((width - 194) / 2 + i * 34, 0, width - 24), 20};
      if (Query(i + 1, width, numbers, path)) {
        config.slots[i].x = affinity::Clamp(numbers[0], 0, width - 24);
        config.slots[i].y = affinity::Clamp(numbers[1], 0, config.height - 24);
      }
    }
    if (Query(-1, width, numbers, path)) strcpy_s(config.locked, path);
    if (Query(-2, width, numbers, path)) strcpy_s(config.slotImage, path);
    if (Query(-3, width, numbers, path) && *path) strcpy_s(config.title, path);
    return config;
  }

  bool Panel(const UIEquipWnd* window) {
    return window->m_viewOther == 0 && window->m_page == 0 && window->geometry.height > 17;
  }
  int BaseHeight(const UIEquipWnd* window) {
    return window->contentOffset + 167 + (window->swapWindow && window->swapWindow->geometry.state ? 158 : 0);
  }
  void Layout(UIEquipWnd* window) {
    if (g_creating || window->m_viewOther || !window->m_tabs || window->geometry.height <= 17) return;
    const Config config = Configuration(window->geometry.width);
    const int height = BaseHeight(window) + (Panel(window) ? config.height : 0);
    if (window->geometry.height != height) {
      window->Resize(window->geometry.width, height);
      window->Invalidate();
    }
    window->m_show = height;
  }
  int Hit(UIEquipWnd* window, int x, int y) {
    if (!Panel(window)) return -1;
    const Config config = Configuration(window->geometry.width);
    const int top = BaseHeight(window);
    for (int i = 0; i < 6; ++i) {
      if (x >= config.slots[i].x && x < config.slots[i].x + 24 &&
          y >= top + config.slots[i].y && y < top + config.slots[i].y + 24) return i;
    }
    return -1;
  }
  bool Image(UIEquipWnd* window, int x, int y, const char* path, bool center) {
    if (!*path) return false;
    auto* bitmap = static_cast<CBitmapRes*>(ResourceMgr::Instance().Load(Resolve(path)));
    if (!bitmap) return false;
    if (center) { x += (24 - bitmap->image.width) / 2; y += (24 - bitmap->image.height) / 2; }
    window->DrawBitmap(x, y, bitmap, true);
    return true;
  }

  struct EquipWindow : UIEquipWnd {
    void Create(int width, int height) {
      g_luaState = nullptr;
      g_creating = true;
      (this->*As<decltype(&UIEquipWnd::OnCreate)>(oCreate))(width, height);
      g_creating = false;
      Layout(this);
    }
    void PaintPanel() {
      (this->*As<decltype(&UIEquipWnd::Paint)>(oPaint))();
      if (!Panel(this)) return;
      const Config config = Configuration(this->geometry.width);
      const int top = BaseHeight(this);
      this->FillRegion(1, top, this->geometry.width - 2, config.height - 1, 0xF3F3F3);
      Image(this, config.bgX, top + config.bgY, config.background, false);
      if (config.flags & 2) this->DrawTextAt(this->geometry.width / 2 - 28, top + 1, config.title, 0, 0, 11, 0x404040, 0, 0);
      for (int i = 0; i < 6; ++i) {
        const int x = config.slots[i].x, y = top + config.slots[i].y;
        if (!Image(this, x, y, config.slotImage, true) && (config.flags & 1)) {
          this->FillRegion(x, y, 24, 24, i < Data().unlocked ? 0xFFFFFF : 0xC0C0C0);
          this->DrawRectOutline(x, y, 24, 24, 0xA0A0A0);
        }
        if (i >= Data().unlocked) {
          if (!Image(this, x, y, config.locked, true)) this->DrawTextAt(x + 8, y + 6, "X", 0, 0, 11, 0x606060, 0, 0);
        } else if (Data().items[i].identity[1]) {
          this->DrawItemIcon(x, y, Data().items[i], 0);
        }
      }
    }
    int Message(UIWindow* sender, int message, std::intptr_t a, std::intptr_t b, std::intptr_t c, std::intptr_t d) {
      const int result = (this->*As<decltype(&UIEquipWnd::SendMsg)>(oMessage))(sender, message, a, b, c, d);
      if (message == UM_TAB || message == UM_SETINFO || message == UM_COMMAND || message == UM_REFRESH) Layout(this);
      return result;
    }
    ITEM_INFO Icon(int x, int y) {
      const int slot = Hit(this, x, y);
      if (slot >= 0) return slot < Data().unlocked ? Data().items[slot] : ITEM_INFO(0);
      return (this->*As<decltype(&UIEquipWnd::ItemIconAt)>(oIcon))(x, y);
    }
    ITEM_INFO Entry(int x, int y) {
      const int slot = Hit(this, x, y);
      if (slot >= 0) return slot < Data().unlocked ? Data().items[slot] : ITEM_INFO(0);
      return (this->*As<decltype(&UIEquipWnd::ItemEntryAt)>(oEntry))(x, y);
    }
    void Drop(int x, int y, std::intptr_t value) {
      const int slot = Hit(this, x, y);
      if (slot < 0) {
        (this->*As<decltype(&UIEquipWnd::DragAndDrop)>(oDrop))(x, y, value);
        return;
      }
      const auto* drag = reinterpret_cast<const ModeDragState*>(value);
      CGameMode* mode = g_modeMgr.GetGameMode();
      if (mode && drag && slot < Data().unlocked && drag->source == 1 && !g_windowMgr.LookupWindow(WID_EXCHANGEUI)) {
        const ITEM_INFO item = g_session.LookupClientItemByIdentity(drag->id);
        if (item.identified && !item.identity[3] && (item.identity[2] & affinity::Mask(slot)))
          mode->SendMsg(MM_WEAR_EQUIP, drag->id, affinity::Mask(slot), 0, 0);
      }
      if (g_modeMgr.currentMode) g_modeMgr.currentMode->SendMsg(MM_CANCEL_DRAG, 0, 0, 0, 0);
    }
    void Store() {
      const int height = this->geometry.height, shown = this->m_show;
      if (!this->m_viewOther) {
        if (height > 17) this->geometry.height = BaseHeight(this);
        this->m_show = BaseHeight(this);
      }
      (this->*As<decltype(&UIEquipWnd::StoreInfo)>(oStore))();
      this->geometry.height = height;
      this->m_show = shown;
    }
  };

  void* Target(void* pointer) {
    auto* code = static_cast<unsigned char*>(pointer);
    // Ragexe.lib exposes a DLL import thunk, not the function's first instruction.
    if (code[0] == 0xFF && code[1] == 0x25) {
      void** slot;
      std::memcpy(&slot, code + 2, sizeof(slot));
      return *slot;
    }
    return pointer;
  }
  template<class Function, class Replacement>
  bool Hook(Function function, Replacement replacement, void** original, const char* name) {
    void* target = Target(ro::Address(function));
    // A pointer to a virtual member can designate MSVC's vcall thunk. Resolve
    // UI overrides by their real exported names instead of patching that thunk.
    if (std::strncmp(name, "UIEquipWnd::", 12) == 0) {
      char prefix[128];
      std::snprintf(prefix, sizeof(prefix), "?%s@UIEquipWnd@@", name + 12);
      auto* base = reinterpret_cast<unsigned char*>(GetModuleHandleA(nullptr));
      auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
      auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
      auto* table = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress);
      auto* names = reinterpret_cast<DWORD*>(base + table->AddressOfNames);
      target = nullptr;
      for (DWORD i = 0; i < table->NumberOfNames; ++i) {
        const char* exported = reinterpret_cast<const char*>(base + names[i]);
        if (std::strncmp(exported, prefix, std::strlen(prefix)) == 0) {
          target = reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA(nullptr), exported));
          break;
        }
      }
      if (!target) { g_host->Log("Affinities: missing export %s", prefix); return false; }
    }
    auto* base = reinterpret_cast<unsigned char*>(GetModuleHandleA(nullptr));
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const auto rva = reinterpret_cast<std::uintptr_t>(target) - reinterpret_cast<std::uintptr_t>(base);
    if (rva >= nt->OptionalHeader.SizeOfImage) {
      g_host->Log("Affinities: %s target is outside Ragexe", name);
      return false;
    }
    auto* exports = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress);
    auto* addresses = reinterpret_cast<DWORD*>(base + exports->AddressOfFunctions);
    unsigned aliases = 0;
    for (DWORD i = 0; i < exports->NumberOfFunctions; ++i) if (addresses[i] == rva) ++aliases;
    if (aliases != 1 || *static_cast<unsigned char*>(target) == 0xE9) {
      g_host->Log("Affinities: %s is shared or already detoured; refusing to change it", name);
      return false;
    }
    const auto status = MH_CreateHook(target, ro::Address(replacement), original);
    if (status == MH_OK) {
      g_host->Log("Affinities: prepared %s at %p", name, target);
      return true;
    }
    g_host->Log("Affinities: %s hook failed: %s", name, MH_StatusToString(status));
    return false;
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  if (MH_Initialize() != MH_OK) return false;
  const bool ready =
    Hook(&CSession::EquipInventoryItem, &Session::Load, &oLoad, "EquipInventoryItem") &&
    Hook(&CSession::OnItemEquipped, &Session::Equipped, &oEquip, "OnItemEquipped") &&
    Hook(&CSession::UnequipItem, &Session::Unequip, &oUnequip, "UnequipItem") &&
    Hook(&CSession::GetEquippedItemAt, &Session::Get, &oGet, "GetEquippedItemAt") &&
    Hook(&CSession::SetEquippedItem, &Session::Set, &oSet, "SetEquippedItem") &&
    Hook(&CSession::FindEquippedItem, &Session::Find, &oFind, "FindEquippedItem") &&
    Hook(&CSession::GetEquippedItem, &Session::Replacement, &oReplacement, "GetEquippedItem") &&
    Hook(&CSession::GetEquipSlots, &Session::Slots, &oSlots, "GetEquipSlots") &&
    Hook(&CSession::Equip, &Session::Alternate, &oAlternate, "Equip") &&
    Hook(&CSession::EquipSwapEquipmentItem, &Session::Swap, &oSwap, "EquipSwapEquipmentItem") &&
    Hook(&CSession::ResetEquipment, &Session::Reset, &oReset, "ResetEquipment") &&
    Hook(&CSession::ResetInventoryItems, &Session::InventoryReset, &oInventoryReset, "ResetInventoryItems") &&
    Hook(&CGameMode::ReceiveStatusBonus, &Game::Status, &oStatus, "ReceiveStatusBonus") &&
    Hook(&GetEquipLocationIndex, &MaskToId, &oMaskToId, "GetEquipLocationIndex") &&
    Hook(&GetEquipLocationMask, &IdToMask, &oIdToMask, "GetEquipLocationMask") &&
    Hook(&UIEquipWnd::OnCreate, &EquipWindow::Create, &oCreate, "UIEquipWnd::OnCreate") &&
    Hook(&UIEquipWnd::Paint, &EquipWindow::PaintPanel, &oPaint, "UIEquipWnd::Paint") &&
    Hook(&UIEquipWnd::SendMsg, &EquipWindow::Message, &oMessage, "UIEquipWnd::SendMsg") &&
    Hook(&UIEquipWnd::ItemIconAt, &EquipWindow::Icon, &oIcon, "UIEquipWnd::ItemIconAt") &&
    Hook(&UIEquipWnd::ItemEntryAt, &EquipWindow::Entry, &oEntry, "UIEquipWnd::ItemEntryAt") &&
    Hook(&UIEquipWnd::DragAndDrop, &EquipWindow::Drop, &oDrop, "UIEquipWnd::DragAndDrop") &&
    Hook(&UIEquipWnd::StoreInfo, &EquipWindow::Store, &oStore, "UIEquipWnd::StoreInfo");
  if (!ready) { MH_Uninitialize(); return false; }
  const auto status = MH_EnableHook(MH_ALL_HOOKS);
  if (status != MH_OK) {
    host->Log("Affinities: enabling hooks failed: %s", MH_StatusToString(status));
    MH_Uninitialize();
    return false;
  }
  host->Log("Affinities: six slots ready; default unlock count 3, AFFS protocol A6060001");
  return true;
}
