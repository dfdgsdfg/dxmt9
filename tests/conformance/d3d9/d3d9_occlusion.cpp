// Project-authored public PE oracle: exact visibility, query reuse, and pixels.
// Run explicitly with the real visibility provider; conservative fallback is
// an intentional negative control, not an alternative passing implementation.
#include "d3d9_query_submission_fixture.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <thread>

namespace {
int failures = 0;
void check(bool value, int line, const char* expression) {
  if (!value) {
    std::printf("FAIL:%d: %s\n", line, expression);
    ++failures;
  }
}
#define CHECK(x) check(!!(x), __LINE__, #x)
#define OK(x) CHECK((x) == D3D_OK)

template <typename T>
struct Com {
  T* ptr = nullptr;
  ~Com() {
    if (ptr) ptr->Release();
  }
  T* operator->() const { return ptr; }
};

bool read_visibility(IDirect3DQuery9* query, bool expectHint, DWORD& samples, unsigned& pending) {
  const DWORD start = GetTickCount();
  do {
    DWORD data[] = {0xdeadbeefu, 0xbaadf00du};
    const HRESULT hr = query->GetData(data, sizeof(DWORD), expectHint ? 0 : D3DGETDATA_FLUSH);
    CHECK(data[1] == 0xbaadf00du);
    if (hr != S_FALSE) {
      CHECK(hr == S_OK);
      samples = data[0];
      return hr == S_OK;
    }
    CHECK(data[0] == 0xdeadbeefu);
    ++pending;
    Sleep(1);
  } while (GetTickCount() - start < 10000);
  CHECK(false && "visibility result timed out");
  return false;
}

void occlusion_query_draw_pixels(IDirect3DDevice9* device, bool edge) {
  Com<IDirect3DSurface9> target, depth, readback, scaled, scaledReadback;
  Com<IDirect3DQuery9> query;
  OK(device->CreateRenderTarget(16, 16, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &target.ptr,
                                nullptr));
  OK(device->CreateDepthStencilSurface(16, 16, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, FALSE,
                                       &depth.ptr, nullptr));
  OK(device->CreateOffscreenPlainSurface(16, 16, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &readback.ptr,
                                         nullptr));
  OK(device->CreateRenderTarget(8, 8, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &scaled.ptr,
                                nullptr));
  OK(device->CreateOffscreenPlainSurface(8, 8, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM,
                                         &scaledReadback.ptr, nullptr));
  OK(device->CreateQuery(D3DQUERYTYPE_OCCLUSION, &query.ptr));
  if (!target.ptr || !depth.ptr || !readback.ptr || !query.ptr || !scaled.ptr ||
      !scaledReadback.ptr)
    return;
  OK(device->SetRenderTarget(0, target.ptr));
  OK(device->SetDepthStencilSurface(depth.ptr));
  D3DVIEWPORT9 viewport{0, 0, 16, 16, 0, 1};
  OK(device->SetViewport(&viewport));
  OK(device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
  OK(device->SetRenderState(D3DRS_LIGHTING, FALSE));
  OK(device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE));
  OK(device->SetRenderState(D3DRS_ZENABLE, TRUE));
  OK(device->SetRenderState(D3DRS_ZWRITEENABLE, TRUE));
  OK(device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESS));
  OK(device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE));
  OK(device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1));
  OK(device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE));
  OK(device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1));
  OK(device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE));
  OK(device->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1, 0));

  auto draw = [&](float z, DWORD color) {
    struct Vertex {
      float x, y, z, rhw;
      DWORD color;
    };
    // Overscan the viewport to separate visibility from half-pixel edge rules.
    const float lo = edge ? -0.5f : -1.0f;
    const float hi = edge ? 15.5f : 17.0f;
    const Vertex vertices[] = {
        {lo, lo, z, 1, color}, {hi, lo, z, 1, color}, {lo, hi, z, 1, color}, {hi, hi, z, 1, color}};
    OK(device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, vertices, sizeof(Vertex)));
  };
  auto softwareDraw = [&](bool indexed) {
    // XYZ forces the CPU transform path. The triangle is fully depth-hidden.
    struct Vertex {
      float x, y, z;
      DWORD color;
    };
    const Vertex vertices[] = {
        {-0.5f, 0.5f, 0.9f, 0xffff0000u},
        {0.5f, 0.5f, 0.9f, 0xffff0000u},
        {-0.5f, -0.5f, 0.9f, 0xffff0000u},
    };
    OK(device->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE));
    OK(device->SetSoftwareVertexProcessing(TRUE));
    CHECK(device->GetSoftwareVertexProcessing());
    if (indexed) {
      const WORD indices[] = {0, 1, 2};
      OK(device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, 3, 1, indices, D3DFMT_INDEX16,
                                        vertices, sizeof(Vertex)));
    } else {
      OK(device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, vertices, sizeof(Vertex)));
    }
  };
  auto pixels = [&](IDirect3DSurface9* src, IDirect3DSurface9* dst, unsigned extent, DWORD expected,
                    std::optional<DWORD> right = std::nullopt) {
    OK(device->GetRenderTargetData(src, dst));
    D3DLOCKED_RECT locked{};
    const HRESULT hr = dst->LockRect(&locked, nullptr, D3DLOCK_READONLY);
    OK(hr);
    if (FAILED(hr)) return;
    unsigned mismatches = 0;
    unsigned hash = 2166136261u;
    for (unsigned y = 0; y < extent; ++y)
      for (unsigned x = 0; x < extent; ++x) {
        DWORD value;
        std::memcpy(&value, static_cast<const char*>(locked.pBits) + y * locked.Pitch + x * 4,
                    sizeof(value));
        mismatches += value != (x < extent / 2 ? expected : right.value_or(expected));
        hash = (hash ^ value) * 16777619u;
      }
    std::printf("PIXELS:extent=%u expected=%08lx mismatches=%u hash=%08x\n", extent,
                static_cast<unsigned long>(expected), mismatches, hash);
    CHECK(mismatches == 0);
    OK(dst->UnlockRect());
  };

  const auto mode = query_fixture::probe();
  const bool probe = mode != query_fixture::Probe::Off;
  if (probe) {
    // The first BEGIN on a fresh device can require a visibility buffer
    // and a new encoder. A later full clear must preserve this earlier
    // depth reload. Use a separate object to leave both training histories cold.
    Com<IDirect3DQuery9> first;
    OK(device->CreateQuery(D3DQUERYTYPE_OCCLUSION, &first.ptr));
    if (!first.ptr) return;
    const RECT left{0, 0, 8, 16};
    OK(device->BeginScene());
    OK(device->SetScissorRect(&left));
    OK(device->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE));
    draw(0.25f, 0xffff0000u);
    OK(first->Issue(D3DISSUE_BEGIN));
    OK(device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE));
    draw(0.5f, 0xff0000ffu);
    OK(first->Issue(D3DISSUE_END));
    OK(device->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1, 0));
    draw(1.0f, 0xffffffffu);
    OK(device->EndScene());
    DWORD samples = 0;
    unsigned pending = 0;
    if (!read_visibility(first.ptr, false, samples, pending)) return;
    std::printf("OCCLUSION_FIRST_BEGIN:samples=%lu expected=128\n", samples);
    CHECK(samples == 128);
    pixels(target.ptr, readback.ptr, 16, 0xffff0000u, 0xff0000ffu);

    // The same query spans three physical passes. Credit the full first
    // draw and the left half of the second even though the last is hidden.
    Com<IDirect3DQuery9> spanning;
    OK(device->CreateQuery(D3DQUERYTYPE_OCCLUSION, &spanning.ptr));
    if (!spanning.ptr) return;
    OK(device->BeginScene());
    OK(spanning->Issue(D3DISSUE_BEGIN));
    draw(0.50f, 0xff0000ffu);
    OK(device->SetRenderState(D3DRS_SRGBWRITEENABLE, TRUE));
    OK(device->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE));
    draw(0.25f, 0xff00ff00u);
    OK(device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE));
    OK(device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE));
    draw(0.75f, 0xffffffffu);
    OK(spanning->Issue(D3DISSUE_END));
    OK(device->EndScene());
    if (!read_visibility(spanning.ptr, false, samples, pending)) return;
    std::printf("OCCLUSION_MULTIPASS:samples=%lu expected=384\n", samples);
    CHECK(samples == 384);
    pixels(target.ptr, readback.ptr, 16, 0xff00ff00u, 0xff0000ffu);
    OK(device->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000u, 1, 0));
  }

  // A predecessor outside BEGIN must retain depth/color across the query cut.
  OK(device->BeginScene());
  draw(0.5f, 0xff00ff00u);
  OK(device->EndScene());
  const char* maxRecords = std::getenv("DXMT9_PE_CHUNK_MAX_RECORDS");
  const bool capacityPost = probe && maxRecords && std::strcmp(maxRecords, "16") == 0;
  Com<IDirect3DQuery9> other;
  if (probe) {
    OK(device->CreateQuery(D3DQUERYTYPE_OCCLUSION, &other.ptr));
    if (!other.ptr) return;
  }
  // Train A, consume the one hint, then train B while the budget is
  // exhausted. Present rearms the budget. B sees one old stall at issue 6
  // and none at issue 7 after two clean non-FLUSH completions.
  const float depths[] = {0.25f, 0.75f, 0.125f, 0.75f, 0.75f, 0.0625f, 0.75f, 0.03125f};
  const DWORD colors[] = {0xff00ff00u, 0xffff0000u, 0xff0000ffu, 0xffff0000u,
                          0xffff0000u, 0xffffff00u, 0xffff0000u, 0xff00ffffu};
  const DWORD expectedCounts[] = {256, 0, 256, 0, 0, 256, 0, 256};
  DWORD expected = 0xff00ff00u;
  for (unsigned issue = 0; issue < (probe ? 8u : 3u); ++issue) {
    if (capacityPost && issue == 5) {
      // The last readback emptied the writer. Make Present the sixteenth
      // record so it settles inside appendRecord. Its budget must be usable
      // by B now, before any later writer is published.
      for (unsigned i = 0; i < 15; ++i)
        OK(device->Clear(0, nullptr, D3DCLEAR_TARGET, expected, 1, 0));
    }
    if (issue >= 5) OK(device->Present(nullptr, nullptr, nullptr, nullptr));
    auto* current = issue < 3 ? query.ptr : other.ptr;
    const bool expectHint = probe && (issue == 1 || issue == 5 || issue == 6);
    OK(device->BeginScene());
    OK(current->Issue(D3DISSUE_BEGIN));
    draw(depths[issue], colors[issue]);
    OK(current->Issue(D3DISSUE_END));
    if (!probe) OK(device->EndScene());
    if (probe && !expectHint) {
      if (issue == 4 || issue == 7) Sleep(20);
      CHECK(current->GetData(nullptr, 0, 0) == S_FALSE);
    }
    const bool software =
        mode == query_fixture::Probe::SoftwareVertexProcessing && (issue == 5 || issue == 6);
    if (expectHint) {
      CHECK(current->GetData(nullptr, 0, 0) == S_FALSE);
      if (software) {
        softwareDraw(issue == 6);
      } else {
        draw(0.9f, 0xffff0000u);  // Hidden. The next draw triggers the grouped cut.
      }
    }
    DWORD result = 0;
    unsigned pending = 0;
    if (!read_visibility(current, expectHint, result, pending)) return;
    if (software) {
      std::printf("OCCLUSION_SWVP:indexed=%d\n", issue == 6);
      OK(device->SetSoftwareVertexProcessing(FALSE));
      OK(device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE));
    }
    if (probe) {
      OK(device->EndScene());
      if (issue == 0 || issue == 3 || issue == 4 || issue == 7) CHECK(pending > 0);
      std::printf("OCCLUSION_POLICY:issue=%u no_flush=%d\n", issue, expectHint);
      if (capacityPost && issue == 5 && expectHint) std::puts("OCCLUSION_CAPACITY_POST:rearmed");
    }
    CHECK(result == expectedCounts[issue]);
    std::printf(
        "REACHED:occlusion_query_draw_pixels issue=%u samples=%lu expected=%lu pending=%u\n", issue,
        static_cast<unsigned long>(result), static_cast<unsigned long>(expectedCounts[issue]),
        pending);
    const char* delay = std::getenv("DXMT9_PERF_COMPLETION_SIGNAL_DELAY_MS");
    if (delay && std::strtoul(delay, nullptr, 10) >= 100) CHECK(pending > 0);
    DWORD repeated = 0xdeadbeefu;
    OK(current->GetData(&repeated, sizeof(repeated), 0));
    CHECK(repeated == result);
    // Nothing below may supply progress to the polling loop above.
    if (expectedCounts[issue]) expected = colors[issue];
    pixels(target.ptr, readback.ptr, 16, expected);
    for (const auto filter : {D3DTEXF_POINT, D3DTEXF_LINEAR}) {
      OK(device->StretchRect(target.ptr, nullptr, scaled.ptr, nullptr, filter));
      pixels(scaled.ptr, scaledReadback.ptr, 8, expected);
    }
  }
  if (!probe) return;

  {
    // Both queries are trained. A must stay pending through B's draw.
    // Only the next unqueried draw can submit both without a FLUSH.
    OK(device->Present(nullptr, nullptr, nullptr, nullptr));
    OK(device->BeginScene());
    OK(query->Issue(D3DISSUE_BEGIN));
    draw(0.0234375f, 0xffff00ffu);
    OK(query->Issue(D3DISSUE_END));
    if (mode == query_fixture::Probe::Multithreaded) {
      HRESULT begin = E_FAIL;
      std::thread adjacent([&] { begin = other->Issue(D3DISSUE_BEGIN); });
      CHECK(query->GetData(nullptr, 0, 0) == S_FALSE);
      adjacent.join();
      OK(begin);
      std::puts("OCCLUSION_MT:adjacent_begin");
    } else {
      CHECK(query->GetData(nullptr, 0, 0) == S_FALSE);
      OK(other->Issue(D3DISSUE_BEGIN));
    }
    draw(0.75f, 0xffff0000u);
    Sleep(20);
    CHECK(query->GetData(nullptr, 0, 0) == S_FALSE);
    OK(other->Issue(D3DISSUE_END));
    CHECK(query->GetData(nullptr, 0, 0) == S_FALSE);
    CHECK(other->GetData(nullptr, 0, 0) == S_FALSE);
    draw(0.9f, 0xffff0000u);
    DWORD first = 0, second = 0;
    unsigned pending = 0;
    if (!read_visibility(query.ptr, true, first, pending) ||
        !read_visibility(other.ptr, true, second, pending))
      return;
    CHECK(first == 256 && second == 0);
    OK(device->EndScene());
    std::printf("OCCLUSION_GROUP:first=%lu second=%lu\n", first, second);
    pixels(target.ptr, readback.ptr, 16, 0xffff00ffu);
  }

  // The inner END can cut the writer while the outer scope is still live.
  // The outer query must retain draws on both sides of the cut, including
  // the shared draw exactly once. Do not supply progress by reading pixels.
  OK(device->Present(nullptr, nullptr, nullptr, nullptr));
  OK(device->BeginScene());
  OK(query->Issue(D3DISSUE_BEGIN));
  draw(0.015625f, 0xff0000ffu);
  OK(other->Issue(D3DISSUE_BEGIN));
  draw(0.0078125f, 0xffff0000u);
  OK(other->Issue(D3DISSUE_END));
  draw(0.9f, 0xffff0000u);
  DWORD inner = 0, outer = 0;
  unsigned innerPending = 0, outerPending = 0;
  if (!read_visibility(other.ptr, true, inner, innerPending)) return;
  CHECK(inner == 256);
  draw(0.00390625f, 0xff00ff00u);
  OK(query->Issue(D3DISSUE_END));
  if (!read_visibility(query.ptr, false, outer, outerPending)) return;
  CHECK(outer == 768);
  OK(device->EndScene());
  std::printf("OCCLUSION_OVERLAP:inner=%lu outer=%lu hint=grouped\n", inner, outer);
  pixels(target.ptr, readback.ptr, 16, 0xff00ff00u);

  {
    // With no subsequent draw the ordinary FLUSH must make progress.
    OK(device->Present(nullptr, nullptr, nullptr, nullptr));
    OK(device->BeginScene());
    OK(query->Issue(D3DISSUE_BEGIN));
    draw(0.001953125f, 0xff00ff00u);
    OK(query->Issue(D3DISSUE_END));
    Sleep(20);
    CHECK(query->GetData(nullptr, 0, 0) == S_FALSE);
    DWORD samples = 0;
    unsigned pending = 0;
    if (!read_visibility(query.ptr, false, samples, pending)) return;
    CHECK(samples == 256);
    OK(device->EndScene());
    std::printf("OCCLUSION_NO_DRAW:samples=%lu\n", samples);
  }
}
}  // namespace

