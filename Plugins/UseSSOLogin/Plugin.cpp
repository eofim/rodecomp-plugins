// Use SSO Login Packet (WARP: UseSSOLogin).
//
// Forces the client to authenticate using the SSO login packet (0x825, ID_CA_SSO_LOGIN_REQ, 92 bytes)
// instead of the standard login packet (0x64, ID_CA_LOGIN, 55 bytes). Required when using a patcher/launcher
// that passes credentials via command-line token.
#include "RoPlugin.h"

#include "Network/Connection/Connection.h"
#include "Network/Packets/PacketId.h"

#include <cstring>
#include <cstdio>
#include <string>
#include <windows.h>
#include <mmsystem.h>
#include <iphlpapi.h>

namespace {
  const RoHostApi* g_host;

#pragma pack(push, 1)
  struct AccountLoginPacket {
    /* 0000 */ std::int16_t id;
    /* 0002 */ std::uint32_t version;
    /* 0006 */ char name[24];
    /* 001E */ char password[24];
    /* 0036 */ unsigned char clientType;
  };

  struct SsoLoginPacket {
    /* 0000 */ std::int16_t id;
    /* 0002 */ std::uint16_t packetLength;
    /* 0004 */ std::uint32_t version;
    /* 0008 */ unsigned char clientType;
    /* 0009 */ char name[24];
    /* 0021 */ char password[27];
    /* 003C */ char mac[17];
    /* 004D */ char ip[15];
  };
#pragma pack(pop)

  static_assert(sizeof(AccountLoginPacket) == 55, "AccountLoginPacket size mismatch");
  static_assert(sizeof(SsoLoginPacket) == 92, "SsoLoginPacket size mismatch");

  std::string QueryMacAddress() {
    ULONG size = 0;
    if (GetAdaptersInfo(nullptr, &size) == ERROR_BUFFER_OVERFLOW) {
      IP_ADAPTER_INFO* adapter = reinterpret_cast<IP_ADAPTER_INFO*>(new (std::nothrow) char[size]);
      if (adapter) {
        std::memset(adapter, 0, size);
        if (GetAdaptersInfo(adapter, &size) == NO_ERROR) {
          char text[32] = {};
          std::snprintf(text, sizeof(text), "%02X-%02X-%02X-%02X-%02X-%02X",
                        adapter->Address[0], adapter->Address[1], adapter->Address[2],
                        adapter->Address[3], adapter->Address[4], adapter->Address[5]);
          delete[] reinterpret_cast<char*>(adapter);
          return text;
        }
        delete[] reinterpret_cast<char*>(adapter);
      }
    }
    return "00-00-00-00-00-00";
  }

  struct ConnectionSsoHook : public CConnection {
    void SendHook(int bytes, const void* data) {
      timeGetTime();
      if (this->m_socket == INVALID_SOCKET) {
        return;
      }

      if (bytes == sizeof(AccountLoginPacket)) {
        const auto* login = reinterpret_cast<const AccountLoginPacket*>(data);
        if (login->id == ID_CA_LOGIN) {
          SsoLoginPacket sso;
          std::memset(&sso, 0, sizeof(sso));
          sso.id = ID_CA_SSO_LOGIN_REQ; // 0x825
          sso.packetLength = sizeof(SsoLoginPacket); // 92
          sso.version = login->version;
          sso.clientType = login->clientType;
          std::memcpy(sso.name, login->name, sizeof(sso.name));
          std::memcpy(sso.password, login->password, sizeof(login->password));

          std::string mac = QueryMacAddress();
          std::strncpy(sso.mac, mac.c_str(), sizeof(sso.mac) - 1);
          std::strncpy(sso.ip, "0.0.0.0", sizeof(sso.ip) - 1);

          this->m_output.InsertData(sizeof(sso), &sso);
          this->Flush();
          return;
        }
      }

      this->m_output.InsertData(bytes, data);
      this->Flush();
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  constexpr const char* name = "UseSSOLogin";
  return host->Replace(ro::Address(&CConnection::Send), ro::Address(&ConnectionSsoHook::SendHook), name);
}
