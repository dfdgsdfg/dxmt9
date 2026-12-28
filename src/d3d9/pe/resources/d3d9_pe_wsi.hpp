#pragma once

#include "pe/abi/d3d9_pe.hpp"
#include "dxmt9/wsi_surface_protocol.hpp"

D3D9PeWsiBinding dxmt9PeAcquireWsiBinding(HWND hwnd) noexcept;
HRESULT dxmt9PeAdoptWsiBinding(D9CSwapChain* swapChain, D3D9PeWsiBinding& binding) noexcept;
HRESULT dxmt9PeAdoptDeviceWsiBinding(D9CDevice* device, D3D9PeWsiBinding& binding) noexcept;
HRESULT dxmt9PeTeardownAndReleaseWsiBinding(D9CSwapChain* swapChain,
                                            D3D9PeWsiBinding& binding) noexcept;
HRESULT dxmt9PeTeardownDeviceAndReleaseWsiBinding(D9CDevice* device,
                                                  D3D9PeWsiBinding& binding) noexcept;
void dxmt9PeFinalizeAndReleaseWsiBinding(D9CSwapChain* swapChain,
                                         D3D9PeWsiBinding& binding) noexcept;
void dxmt9PeFinalizeDeviceAndReleaseWsiBinding(D9CDevice* device,
                                               D3D9PeWsiBinding& binding) noexcept;
void dxmt9PeReleaseWsiBindingAfterQuiescence(D3D9PeWsiBinding& binding) noexcept;
void dxmt9PeReleaseWsiBindingNeverAdopted(D3D9PeWsiBinding& binding) noexcept;
bool dxmt9PeIsHeadlessHwnd(HWND hwnd) noexcept;
void dxmt9PeApplyBorderlessWindowStyle(HWND hwnd) noexcept;
void dxmt9PeApplyFullscreenWindowState(const void* ownerDevice, HWND hwnd, HMONITOR monitor,
                                       UINT width, UINT height, DWORD behaviorFlags) noexcept;
void dxmt9PeRestoreFullscreenWindowState(const void* ownerDevice, HWND hwnd,
                                         DWORD behaviorFlags) noexcept;
