#include "ResizeDX7.h"

#include "Client/Application/ApplicationWindow.h"
#include "Render/DX7/DeviceOwnerDX7.h"
#include "Render/DX7/RenderSystemDX7.h"
#include "Render/Textures/TextureCache.h"

namespace {
  template <typename T>
  void Release(T*& object) {
    if (object) {
      object->Release();
      object = nullptr;
    }
  }

  // CreateDepth (inlined into DeviceOwnerDX7::CreateDevice) for the new render target.
  HRESULT CreateDepth(DeviceOwnerDX7& owner) {
    if (owner.caps.dpcTriCaps.dwRasterCaps & D3DPRASTERCAPS_ZBUFFERLESSHSR) {
      return S_OK;
    }
    DDSURFACEDESC2 description = {};
    description.dwSize = sizeof(description);
    description.dwFlags = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT;
    description.ddsCaps.dwCaps = owner.depthMemory | DDSCAPS_ZBUFFER;
    description.dwWidth = owner.width;
    description.dwHeight = owner.height;
    description.ddpfPixelFormat = owner.depthFormat;
    HRESULT result = owner.draw->CreateSurface(&description, &owner.depthBuffer, nullptr);
    if (SUCCEEDED(result)) {
      result = owner.renderTarget->AddAttachedSurface(owner.depthBuffer);
    }
    return result;
  }
}

long ResizeDX7(int width, int height, bool fullscreen) {
  DeviceOwnerDX7* owner = g_deviceOwnerDX7;
  if (!owner || !owner->draw || !owner->device) {
    return E_FAIL;
  }

  // DeviceOwnerDX7::Close's order for the size-dependent surfaces; a full-screen back buffer is part of the primary.
  if (!owner->fullscreen) {
    Release(owner->backBuffer);
  }
  owner->backBuffer = nullptr;
  Release(owner->depthBuffer);
  Release(owner->renderTarget);
  Release(owner->primary);
  Release(owner->captureSurface);

  if (owner->fullscreen && !fullscreen) {
    owner->draw->RestoreDisplayMode();
  }
  // CreateDirectDraw's cooperative level (flag 16 is never passed, so DDSCL_FPUSETUP is always on).
  const DWORD cooperative = fullscreen ? DDSCL_FULLSCREEN | DDSCL_ALLOWREBOOT | DDSCL_EXCLUSIVE : DDSCL_NORMAL;
  HRESULT result = owner->draw->SetCooperativeLevel(hWnd, cooperative | DDSCL_FPUSETUP | DDSCL_MULTITHREADED);
  if (FAILED(result)) {
    return result;
  }
  owner->fullscreen = fullscreen ? 1 : 0;

  // CRenderSystemDX7::Initialize's mode and flags (1: full screen, 2: back buffer, 4: hardware).
  DDSURFACEDESC2 mode = {};
  mode.dwSize = sizeof(mode);
  mode.dwWidth = static_cast<DWORD>(width);
  mode.dwHeight = static_cast<DWORD>(height);
  mode.ddpfPixelFormat.dwRGBBitCount = static_cast<DWORD>(g_configuredBitsPerPixel);
  result = owner->CreateSurfaces(&mode, fullscreen ? 7 : 6);
  if (SUCCEEDED(result)) {
    result = owner->device->SetRenderTarget(owner->renderTarget, 0);
  }
  if (SUCCEEDED(result)) {
    result = CreateDepth(*owner);
  }
  if (SUCCEEDED(result)) {
    result = owner->device->SetRenderTarget(owner->renderTarget, 0);
  }
  if (FAILED(result)) {
    return result;
  }
  D3DVIEWPORT7 viewport = {0, 0, owner->width, owner->height, 0.0f, 1.0f};
  owner->device->SetViewport(&viewport);
  // A display mode change loses the video-memory textures; the cache uploads them again.
  g_texMgr.Reload();
  return S_OK;
}
