// Resize NPC dialog box (WARP: ResizeNpcBox).
//
// The NPC text-input dialog (ZC_OPEN_EDITDLGSTR) is UINpcTextEditDialogWnd. Its OnCreate caps the edit at
// maximum = 70. This plugin replaces that small function with an identical one that uses a configurable limit
// (plugins\ResizeNpcBox.ini, default 4096), so NPCs can accept longer typed answers.
//
// Replaced exe function: UINpcTextEditDialogWnd::OnCreate (standalone; only the edit's maximum differs from the
// original).
#include "RoPlugin.h"

#include "UI/Buttons/UIBitmapButton.h"
#include "UI/Dialogs/UINpcEditDialogWnd.h"
#include "UI/Edit/UIEditCtrl.h"
#include "UI/Window/UIWindowMgr.h"

#include <cstring>
#include <string>
#include <windows.h>

namespace {
  const RoHostApi* g_host;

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

  // The configured NPC input limit, read once. Never below the stock 70.
  int MaxLength() {
    static int value = 0;
    if (value == 0) {
      const char* path = ConfigPath();
      int configured = path ? GetPrivateProfileIntA("ResizeNpcBox", "MaxLength", 4096, path) : 4096;
      if (configured < 70) {
        configured = 70;
      }
      value = configured;
      g_host->Log("ResizeNpcBox: NPC input limit %d", value);
    }
    return value;
  }

  struct NpcTextEditDialogBig : UINpcTextEditDialogWnd {
    void OnCreate(int, int) {
      this->edit = new UIEditCtrl();
      this->edit->SetSize(this->geometry.width - 77, 16);
      this->edit->Move(15, 22);
      this->edit->maximum = MaxLength();
      this->edit->Background(232, 232, 232);
      this->edit->SetText("");
      this->AddChild(this->edit);
      this->edit->SetId(492);
      g_windowMgr.SetFocus(this->edit);
      this->edit->SelectAll();

      {
        const std::string prefix("유저인터페이스\\");
        const int x = this->geometry.width - 55;
        const int y = this->geometry.height - 32;
        auto* button = new UIBitmapButton();
        button->SetBitmap((prefix + "btn_ok" + ".bmp").c_str(), 0, 0);
        button->SetBitmap((prefix + "btn_ok_a" + ".bmp").c_str(), 1, 0);
        button->SetBitmap((prefix + "btn_ok_b" + ".bmp").c_str(), 2, 0);
        button->SetSize(button->BitmapWidth(), button->BitmapHeight());
        button->Move(x, y);
        button->SetId(184);
        this->AddChild(button);
      }
      this->npcId = -1;
      this->m_message0 = 184;
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  return host->Replace(ro::Address(&UINpcTextEditDialogWnd::OnCreate), ro::Address(&NpcTextEditDialogBig::OnCreate),
                       "ResizeNpcBox");
}