int main(int argc, char** argv) {
  const bool edge = argc == 2 && std::strcmp(argv[1], "--edge") == 0;
  if (argc != 1 && !edge) return EXIT_FAILURE;
  std::printf("GEOMETRY:%s\n", edge ? "edge" : "overscan");
  HWND window = CreateWindowA("static", "dxmt9_occlusion_oracle", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64,
                              nullptr, nullptr, nullptr, nullptr);
  Com<IDirect3D9> d3d;
  Com<IDirect3DDevice9> device;
  d3d.ptr = Direct3DCreate9(D3D_SDK_VERSION);
  D3DPRESENT_PARAMETERS pp{};
  pp.BackBufferWidth = pp.BackBufferHeight = 64;
  pp.BackBufferFormat = D3DFMT_A8R8G8B8;
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.hDeviceWindow = window;
  pp.Windowed = TRUE;
  pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
  DWORD flags = D3DCREATE_HARDWARE_VERTEXPROCESSING;
  if (query_fixture::probe() == query_fixture::Probe::Multithreaded) {
    flags |= D3DCREATE_MULTITHREADED;
  } else if (query_fixture::probe() == query_fixture::Probe::SoftwareVertexProcessing) {
    flags = D3DCREATE_MIXED_VERTEXPROCESSING;
  }
  if (!window || !d3d.ptr ||
      FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, window, flags, &pp, &device.ptr))) {
    std::printf("SKIP:occlusion_query_draw_pixels: device unavailable\n");
    if (window) DestroyWindow(window);
    return 77;
  }
  occlusion_query_draw_pixels(device.ptr, edge);
  device.ptr->Release();
  device.ptr = nullptr;
  DestroyWindow(window);
  std::printf("d3d9_occlusion: %d failures\n", failures);
  return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
