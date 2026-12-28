#include "provider/ingress/device_c_provider.hpp"

#include <cstdint>
#include <cstring>

namespace {

template <typename Object>
int32_t copyWireIdentity(Object* object, std::uint32_t expectedKind, D9CWireObjectIdentity* out) {
  if (!out) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  std::memset(out, 0, sizeof(*out));
  if (!object || !object->device || object->wireIdentity.kind != expectedKind ||
      !object->device->wireObjects.contains(object->wireIdentity, object)) {
    return dxmt9::core::D3DERR_INVALIDCALL;
  }
  *out = object->wireIdentity;
  return dxmt9::core::D3D_OK;
}

}  // namespace

extern "C" int32_t dxmt9c_texture_get_wire_identity(D9CTexture* texture,
                                                    D9CWireObjectIdentity* out) {
  DXMT9_TERMINAL_OR_RETURN(texture);
  return copyWireIdentity(texture, D9C_CHUNK_HANDLE_KIND_TEXTURE, out);
}

extern "C" int32_t dxmt9c_buffer_get_wire_identity(D9CBuffer* buffer, D9CWireObjectIdentity* out) {
  DXMT9_TERMINAL_OR_RETURN(buffer);
  return copyWireIdentity(buffer, D9C_CHUNK_HANDLE_KIND_BUFFER, out);
}

extern "C" int32_t dxmt9c_surface_get_wire_identity(D9CSurface* surface,
                                                    D9CWireObjectIdentity* out) {
  DXMT9_TERMINAL_OR_RETURN(surface);
  return copyWireIdentity(surface, D9C_CHUNK_HANDLE_KIND_SURFACE, out);
}

extern "C" int32_t dxmt9c_shader_get_wire_identity(D9CShader* shader, D9CWireObjectIdentity* out) {
  DXMT9_TERMINAL_OR_RETURN(shader);
  return copyWireIdentity(shader, D9C_CHUNK_HANDLE_KIND_SHADER, out);
}

extern "C" int32_t dxmt9c_vdecl_get_wire_identity(D9CVertexDecl* declaration,
                                                  D9CWireObjectIdentity* out) {
  DXMT9_TERMINAL_OR_RETURN(declaration);
  return copyWireIdentity(declaration, D9C_CHUNK_HANDLE_KIND_VERTEX_DECL, out);
}

extern "C" int32_t dxmt9c_query_get_wire_identity(D9CQuery* query, D9CWireObjectIdentity* out) {
  DXMT9_TERMINAL_OR_RETURN(query);
  return copyWireIdentity(query, D9C_CHUNK_HANDLE_KIND_QUERY, out);
}
