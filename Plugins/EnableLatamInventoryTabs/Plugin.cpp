// Reproduces the RO LATAM inventory side tabs (WARP: EnableLatamInventoryTabs).
//
// The text based UITabControl of UIItemWnd is replaced by the bitmap strip UITab
// (type 4, 21x134, basic_interface\tab_pri_01..04.bmp), with per-tab tooltips,
// exactly as the LATAM client does it.
#include "RoPlugin.h"

#include "Client/Input/Mouse.h"
#include "Client/Mode/ModeMgr.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Session/Session.h"
#include "Contents/Configuration/ServiceOptions.h"
#include "Contents/Tables/MessageTable.h"
#include "Resource/Bitmap/BitmapResource.h"
#include "Resource/Bitmap/TextureNames.h"
#include "Resource/MSGSTRINGID.h"
#include "Resource/ResourceMgr.h"
#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Buttons/UICheckBox.h"
#include "UI/GameSettings/TalkType.h"
#include "UI/Items/UIItemWnd.h"
#include "UI/Window/UIResizer.h"
#include "UI/Lists/UIScrollBar.h"
#include "UI/Lists/UITabControl.h"
#include "UI/Window/UIEnums.h"
#include "UI/Window/UITab.h"

#include <cstdio>

namespace {
  const RoHostApi* g_host = nullptr;

  class UILatamInventoryTab : public UITab {
  public:
    const char* tooltips[4] = {};

    UILatamInventoryTab() : UITab() {
      // In UITab, geometry.state is at offset 0x30.
      // In UITabControl, activeTabIndex is at offset 0x7C.
      // We keep offset 0x7C synced with geometry.state so any code in UIItemWnd
      // checking activeTabIndex (like Shift+Click favorite check at 0x7C == 3)
      // or restoring saved selectedTab works flawlessly.
      *reinterpret_cast<int*>(reinterpret_cast<char*>(this) + 0x7C) = 0;
      this->tabCount = 4;
      this->style = 4;
    }

    void Paint() override {
      int active = *reinterpret_cast<int*>(reinterpret_cast<char*>(this) + 0x7C);
      if (active >= 0 && active < 4) {
        this->geometry.state = static_cast<std::uint32_t>(active);
      }
      char name[128];
      std::sprintf(name, "유저인터페이스\\basic_interface\\tab_pri_%02d.bmp", this->geometry.state + 1);
      CBitmapRes* bitmap = static_cast<CBitmapRes*>(ResourceMgr::Instance().Load(Resolve(name)));
      if (bitmap) {
        this->DrawBitmap(0, 0, bitmap, false);
      }
    }

    void OnLBtnDown(int, int y) override {
      if (!this->parent) return;
      int tabHeight = this->geometry.height / 4;
      if (tabHeight <= 0) return;
      int index = y / tabHeight;
      if (index < 0) index = 0;
      if (index > 3) index = 3;

      if (this->geometry.state != static_cast<std::uint32_t>(index)) {
        this->geometry.state = index;
        *reinterpret_cast<int*>(reinterpret_cast<char*>(this) + 0x7C) = index;
        this->Invalidate();
        this->parent->SendMsg(this, UM_TAB, this->geometry.state, 0, 0, 0);
      }
    }

    void ShowTabTooltip(int x, int y) {
      if (this->tabCount <= 0) return;
      int tabHeight = this->geometry.height / this->tabCount;
      if (tabHeight <= 0) return;
      int index = y / tabHeight;
      if (index < 0) index = 0;
      if (index > 3) index = 3;

      if (this->tooltips[index] && g_modeMgr.currentMode) {
        // Exact WARP offset: cursor X + 10, cursor Y - 20
        int screenX = x + 10;
        int screenY = y - 20;
        this->ToScreen(screenX, screenY);
        g_modeMgr.currentMode->ShowTooltip(this->tooltips[index], screenX, screenY, -1, false, true);
      }
    }

