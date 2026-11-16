#include "RoPlugin.h"

#include "Client/Mode/ModeMgr.h"
#include "Client/Mode/ModeMessage.h"
#include "Client/Mode/CGameMode.h"
#include "Client/Mode/CLoginMode.h"
#include "Resource/Xml/XmlNode.h"

#include <cstdlib>
#include <cstring>
#include <windows.h>

extern bool g_hideAccountList;
extern int g_loginStartMode;
extern XmlNode* g_clientInfoRoot;
extern char g_clientInfoAddressText[0x100];
extern const char* g_clientInfoAddress;
extern char g_clientInfoPortText[0x100];
extern const char* g_clientInfoPort;
extern char g_clientInfoDomainText[0x100];
extern const char* g_clientInfoDomain;
extern char g_clientInfoDisplayText[0x100];
extern const char* g_clientInfoDisplay;
extern int g_serviceFlag07;
extern int g_serviceType;

namespace {
  const RoHostApi* g_host = nullptr;

  typedef int (__thiscall *SendMsgFn)(CLoginMode* self, int event, int argument1, int argument2, int argument3, int argument4);
  SendMsgFn g_origSendMsg = nullptr;

  void ApplySelectedConnection(int connectionIndex) {
    if (g_clientInfoRoot == nullptr) return;
    XmlNode* connection = g_clientInfoRoot->FindChild("connection");
    if (connection == nullptr) return;

    for (int i = 0; i < connectionIndex; ++i) {
      connection = connection->FindSibling("connection");
      if (connection == nullptr) return;
    }

    if (XmlNode* node = connection->FindChild("address")) {
      const std::string& text = node->Text();
      strncpy_s(g_clientInfoAddressText, sizeof(g_clientInfoAddressText), text.c_str(), sizeof(g_clientInfoAddressText) - 1);
      g_clientInfoAddress = g_clientInfoAddressText;
    }
    if (XmlNode* node = connection->FindChild("port")) {
      const std::string& text = node->Text();
      strncpy_s(g_clientInfoPortText, sizeof(g_clientInfoPortText), text.c_str(), sizeof(g_clientInfoPortText) - 1);
      g_clientInfoPort = g_clientInfoPortText;
    }
    if (XmlNode* node = connection->FindChild("domain")) {
      const std::string& text = node->Text();
      strncpy_s(g_clientInfoDomainText, sizeof(g_clientInfoDomainText), text.c_str(), sizeof(g_clientInfoDomainText) - 1);
      g_clientInfoDomain = g_clientInfoDomainText;
    }
    if (XmlNode* node = connection->FindChild("display")) {
      const std::string& text = node->Text();
      strncpy_s(g_clientInfoDisplayText, sizeof(g_clientInfoDisplayText), text.c_str(), sizeof(g_clientInfoDisplayText) - 1);
      g_clientInfoDisplay = g_clientInfoDisplayText;
    }
    if (XmlNode* node = connection->FindChild("langtype")) {
      g_serviceFlag07 = std::atoi(node->Text().c_str());
      g_serviceType = g_serviceFlag07;
    }

    g_host->Log("ServerList: Selected connection %d ('%s') -> %s:%s",
                connectionIndex,
                g_clientInfoDisplay ? g_clientInfoDisplay : "(unnamed)",
                g_clientInfoAddress ? g_clientInfoAddress : "(none)",
                g_clientInfoPort ? g_clientInfoPort : "(none)");
  }

  int __fastcall HookedSendMsg(CLoginMode* self, void* /*edx*/, int event, int argument1, int argument2, int argument3, int argument4) {
    if (event == LMM_SELECTACCOUNT) { // 10019: Player selected a server from UISelectServiceWnd
      ApplySelectedConnection(argument1);
    } else if (event == LMM_CANCEL && self->cursorType == 3) {
      // If player cancels from Login Window (state 3), return to Server List (state 2)
      self->pendingCursorType = 2;
      return 0;
    }
    return g_origSendMsg(self, event, argument1, argument2, argument3, argument4);
  }

  void HookLoginModeVtable(CLoginMode* mode) {
    void** vtable = *reinterpret_cast<void***>(mode);
    if (vtable && vtable[6] != reinterpret_cast<void*>(&HookedSendMsg)) {
      if (g_origSendMsg == nullptr) {
        g_origSendMsg = reinterpret_cast<SendMsgFn>(vtable[6]);
      }
      DWORD oldProtect;
      if (VirtualProtect(&vtable[6], sizeof(void*), PAGE_READWRITE, &oldProtect)) {
        vtable[6] = reinterpret_cast<void*>(&HookedSendMsg);
        VirtualProtect(&vtable[6], sizeof(void*), oldProtect, &oldProtect);
        g_host->Log("ServerList: Hooked CLoginMode::SendMsg in vtable (%p -> %p)", g_origSendMsg, &HookedSendMsg);
      }
    }
  }

  struct ModeMgrHook : public CModeMgr {
    void RunHook(int mode, const char* name) {
      this->state = mode;
      this->nextState = mode;
      std::strcpy(this->modeName, name);
      std::strcpy(this->nextModeName, name);

      static bool isFirstLogin = true;

      while (this->running && !g_modalImmediate) {
        this->state = this->nextState;
        std::strcpy(this->modeName, this->nextModeName);

        switch (this->state) {
        case MT_LOGIN:
          g_hideAccountList = false;
          this->currentMode = new CLoginMode();
          HookLoginModeVtable(static_cast<CLoginMode*>(this->currentMode));
          if (isFirstLogin) {
            isFirstLogin = false;
            g_loginStartMode = 2; // State 2: UISelectServiceWnd (server selection list)
          }
          break;
        case MT_GAME:
          this->currentMode = new CGameMode();
          break;
        }

        this->currentMode->Initialize(this->modeName);
        this->currentMode->Run();
        this->currentMode->End();
        delete this->currentMode;
        this->currentMode = nullptr;
      }
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  constexpr const char* name = "ServerList";
  return host->Replace(ro::Address(&CModeMgr::Run), ro::Address(&ModeMgrHook::RunHook), name);
}
