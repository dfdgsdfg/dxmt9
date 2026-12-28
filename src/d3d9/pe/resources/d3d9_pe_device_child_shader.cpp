/* src/d3d9/pe/d3d9_pe_device_child_shader.cpp — PE-side child COM wrappers
 * for IDirect3DVertexShader9 and IDirect3DPixelShader9. */

#include "pe/resources/d3d9_pe_child_factories.hpp"
#include "pe/abi/d3d9_pe_hresult.hpp"
#include "pe/resources/d3d9_pe_child_validation.hpp"
#include "pe/lifetime/d3d9_pe_hot_child_header.hpp"
#include "pe/state/d3d9_pe_validated_object_writer.hpp"

#include <cstdint>
#include <new>

template <typename T, typename... Args>
T* peNewNoexcept(Args&&... args) noexcept {
  try {
    return new (std::nothrow) T(std::forward<Args>(args)...);
  } catch (...) {
    return nullptr;
  }
}

/* ── VertexShader ───────────────────────────────────────────────────────────
 */

class D3D9VertexShaderImpl final : public IDirect3DVertexShader9 {
  dxmt9::d3d9::pe::PeHotShaderHeader hot_{};
  D9CShader* s_;
  [[maybe_unused]] D3D9PeShaderDeclarationContext* context_;
  std::uint64_t hash_ = 0;
  dxmt9::d3d9::pe::ShaderRef wireObject_{};

public:
  D3D9VertexShaderImpl(D9CShader* s, IDirect3DDevice9* device, std::uint64_t hash,
                       D3D9PeShaderDeclarationContext* recorder,
                       dxmt9::d3d9::pe::PeShaderConstMeta constMeta,
                       const D9CWireObjectIdentity* seededIdentity = nullptr)
      : s_(s), context_(recorder), hash_(hash) {
    hot_.constMeta = constMeta;
    dxmt9::d3d9::pe::verifyHotChildLayout(static_cast<IDirect3DVertexShader9*>(this), &hot_);
    hot_.ownerDevice = device;
    hot_.kind = static_cast<std::uint8_t>(D9C_CHUNK_HANDLE_KIND_SHADER);
    if (device) device->AddRef();
    dxmt9::d3d9::pe::cacheWireObjectRef(s_, dxmt9c_shader_get_wire_identity, wireObject_,
                                        seededIdentity);
    hot_.wire = wireObject_;
    dxmt9::d3d9::pe::publishHotChildVtable(dxmt9::d3d9::pe::peVertexShaderVtable,
                                           static_cast<IDirect3DVertexShader9*>(this));
  }
  ~D3D9VertexShaderImpl() {
    if (context_) {
      context_->ReleaseUnixHandleDeferredForChild(D9C_CHUNK_HANDLE_KIND_SHADER, s_);
    } else {
      dxmt9c_shader_release(s_);
    }
  }

  D9CShader* raw() const { return s_; }
  IDirect3DDevice9* ownerDevice() const { return hot_.ownerDevice; }
  const dxmt9::d3d9::pe::ShaderRef& wireObject() const { return wireObject_; }
  std::uint64_t hash() const { return hash_; }
  dxmt9::d3d9::pe::PeShaderConstMeta constMeta() const noexcept { return hot_.constMeta; }

  void acquirePrivateRef() noexcept { hot_.acquirePrivate(); }
  void releasePrivateRef() noexcept {
    if (hot_.releasePrivate().destroy) delete this;
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    auto* const device = hot_.ownerDevice;
    return hot_.acquirePublicWithParents([&]() noexcept {
      if (device) device->AddRef();
    });
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    auto* const device = hot_.ownerDevice;
    return hot_.releasePublicWithParents(
        [&]() noexcept {
          if (device) device->Release();
        },
        [this]() noexcept { delete this; });
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDirect3DVertexShader9)) {
      *ppv = this;
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** pp) noexcept override {
    if (!pp) return D3DERR_INVALIDCALL;
    if (!hot_.ownerDevice) {
      *pp = nullptr;
      return D3DERR_INVALIDCALL;
    }
    hot_.ownerDevice->AddRef();
    *pp = hot_.ownerDevice;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetFunction(void* pData, UINT* pSize) noexcept override {
    if (!pSize) return D3DERR_INVALIDCALL;
    return hr32(dxmt9c_shader_get_bytecode(s_, pData, pSize));
  }
};

/* ── PixelShader ────────────────────────────────────────────────────────────
 */

