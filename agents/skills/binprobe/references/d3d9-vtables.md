# D3D9 COM Vtable Offsets and Common Enum Constants

Verified against `/Users/dididi/opt/llvm-mingw/generic-w64-mingw32/include/d3d9.h`.
Byte offsets are `slot * 4` on 32-bit x86 and `slot * 8` on 64-bit x64.
For quick CLI lookup use `probe_pe_d3d9.py decode-slot <offset>`.

## `IDirect3D9` / `IDirect3D9Ex`

| Slot | x86 | x64 | Method |
|---:|---:|---:|---|
| 0–2 | `0x000–0x008` | `0x000–0x010` | `QueryInterface`, `AddRef`, `Release` |
| 4 | `0x010` | `0x020` | `GetAdapterCount` |
| 5 | `0x014` | `0x028` | `GetAdapterIdentifier` |
| 6–8 | `0x018–0x020` | `0x030–0x040` | `GetAdapterModeCount`, `EnumAdapterModes`, `GetAdapterDisplayMode` |
| 9 | `0x024` | `0x048` | `CheckDeviceType` |
| 10 | `0x028` | `0x050` | `CheckDeviceFormat` |
| 11 | `0x02c` | `0x058` | `CheckDeviceMultiSampleType` |
| 12 | `0x030` | `0x060` | `CheckDepthStencilMatch` |
| 13 | `0x034` | `0x068` | `CheckDeviceFormatConversion` |
| 14 | `0x038` | `0x070` | `GetDeviceCaps` |
| 16 | `0x040` | `0x080` | `CreateDevice` |
| 20–21 | `0x050–0x054` | `0x0a0–0x0a8` | `CreateDeviceEx`, `GetAdapterLUID` (`IDirect3D9Ex`) |

## High-Value `IDirect3DDevice9` Slots

| Slot | x86 | x64 | Method |
|---:|---:|---:|---|
| 3 | `0x00c` | `0x018` | `TestCooperativeLevel` |
| 7 | `0x01c` | `0x038` | `GetDeviceCaps` |
| 16–18 | `0x040–0x048` | `0x080–0x090` | `Reset`, `Present`, `GetBackBuffer` |
| 23–25 | `0x05c–0x064` | `0x0b8–0x0c8` | `CreateTexture`, `CreateVolumeTexture`, `CreateCubeTexture` |
| 26–27 | `0x068–0x06c` | `0x0d0–0x0d8` | `CreateVertexBuffer`, `CreateIndexBuffer` |
| 28–29 | `0x070–0x074` | `0x0e0–0x0e8` | `CreateRenderTarget`, `CreateDepthStencilSurface` |
| 30–36 | `0x078–0x090` | `0x0f0–0x120` | `UpdateSurface`, `UpdateTexture`, `GetRenderTargetData`, `GetFrontBufferData`, `StretchRect`, `ColorFill`, `CreateOffscreenPlainSurface` |
| 37–40 | `0x094–0x0a0` | `0x128–0x140` | `SetRenderTarget`, `GetRenderTarget`, `SetDepthStencilSurface`, `GetDepthStencilSurface` |
| 41–43 | `0x0a4–0x0ac` | `0x148–0x158` | `BeginScene`, `EndScene`, `Clear` |
| 44–46 | `0x0b0–0x0b8` | `0x160–0x170` | `SetTransform`, `GetTransform`, `MultiplyTransform` |
| 47–48 | `0x0bc–0x0c0` | `0x178–0x180` | `SetViewport`, `GetViewport` |
| 49–56 | `0x0c4–0x0e0` | `0x188–0x1c0` | `SetMaterial`..`GetClipPlane` |
| 57–58 | `0x0e4–0x0e8` | `0x1c8–0x1d0` | `SetRenderState`, `GetRenderState` |
| 59–61 | `0x0ec–0x0f4` | `0x1d8–0x1e8` | `CreateStateBlock`, `BeginStateBlock`, `EndStateBlock` |
| 64–65 | `0x100–0x104` | `0x200–0x208` | `GetTexture`, `SetTexture` |
| 66–67 | `0x108–0x10c` | `0x210–0x218` | `GetTextureStageState`, `SetTextureStageState` |
| 68–69 | `0x110–0x114` | `0x220–0x228` | `GetSamplerState`, `SetSamplerState` |
| 75–76 | `0x12c–0x130` | `0x258–0x260` | `SetScissorRect`, `GetScissorRect` |
| 81–85 | `0x144–0x154` | `0x288–0x2a8` | `DrawPrimitive`, `DrawIndexedPrimitive`, `DrawPrimitiveUP`, `DrawIndexedPrimitiveUP`, `ProcessVertices` |
| 86–90 | `0x158–0x168` | `0x2b0–0x2d0` | `CreateVertexDeclaration`, `SetVertexDeclaration`, `GetVertexDeclaration`, `SetFVF`, `GetFVF` |
| 91–93 | `0x16c–0x174` | `0x2d8–0x2e8` | `CreateVertexShader`, `SetVertexShader`, `GetVertexShader` |
| 94–99 | `0x178–0x18c` | `0x2f0–0x318` | `Set/GetVertexShaderConstant{F,I,B}` |
| 100–105 | `0x190–0x1a4` | `0x320–0x348` | `Set/GetStreamSource`, `Set/GetStreamSourceFreq`, `Set/GetIndices` |
| 106–108 | `0x1a8–0x1b0` | `0x350–0x360` | `CreatePixelShader`, `SetPixelShader`, `GetPixelShader` |
| 109–114 | `0x1b4–0x1c8` | `0x368–0x390` | `Set/GetPixelShaderConstant{F,I,B}` |
| 118 | `0x1d8` | `0x3b0` | `CreateQuery` |