    void OnProcess() override {
      this->UIWindow::OnProcess();

      if (!this->geometry.visible) return;
      if (this->parent && !this->parent->geometry.visible) return;

      int originX = 0, originY = 0;
      this->ToScreen(originX, originY);

      int localX = g_mouse.x - originX;
      int localY = g_mouse.y - originY;

      if (localX >= 0 && localX < this->geometry.width &&
          localY >= 0 && localY < this->geometry.height) {
        this->ShowTabTooltip(localX, localY);
      }
    }

    void OnMouseMove(int x, int y) override {
      this->ShowTabTooltip(x, y);
    }

    void OnMouseHover(int x, int y) override {
      this->ShowTabTooltip(x, y);
    }

    int SendMsg(UIWindow* sender, int message, std::intptr_t a, std::intptr_t b, std::intptr_t c, std::intptr_t d) override {
      if (message == UM_SETSTATE) {
        this->geometry.state = static_cast<std::uint32_t>(a);
        *reinterpret_cast<int*>(reinterpret_cast<char*>(this) + 0x7C) = static_cast<int>(a);
        this->Invalidate();
      }
      return 0;
    }
  };

  struct LatamItemWndHook : public UIItemWnd {
    void OnCreateHook(int width, int height) {
      this->resizer = new UIResizer();
      this->resizer->SetSize(16, 16);
      this->resizer->SetDirection(7);
      this->resizer->SetBitmapName("유저인터페이스\\btn_resize.bmp");
      this->resizer->Move(this->geometry.width - 15, this->geometry.height - 15);
      this->resizer->SetColors(0xFFFF00FF, 0xFFFF00FF);
      this->AddChild(this->resizer);

      UIScrollBar* scrollBar = new UIScrollBar();
      this->scrollBar = scrollBar;
      scrollBar->Configure(this->geometry.width - 15, 17, 1, this->geometry.height - 38);
      this->AddChild(this->scrollBar);

      this->baseButton = this->AddBaseButton();
      this->minimizeButton = this->AddMinimizeButton("Ctrl+E", 0);
      this->closeButton = this->AddCloseButton("Alt+E", 0);
      this->expandedHeight = this->geometry.height;
      this->columns = (width - 40) / 32;
      this->visibleRows = (height - 38) / 32;
      this->SendMsg(nullptr, UM_REFRESHITEM, 0, 0, 0, 0);

      UILatamInventoryTab* latamTab = new (std::nothrow) UILatamInventoryTab();
      latamTab->SetSize(21, 134);
      latamTab->Move(0, 17);
      latamTab->SetId(17);
      latamTab->tooltips[0] = LookupMessage(MSI_STORE_TABNAME_0);
      latamTab->tooltips[1] = LookupMessage(MSI_INVENTORY_TABNAME_1);
      latamTab->tooltips[2] = LookupMessage(MSI_STORE_TABNAME_6);
      latamTab->tooltips[3] = LookupMessage(MSI_INVENTORY_TABNAME_3);
      this->AddChild(latamTab);
      this->tabs = reinterpret_cast<UITabControl*>(latamTab);

      this->lockDropBox = new (std::nothrow) UICheckBox();
      this->lockDropBox->SetSize(14, 11);
      this->lockDropBox->SetBitmaps("유저인터페이스\\inventory\\item_drop_lock_on.bmp", "유저인터페이스\\inventory\\item_drop_lock_off.bmp");
      this->lockDropBox->Move(79, height - 16);
      this->lockDropBox->SetChecked(g_session.m_lockItemDrop);
      this->lockDropBox->SetTooltip(LookupMessage(MSI_RODEX_GENERAL));
      this->AddChild(this->lockDropBox);

      UICheckBox* compare = new (std::nothrow) UICheckBox();
      this->optionBox = compare;
      compare->SetSize(12, 12);
      this->optionBox->SetBitmaps("유저인터페이스\\inventory\\item_compare_on.bmp", "유저인터페이스\\inventory\\item_compare_off.bmp");
      this->optionBox->SetId(456);
      this->optionBox->Move(103, height - 17);
      this->optionBox->SetChecked(g_serviceOptions.Get(TT_ITEM_COMPARE_ON_OFF));
      this->optionBox->SetTooltip(LookupMessage(MSI_CONNECT_SNS_WND));
      this->AddChild(this->optionBox);

      this->countButton = new (std::nothrow) UIBitmapButton();
      this->countButton->SetBitmap("유저인터페이스\\inventory\\icon_num.bmp", 0, 0);
      this->countButton->SetBitmap("유저인터페이스\\inventory\\icon_num.bmp", 1, 0);
      this->countButton->SetBitmap("유저인터페이스\\inventory\\icon_num.bmp", 2, 0);
      this->countButton->SetSize(this->countButton->BitmapWidth(), this->countButton->BitmapHeight());
      this->countButton->Move(23, height - 17);
      this->countButton->SetId(545);
      this->countButton->SetTooltip(LookupMessage(MSI_INVENTORY_EXTEND_FAILED_ANOTHER_WORK));
      this->AddChild(this->countButton);

      UIBitmapButton* lockDeal = new UIBitmapButton();
      this->dealLockButton = lockDeal;
      lockDeal->SetBitmap(g_session.m_blockPrivateTab != 1 ? "유저인터페이스\\inventory\\bt_itemDeal_lock_off.bmp" : "유저인터페이스\\inventory\\bt_itemdeal_lock_on.bmp", 0, 0);
      this->dealLockButton->SetBitmap("유저인터페이스\\inventory\\bt_itemDeal_lock_over.bmp", 1, 0);
      this->dealLockButton->SetBitmap("유저인터페이스\\inventory\\bt_itemDeal_lock_press.bmp", 2, 0);
      this->dealLockButton->SetSize(this->dealLockButton->BitmapWidth(), this->dealLockButton->BitmapHeight());
      this->dealLockButton->Move(124, this->geometry.height - 19);
      this->dealLockButton->SetTooltip(LookupMessage(MSI_CONNECT_SNS_PART_SCREEN_SHOT));
      this->dealLockButton->SetId(507);
      this->AddChild(this->dealLockButton);

      this->filterButton = new UIBitmapButton();
      this->RefreshSortButton();
      this->filterButton->SetSize(this->filterButton->BitmapWidth(), this->filterButton->BitmapHeight());
      this->filterButton->Move(157, this->geometry.height - 19);
      this->filterButton->SetId(364);
      this->AddChild(this->filterButton);
    }
  };