class D3D9PixelShaderImpl final : public IDirect3DPixelShader9 {
  dxmt9::d3d9::pe::PeHotShaderHeader hot_{};
  D9CShader* s_;
  [[maybe_unused]] D3D9PeShaderDeclarationContext* context_;
  std::uint64_t hash_ = 0;
  dxmt9::d3d9::pe::ShaderRef wireObject_{};

public:
  D3D9PixelShaderImpl(D9CShader* s, IDirect3DDevice9* device, std::uint64_t hash,
                      D3D9PeShaderDeclarationContext* recorder,
                      dxmt9::d3d9::pe::PeShaderConstMeta constMeta,
                      const D9CWireObjectIdentity* seededIdentity = nullptr)
      : s_(s), context_(recorder), hash_(hash) {
    hot_.constMeta = constMeta;
    dxmt9::d3d9::pe::verifyHotChildLayout(static_cast<IDirect3DPixelShader9*>(this), &hot_);
    hot_.ownerDevice = device;
    hot_.kind = static_cast<std::uint8_t>(D9C_CHUNK_HANDLE_KIND_SHADER);
    if (device) device->AddRef();
    dxmt9::d3d9::pe::cacheWireObjectRef(s_, dxmt9c_shader_get_wire_identity, wireObject_,
                                        seededIdentity);
    hot_.wire = wireObject_;
    dxmt9::d3d9::pe::publishHotChildVtable(dxmt9::d3d9::pe::pePixelShaderVtable,
                                           static_cast<IDirect3DPixelShader9*>(this));
  }
  ~D3D9PixelShaderImpl() {
    if (context_) {
      context_->ReleaseUnixHandleDeferredForChild(D9C_CHUNK_HANDLE_KIND_SHADER, s_);
    } else {
      dxmt9c_shader_release(s_);
    }
  }

  D9CShader* raw() const { return s_; }
  IDirect3DDevice9* ownerDevice() const { return hot_.ownerDevice; }
  const dxmt9::d3d9::pe::ShaderRef& wireObject() const { return wireObject_; }
  std::uint64_t hash() const { return hash_; }
  dxmt9::d3d9::pe::PeShaderConstMeta constMeta() const noexcept { return hot_.constMeta; }

  void acquirePrivateRef() noexcept { hot_.acquirePrivate(); }
  void releasePrivateRef() noexcept {
    if (hot_.releasePrivate().destroy) delete this;
  }

  ULONG STDMETHODCALLTYPE AddRef() noexcept override {
    auto* const device = hot_.ownerDevice;
    return hot_.acquirePublicWithParents([&]() noexcept {
      if (device) device->AddRef();
    });
  }
  ULONG STDMETHODCALLTYPE Release() noexcept override {
    auto* const device = hot_.ownerDevice;
    return hot_.releasePublicWithParents(
        [&]() noexcept {
          if (device) device->Release();
        },
        [this]() noexcept { delete this; });
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
    if (!ppv) return E_POINTER;
    if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IDirect3DPixelShader9)) {
      *ppv = this;
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** pp) noexcept override {
    if (!pp) return D3DERR_INVALIDCALL;
    if (!hot_.ownerDevice) {
      *pp = nullptr;
      return D3DERR_INVALIDCALL;
    }
    hot_.ownerDevice->AddRef();
    *pp = hot_.ownerDevice;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetFunction(void* pData, UINT* pSize) noexcept override {
    if (!pSize) return D3DERR_INVALIDCALL;
    return hr32(dxmt9c_shader_get_bytecode(s_, pData, pSize));
  }
};

/* =========================================================================
 * Public factory + trusted reference helpers for shader family.
 * ========================================================================= */

IDirect3DVertexShader9* CreatePeVertexShader(D9CShader* shader, IDirect3DDevice9* device,
                                             std::uint64_t hash,
                                             D3D9PeShaderDeclarationContext* recorder,
                                             dxmt9::d3d9::pe::PeShaderConstMeta constMeta,
                                             const D9CWireObjectIdentity* seededIdentity) noexcept {
  return peNewNoexcept<D3D9VertexShaderImpl>(shader, device, hash, recorder, constMeta,
                                             seededIdentity);
}

IDirect3DPixelShader9* CreatePePixelShader(D9CShader* shader, IDirect3DDevice9* device,
                                           std::uint64_t hash,
                                           D3D9PeShaderDeclarationContext* recorder,
                                           dxmt9::d3d9::pe::PeShaderConstMeta constMeta,
                                           const D9CWireObjectIdentity* seededIdentity) noexcept {
  return peNewNoexcept<D3D9PixelShaderImpl>(shader, device, hash, recorder, constMeta,
                                            seededIdentity);
}

dxmt9::d3d9::pe::PeShaderConstMeta D3D9PeGetVertexShaderConstMeta(
    IDirect3DVertexShader9* object) noexcept {
  if (!object) return dxmt9::d3d9::pe::PeShaderConstMeta::unused();
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVertexShaderVtable);
  const auto* impl = (vptr && vptr == expectedVptr)
                         ? static_cast<const D3D9VertexShaderImpl*>(object)
                         : dynamic_cast<const D3D9VertexShaderImpl*>(object);
  return impl ? impl->constMeta() : dxmt9::d3d9::pe::PeShaderConstMeta::conservative(true);
}

