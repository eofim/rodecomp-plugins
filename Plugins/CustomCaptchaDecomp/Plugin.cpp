// Customize captcha decompression size (WARP: CustomCaptchaDecomp).
//
// A captcha image arrives zlib-compressed and is inflated into a fixed buffer of 0x9AB0 (39600) bytes by
// UICaptchaPreviewWnd::AddImageData and UIMacroDetectorWnd::AddImageData. An image that decompresses larger than
// that fails (uncompress returns Z_BUF_ERROR) and never shows. This plugin replaces both functions with versions
// that use a configurable buffer size (plugins\CustomCaptchaDecomp.ini, default 262144), leaving everything else
// identical.
#include "RoPlugin.h"

#include "Network/Connection/Connection.h"
#include "Resource/Bitmap/BitmapResource.h"
#include "UI/Buttons/UIBmpRadioBtn.h"     // UICaptchaImage (m_bitmap)
#include "UI/Macro/UICaptchaPreviewWnd.h"
#include "UI/Macro/UIMacroDetectorWnd.h"

#include <cstring>
#include <new>
#include <windows.h>

namespace {
  const RoHostApi* g_host;

  // zlib's uncompress is a C function and is not among the exe's exported C++ symbols, so it is reached by its
  // Ragexe.map address (0001:0074af50 _uncompress 00b4bf50). The exe is fixed-base, so this VA is stable for this
  // build; regenerate it from the map if the exe is rebuilt.
  using UncompressFn = int(*)(unsigned char* dest, unsigned long* destLen, const unsigned char* src, unsigned long srcLen);
  const UncompressFn Uncompress = reinterpret_cast<UncompressFn>(0x00B4BF50);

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

  // The configured maximum decompressed size, read once. Never below the stock 0x9AB0.
  unsigned long BufferSize() {
    static unsigned long size = 0;
    if (size == 0) {
      const char* path = ConfigPath();
      unsigned long value = path ? static_cast<unsigned long>(GetPrivateProfileIntA("CustomCaptchaDecomp", "BufferSize", 262144, path)) : 262144;
      if (value < 0x9AB0) {
        value = 0x9AB0;
      }
      size = value;
      g_host->Log("CustomCaptchaDecomp: captcha buffer %lu bytes", size);
    }
    return size;
  }

#pragma pack(push, 1)
  struct MacroDetectorImageReceivedPacket {
    std::int16_t id;
  };
#pragma pack(pop)

  struct CaptchaPreviewBig : UICaptchaPreviewWnd {
    void AddImageData(const void* data, int size) {
      memcpy_s(this->m_imageData + this->m_imageReceived, 0x400, data, size);
      this->m_imageReceived += size;

      if (this->m_imageSize == this->m_imageReceived && this->m_imageData && this->m_imageReceived) {
        const unsigned long capacity = BufferSize();
        unsigned long length = capacity;
        unsigned char* image = new (std::nothrow) unsigned char[capacity];
        if (image) {
          Uncompress(image, &length, this->m_imageData, this->m_imageReceived);
          this->m_image->m_bitmap.DecodeBitmap(image, static_cast<int>(length), false);
          delete[] image;
        }
        this->Show(1);
      }
    }
  };

  struct MacroDetectorBig : UIMacroDetectorWnd {
    void AddImageData(const void* data, int size) {
      memcpy_s(this->m_imageData + this->m_imageReceived, 0x400, data, size);
      this->m_imageReceived += size;

      if (this->m_imageSize == this->m_imageReceived) {
        if (this->m_imageData && this->m_imageReceived) {
          const unsigned long capacity = BufferSize();
          unsigned long length = capacity;
          unsigned char* image = new (std::nothrow) unsigned char[capacity];
          if (image) {
            Uncompress(image, &length, this->m_imageData, this->m_imageReceived);
            this->m_image->m_bitmap.DecodeBitmap(image, static_cast<int>(length), false);
            delete[] image;
          }
          this->m_image->Invalidate();
          this->Invalidate();
        }

        MacroDetectorImageReceivedPacket packet;
        packet.id = 0xA5A;
        GetRagConnection().Send(GetRagConnection().GetPacketSize(packet.id), &packet);
      }
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  constexpr const char* name = "CustomCaptchaDecomp";
  return host->Replace(ro::Address(&UICaptchaPreviewWnd::AddImageData), ro::Address(&CaptchaPreviewBig::AddImageData), name) &&
         host->Replace(ro::Address(&UIMacroDetectorWnd::AddImageData), ro::Address(&MacroDetectorBig::AddImageData), name);
}
