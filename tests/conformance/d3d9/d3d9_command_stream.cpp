// Project-authored public D3D9 command stream oracle. No timing measurements.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

#define REQUIRE(expression)                               \
  do {                                                    \
    if (!(expression)) {                                  \
      std::printf("FAIL:%u %s\n", __LINE__, #expression); \
      return false;                                       \
    }                                                     \
  } while (false)
#define OK(expression)                                                                         \
  do {                                                                                         \
    const HRESULT result = (expression);                                                       \
    if (result != D3D_OK) {                                                                    \
      std::printf("FAIL:%u %s hr=%08lx\n", __LINE__, #expression, static_cast<DWORD>(result)); \
      return false;                                                                            \
    }                                                                                          \
  } while (false)

template <typename T>
struct Com {
  T* ptr = nullptr;
  Com() = default;
  Com(const Com&) = delete;
  Com& operator=(const Com&) = delete;
  ~Com() {
    if (ptr) ptr->Release();
  }
  T* operator->() const { return ptr; }
};

constexpr DWORD kFvf = D3DFVF_XYZRHW | D3DFVF_DIFFUSE;
constexpr DWORD kRed = 0xffff0000, kGreen = 0xff00ff00, kBlue = 0xff0000ff;
constexpr UINT kSize = 16;
struct Vertex {
  float x, y, z, rhw;
  DWORD color;
};
static_assert(sizeof(Vertex) == 20);

auto triangle(DWORD color) {
  return std::array<Vertex, 3>{
      {{-1, -1, 0.5f, 1, color}, {65, -1, 0.5f, 1, color}, {-1, 65, 0.5f, 1, color}}};
}

template <typename T, typename V>
bool writeBuffer(T* buffer, const V& bytes, DWORD flags, UINT offset = 0) {
  void* data = nullptr;
  OK(buffer->Lock(offset, sizeof(bytes), &data, flags));
  REQUIRE(data);
  std::memcpy(data, &bytes, sizeof(bytes));
  OK(buffer->Unlock());
  return true;
}

bool runCommandStream(IDirect3DDevice9* device) {
  Com<IDirect3DSurface9> original, target, readback;
  Com<IDirect3DVertexBuffer9> vb, dynamicVb;
  Com<IDirect3DIndexBuffer9> ib, dynamicIb;
  Com<IDirect3DPixelShader9> high, low;
  Com<IDirect3DStateBlock9> selectLow, upBlock;
  OK(device->GetRenderTarget(0, &original.ptr));
  OK(device->CreateRenderTarget(kSize, kSize, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE,
                                &target.ptr, nullptr));
  OK(device->CreateOffscreenPlainSurface(kSize, kSize, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM,
                                         &readback.ptr, nullptr));
  OK(device->SetRenderTarget(0, target.ptr));
  OK(device->SetFVF(kFvf));
  OK(device->SetRenderState(D3DRS_LIGHTING, FALSE));
  OK(device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
  OK(device->SetRenderState(D3DRS_ZENABLE, FALSE));
  OK(device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
  OK(device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE));
  OK(device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1));
  OK(device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE));

  auto pixels = [&](const char* name, auto expected) {
    OK(device->GetRenderTargetData(target.ptr, readback.ptr));
    D3DLOCKED_RECT lock{};
    OK(readback->LockRect(&lock, nullptr, D3DLOCK_READONLY));
    unsigned mismatches = 0;
    for (UINT y = 0; y < kSize; ++y) {
      for (UINT x = 0; x < kSize; ++x) {
        DWORD pixel;
        std::memcpy(&pixel, static_cast<const char*>(lock.pBits) + y * lock.Pitch + x * 4, 4);
        if (pixel != expected(x, y) && !mismatches++) {
          std::printf("FAIL:%s (%u,%u) actual=%08lx expected=%08lx\n", name, x, y, pixel,
                      expected(x, y));
        }
      }
    }
    OK(readback->UnlockRect());
    std::printf("COMMAND_PIXELS:%s mismatches=%u\n", name, mismatches);
    return mismatches == 0;
  };
  auto bindings = [&](IDirect3DVertexBuffer9* stream, IDirect3DIndexBuffer9* indices) {
    Com<IDirect3DVertexBuffer9> actualStream;
    Com<IDirect3DIndexBuffer9> actualIndices;
    UINT offset = ~0u, stride = ~0u;
    OK(device->GetStreamSource(0, &actualStream.ptr, &offset, &stride));
    OK(device->GetIndices(&actualIndices.ptr));
    REQUIRE(actualStream.ptr == stream && actualIndices.ptr == indices);
    REQUIRE(!offset && stride == (stream ? sizeof(Vertex) : 0));
    return true;
  };
  const std::array<WORD, 3> indices{0, 1, 2};
  const auto red = triangle(kRed);
  OK(device->CreateVertexBuffer(sizeof(red), D3DUSAGE_WRITEONLY, kFvf, D3DPOOL_DEFAULT, &vb.ptr,
                                nullptr));
  OK(device->CreateIndexBuffer(sizeof(indices), D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT,
                               &ib.ptr, nullptr));
  REQUIRE(writeBuffer(vb.ptr, red, 0) && writeBuffer(ib.ptr, indices, 0));
  OK(device->SetStreamSource(0, vb.ptr, 0, sizeof(Vertex)));
  OK(device->SetIndices(ib.ptr));
  auto indexed = [&]() { return device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 3, 0, 1); };
  OK(device->Present(nullptr, nullptr, nullptr, nullptr));
  // Give the consumer a chance to park. Correctness is independent of whether
  // the optional first publication is elected.
  Sleep(250);
  OK(device->BeginScene());
  for (unsigned draw = 0; draw != 1025; ++draw) {
    OK(indexed());
  }
  OK(device->EndScene());
  REQUIRE(pixels("indexed", [](UINT, UINT) { return kRed; }));

  // Two ps_3_0 shaders read disjoint banks. Only the shader is selected by the
  // StateBlock. A write to c8 must survive an intervening c64-only draw.
  const DWORD readHigh[] = {0xffff0300, 0x02000001, 0x800f0800, 0xa0e40040, 0x0000ffff};
  const DWORD readLow[] = {0xffff0300, 0x02000001, 0x800f0800, 0xa0e40008, 0x0000ffff};
  OK(device->CreatePixelShader(readHigh, &high.ptr));
  OK(device->CreatePixelShader(readLow, &low.ptr));
  OK(device->SetPixelShader(high.ptr));
  OK(device->BeginStateBlock());
  OK(device->SetPixelShader(low.ptr));
  OK(device->EndStateBlock(&selectLow.ptr));
  const float green[] = {0, 1, 0, 1}, blue[] = {0, 0, 1, 1};
  OK(device->SetPixelShaderConstantF(64, green, 1));
  // A write made before the first programmable vertex shader must survive readback.
  OK(device->SetVertexShaderConstantF(200, blue, 1));
  OK(device->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE));
  OK(device->BeginScene());
  for (LONG column = 0; column < 4; ++column) {
    const RECT rect{4 * column, 0, 4 * column + 4, kSize};
    OK(device->SetScissorRect(&rect));
    if (column == 0 || column == 2) {
      OK(device->SetPixelShader(high.ptr));
      OK(device->SetPixelShaderConstantF(8, column ? green : blue, 1));
    } else {
      OK(selectLow->Apply());
    }
    OK(indexed());
  }
  OK(device->EndScene());
  REQUIRE(pixels("constants", [](UINT x, UINT) { return x >= 4 && x < 8 ? kBlue : kGreen; }));

  // vs_3_0 passes through position and selects COLOR0 from c[1 + int(c0.x)].
  // Change only the address after the dense snapshot. A -> B -> A also
  // requires restoring the interpolated-color pipeline after reading PS c64.
  const DWORD relative[] = {0xfffe0300, 0x0200001f, 0x80000000, 0x900f0000, 0x0200001f, 0x80000000,
                            0xe00f0000, 0x0200001f, 0x8000000a, 0xe00f0001, 0x02000001, 0xe00f0000,
                            0x90e40000, 0x0200002e, 0xb0010000, 0xa0000000, 0x03000001, 0xe00f0001,
                            0xa0e42001, 0xb0000000, 0x0000ffff};
  const DWORD color[] = {0xffff0300, 0x0200001f, 0x8000000a, 0x900f0000,
                         0x02000001, 0x800f0800, 0x90e40000, 0x0000ffff};
  Com<IDirect3DVertexShader9> indexedVs;
  Com<IDirect3DPixelShader9> colorPs;
  OK(device->CreateVertexShader(relative, &indexedVs.ptr));
  OK(device->CreatePixelShader(color, &colorPs.ptr));
  OK(device->SetVertexShader(indexedVs.ptr));
  OK(device->SetFVF(D3DFVF_XYZ));
  // Keep every sample strictly inside the triangle after the D3D9 half-pixel fixup.
  const float clip[] = {-2, -2, 0.5f, 5, -2, 0.5f, -2, 5, 0.5f};
  const float redConstant[] = {1, 0, 0, 1};
  const RECT fullRect{0, 0, kSize, kSize};
  OK(device->SetScissorRect(&fullRect));
  OK(device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000, 1.0f, 0));
  OK(device->SetVertexShaderConstantF(6, redConstant, 1));
  // Force a wide pending interval independent of the preceding readback cut.
  OK(device->SetVertexShaderConstantF(40, green, 1));
  OK(device->BeginScene());
  for (LONG column = 0; column < 4; ++column) {
    const RECT rect{4 * column, 0, 4 * column + 4, kSize};
    const float address[] = {column % 2 ? 199.0f : 5.0f, 0, 0, 0};
    OK(device->SetScissorRect(&rect));
    OK(device->SetPixelShader(column == 1 ? high.ptr : colorPs.ptr));
    OK(device->SetVertexShaderConstantF(0, address, 1));
    OK(device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, clip, 3 * sizeof(float)));
  }
  OK(device->EndScene());
  REQUIRE(pixels("indexed-constants", [](UINT x, UINT) {
    constexpr std::array<DWORD, 4> columns{kRed, kGreen, kRed, kBlue};
    return columns[x / 4];
  }));
  OK(device->SetVertexShader(nullptr));
  OK(device->SetPixelShader(nullptr));
  OK(device->SetFVF(kFvf));
  OK(device->SetStreamSource(0, vb.ptr, 0, sizeof(Vertex)));

  // A different complete backing for each stripe, then an append into a
  // disjoint range. Both buffers are smaller than the old 256-byte cutoff.
  constexpr DWORD usage = D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY;
  OK(device->CreateVertexBuffer(2 * sizeof(red), usage, kFvf, D3DPOOL_DEFAULT, &dynamicVb.ptr,
                                nullptr));
  OK(device->CreateIndexBuffer(sizeof(indices), usage, D3DFMT_INDEX16, D3DPOOL_DEFAULT,
                               &dynamicIb.ptr, nullptr));
  OK(device->SetStreamSource(0, dynamicVb.ptr, 0, sizeof(Vertex)));
  OK(device->SetIndices(dynamicIb.ptr));
  OK(device->BeginScene());
  for (LONG i = 0; i < 32; ++i) {
    const LONG x = i % 16, y = (i / 16) * 8;
    const RECT rect{x, y, x + 1, y + 8};
    OK(device->SetScissorRect(&rect));
    const auto color = triangle((i & 1) ? kBlue : kGreen);
    REQUIRE(writeBuffer(dynamicVb.ptr, red, D3DLOCK_DISCARD));
    REQUIRE(writeBuffer(dynamicIb.ptr, indices, D3DLOCK_DISCARD));
    OK(indexed());
    REQUIRE(writeBuffer(dynamicVb.ptr, color, D3DLOCK_NOOVERWRITE, sizeof(red)));
    OK(device->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 3, 0, 3, 0, 1));
  }
  OK(device->EndScene());
  REQUIRE(pixels("slabs", [](UINT x, UINT) { return (x & 1u) ? kBlue : kGreen; }));
  OK(device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE));

  // Overwrite the caller's arrays immediately, before any chunk publication.
  // The implicit unbind is visible to getters but cannot enter a StateBlock.
  OK(device->SetStreamSource(0, vb.ptr, 0, sizeof(Vertex)));
  OK(device->SetIndices(ib.ptr));
  auto up = triangle(kBlue);
  OK(device->BeginScene());
  OK(device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, up.data(), sizeof(Vertex)));
  up = red;
  REQUIRE(bindings(nullptr, ib.ptr));
  OK(device->EndScene());
  REQUIRE(pixels("up", [](UINT, UINT) { return kBlue; }));
  OK(device->SetStreamSource(0, vb.ptr, 0, sizeof(Vertex)));
  std::array<Vertex, 4> four{};
  const auto greenTriangle = triangle(kGreen);
  std::memcpy(four.data() + 1, greenTriangle.data(), sizeof(greenTriangle));
  WORD shifted[] = {1, 2, 3};
  OK(device->BeginScene());
  OK(device->BeginStateBlock());
  OK(device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 1, 3, 1, shifted, D3DFMT_INDEX16,
                                    four.data(), sizeof(Vertex)));
  four.fill({});
  shifted[1] = shifted[2] = 0;
  OK(device->EndStateBlock(&upBlock.ptr));
  REQUIRE(bindings(nullptr, nullptr));
  OK(device->EndScene());
  REQUIRE(pixels("indexed-up", [](UINT, UINT) { return kGreen; }));
  OK(device->SetStreamSource(0, vb.ptr, 0, sizeof(Vertex)));
  OK(device->SetIndices(ib.ptr));
  OK(upBlock->Apply());
  REQUIRE(bindings(vb.ptr, ib.ptr));
  OK(device->BeginScene());
  OK(indexed());
  OK(device->EndScene());
  REQUIRE(pixels("rebound", [](UINT, UINT) { return kRed; }));

  // The 8 MiB shared arena cannot hold this sequence before drain. The final
  // draws must remain valid through inline fallback and the next ring wrap.
  std::array<Vertex, 4096> large{};
  OK(device->BeginScene());
  for (unsigned draw = 0; draw < 107; ++draw) {
    const auto color = triangle(draw == 106 ? kBlue : kRed);
    std::memcpy(large.data(), color.data(), sizeof(color));
    OK(device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, large.size(), 1, indices.data(),
                                      D3DFMT_INDEX16, large.data(), sizeof(Vertex)));
    std::memcpy(large.data(), greenTriangle.data(), sizeof(greenTriangle));
  }
  OK(device->EndScene());
  REQUIRE(pixels("inline-pressure", [](UINT, UINT) { return kBlue; }));
  OK(device->BeginScene());
  OK(device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, large.size(), 1, indices.data(),
                                    D3DFMT_INDEX16, large.data(), sizeof(Vertex)));
  OK(device->EndScene());
  REQUIRE(pixels("wrapped", [](UINT, UINT) { return kGreen; }));
  OK(device->SetRenderTarget(0, original.ptr));
  return true;
}
}  // namespace

int main() {
  HWND window = CreateWindowA("static", "dxmt9 command stream", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64,
                              nullptr, nullptr, nullptr, nullptr);
  Com<IDirect3D9> d3d;
  d3d.ptr = Direct3DCreate9(D3D_SDK_VERSION);
  D3DPRESENT_PARAMETERS pp{};
  pp.BackBufferWidth = pp.BackBufferHeight = 64;
  pp.BackBufferFormat = D3DFMT_A8R8G8B8;
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.hDeviceWindow = window;
  pp.Windowed = TRUE;
  pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
  IDirect3DDevice9* device = nullptr;
  if (!window || !d3d.ptr ||
      FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp,
                               &device))) {
    std::printf("SKIP:runCommandStream: device unavailable\n");
    if (window) DestroyWindow(window);
    return 77;
  }
  // Reset detaches the device-owned render target after caller refs are gone.
  const bool pass = runCommandStream(device) && device->Reset(&pp) == D3D_OK;
  const ULONG refs = device->Release();
  DestroyWindow(window);
  std::printf("COMMAND_STREAM:pass=%d refs=%lu\n", pass, refs);
  return pass && refs == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