dxmt9::d3d9::pe::PeShaderConstMeta D3D9PeGetPixelShaderConstMeta(
    IDirect3DPixelShader9* object) noexcept {
  if (!object) return dxmt9::d3d9::pe::PeShaderConstMeta::unused();
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::pePixelShaderVtable);
  const auto* impl = (vptr && vptr == expectedVptr)
                         ? static_cast<const D3D9PixelShaderImpl*>(object)
                         : dynamic_cast<const D3D9PixelShaderImpl*>(object);
  return impl ? impl->constMeta() : dxmt9::d3d9::pe::PeShaderConstMeta::conservative(false);
}

namespace {
template <typename Impl, typename Interface, typename Validated>
HRESULT validateShader(Interface* object, const void* expectedOwnerDevice,
                       dxmt9::d3d9::pe::PeConcreteObjectKind kind,
                       const std::atomic<const void*>& cachedVtable, Validated* out) noexcept {
  D3D9PeValidatedObjectWriter::clear(out);
  if (!object) return S_OK;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr = dxmt9::d3d9::pe::loadImmutableOncePtr(cachedVtable);
  Impl* impl =
      (vptr && vptr == expectedVptr) ? static_cast<Impl*>(object) : dynamic_cast<Impl*>(object);
  if (!impl || static_cast<Interface*>(impl) != object) {
    return D3DERR_INVALIDCALL;
  }
  const auto& wire = impl->wireObject();
  const dxmt9::d3d9::pe::PeConcreteMemberIdentity identity{
      .kind = kind,
      .ownerDevice = impl->ownerDevice(),
      .publicIdentity = static_cast<Interface*>(impl),
      .wireIdentity = wire.identity,
  };
  if (!dxmt9::d3d9::pe::validateConcreteMemberIdentity(identity, kind, expectedOwnerDevice,
                                                       object)) {
    return D3DERR_INVALIDCALL;
  }
  D3D9PeValidatedObjectWriter::assign(out, object, expectedOwnerDevice, impl->raw(), wire,
                                      impl->hash(), kind);
  return S_OK;
}
}  // namespace

HRESULT D3D9PeValidateVertexShader(IDirect3DVertexShader9* object, const void* expectedOwnerDevice,
                                   D3D9PeValidatedVertexShader* out) noexcept {
  return validateShader<D3D9VertexShaderImpl>(object, expectedOwnerDevice,
                                              dxmt9::d3d9::pe::PeConcreteObjectKind::VertexShader,
                                              dxmt9::d3d9::pe::peVertexShaderVtable, out);
}

HRESULT D3D9PeValidatePixelShader(IDirect3DPixelShader9* object, const void* expectedOwnerDevice,
                                  D3D9PeValidatedPixelShader* out) noexcept {
  return validateShader<D3D9PixelShaderImpl>(object, expectedOwnerDevice,
                                             dxmt9::d3d9::pe::PeConcreteObjectKind::PixelShader,
                                             dxmt9::d3d9::pe::pePixelShaderVtable, out);
}

void D3D9PeAcquirePrivateVertexShader(IDirect3DVertexShader9* object) noexcept {
  if (!object) return;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVertexShaderVtable);
  auto* impl = (vptr && vptr == expectedVptr) ? static_cast<D3D9VertexShaderImpl*>(object)
                                              : dynamic_cast<D3D9VertexShaderImpl*>(object);
  if (impl) {
    impl->acquirePrivateRef();
  } else {
    object->AddRef();
  }
}

void D3D9PeReleasePrivateVertexShader(IDirect3DVertexShader9* object) noexcept {
  if (!object) return;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::peVertexShaderVtable);
  auto* impl = (vptr && vptr == expectedVptr) ? static_cast<D3D9VertexShaderImpl*>(object)
                                              : dynamic_cast<D3D9VertexShaderImpl*>(object);
  if (impl) {
    impl->releasePrivateRef();
  } else {
    object->Release();
  }
}

void D3D9PeAcquirePrivatePixelShader(IDirect3DPixelShader9* object) noexcept {
  if (!object) return;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::pePixelShaderVtable);
  auto* impl = (vptr && vptr == expectedVptr) ? static_cast<D3D9PixelShaderImpl*>(object)
                                              : dynamic_cast<D3D9PixelShaderImpl*>(object);
  if (impl) {
    impl->acquirePrivateRef();
  } else {
    object->AddRef();
  }
}

void D3D9PeReleasePrivatePixelShader(IDirect3DPixelShader9* object) noexcept {
  if (!object) return;
  const void* vptr = *reinterpret_cast<const void* const*>(object);
  const void* expectedVptr =
      dxmt9::d3d9::pe::loadImmutableOncePtr(dxmt9::d3d9::pe::pePixelShaderVtable);
  auto* impl = (vptr && vptr == expectedVptr) ? static_cast<D3D9PixelShaderImpl*>(object)
                                              : dynamic_cast<D3D9PixelShaderImpl*>(object);
  if (impl) {
    impl->releasePrivateRef();
  } else {
    object->Release();
  }
}