## Resource, Query, and StateBlock Slots

- **`IDirect3DVertexBuffer9` / `IDirect3DIndexBuffer9`**: slot 11 (`+0x2c`/`+0x58`) `Lock`, slot 12 (`+0x30`/`+0x60`) `Unlock`, slot 13 (`+0x34`/`+0x68`) `GetDesc`.
- **`IDirect3DTexture9`**: slot 17 (`+0x44`/`+0x88`) `GetLevelDesc`, slot 18 (`+0x48`/`+0x90`) `GetSurfaceLevel`, slot 19 (`+0x4c`/`+0x98`) `LockRect`, slot 20 (`+0x50`/`+0xa0`) `UnlockRect`.
- **`IDirect3DSurface9`**: slot 12 (`+0x30`/`+0x60`) `GetDesc`, slot 13 (`+0x34`/`+0x68`) `LockRect`, slot 14 (`+0x38`/`+0x70`) `UnlockRect`.
- **`IDirect3DQuery9`**: slot 6 (`+0x18`/`+0x30`) `Issue`, slot 7 (`+0x1c`/`+0x38`) `GetData`.
- **`IDirect3DStateBlock9`**: slot 4 (`+0x10`/`+0x20`) `Capture`, slot 5 (`+0x14`/`+0x28`) `Apply`.

## Key D3D9 Enum Values Seen in Disassembly

- **`D3DTRANSFORMSTATETYPE`**: `VIEW=2`, `PROJECTION=3`, `TEXTURE0..7=16..23`, `WORLD=256`, `WORLD1..255=257..511`.
  *(Watch out: `DirectEncodeState::transforms` uses raw `D3DTRANSFORMSTATETYPE`, whereas `core::XFORM_*` in `core_constants.hpp` are compact indices.)*
- **`D3DPRIMITIVETYPE`**: `POINTLIST=1`, `LINELIST=2`, `LINESTRIP=3`, `TRIANGLELIST=4`, `TRIANGLESTRIP=5`, `TRIANGLEFAN=6`.
- **`D3DCULL`**: `NONE=1`, `CW=2`, `CCW=3`.
- **`D3DFVF` common bits**: `XYZ=0x002`, `XYZRHW=0x004`, `NORMAL=0x010`, `DIFFUSE=0x040`, `SPECULAR=0x080`, `TEX1=0x100`, `TEX2=0x200` (e.g. `0x142 = XYZ|DIFFUSE|TEX1`, `0x144 = XYZRHW|DIFFUSE|TEX1`).
- **`D3DQUERYTYPE`**: `EVENT=8`, `OCCLUSION=9`, `TIMESTAMP=10`, `TIMESTAMPDISJOINT=11`, `TIMESTAMPFREQ=12`.
- **Vendor / Depth / Driver-hack FourCCs**: `DF24`, `DF16`, `INTZ`, `RAWZ`, `ATOC`, `RESZ`, `NULL`, `NVDB`, `GET4`, `GET1`, `R2VB`, `SSAA`, `NVCS`.