  struct TabControlHook : public UITabControl {
    int TabAtHook(int x, int y) {
      if (this->geometry.width == 21 && this->geometry.height == 134) {
        int index = y / (134 / 4);
        if (index < 0) index = 0;
        if (index > 3) index = 3;
        return index;
      }
      int offset = (this->layout == 0 || this->layout == 2) ? y : x;
      for (int index = 0; index < this->TabCount(); ++index) {
        offset -= this->widths[index];
        if (offset < 0) {
          return index;
        }
      }
      return -1;
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  constexpr const char* name = "EnableLatamInventoryTabs";

  void* onCreateTarget = host->Resolve("?OnCreate@UIItemWnd@@UAEXHH@Z");
  if (!onCreateTarget) {
    host->Log("%s: failed to resolve UIItemWnd::OnCreate", name);
    return false;
  }
  if (!host->Replace(onCreateTarget, ro::Address(&LatamItemWndHook::OnCreateHook), name)) {
    return false;
  }

  void* tabAtTarget = host->Resolve("?TabAt@UITabControl@@QAEHHH@Z");
  if (!tabAtTarget) {
    host->Log("%s: failed to resolve UITabControl::TabAt", name);
    return false;
  }
  if (!host->Replace(tabAtTarget, ro::Address(&TabControlHook::TabAtHook), name)) {
    return false;
  }

  return true;
}
