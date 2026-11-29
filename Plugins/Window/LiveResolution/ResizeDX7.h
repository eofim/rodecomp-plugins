#ifndef RAGEXE_PLUGIN_LIVERESOLUTION_RESIZEDX7_H
#define RAGEXE_PLUGIN_LIVERESOLUTION_RESIZEDX7_H

// The DirectX 7 resize lives in its own file: d3d.h (DirectX 7) and d3d9.h cannot share a translation unit.
// Resizes the game's DirectDraw device (g_deviceOwnerDX7) to width x height, in full screen or not; S_OK or the failure.
long ResizeDX7(int width, int height, bool fullscreen);

#endif
