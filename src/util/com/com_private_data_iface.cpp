#include "com_private_data.hpp"

#include <cstring>

namespace dxmt9::util {

ComPrivateDataEntry::ComPrivateDataEntry(REFGUID guid, const IUnknown* iface)
    : guid_(guid), type_(ComPrivateDataType::Iface), iface_(const_cast<IUnknown*>(iface)) {
  if (iface_) {
    iface_->AddRef();
  }
}

HRESULT ComPrivateDataEntry::get(UINT& size, void* data) const {
  UINT requiredSize = 0;
  if (type_ == ComPrivateDataType::Iface) {
    requiredSize = sizeof(IUnknown*);
  } else if (type_ == ComPrivateDataType::Data) {
    requiredSize = static_cast<UINT>(data_.size());
  }

  if (!data) {
    size = requiredSize;
    return S_OK;
  }

  const HRESULT result = size < requiredSize ? D3DERR_MOREDATA : S_OK;
  if (size >= requiredSize) {
    if (type_ == ComPrivateDataType::Iface) {
      if (iface_) {
        iface_->AddRef();
      }
      std::memcpy(data, &iface_, requiredSize);
    } else if (requiredSize > 0u) {
      std::memcpy(data, data_.data(), requiredSize);
    }
  }

  size = requiredSize;
  return result;
}

void ComPrivateDataEntry::destroy() {
  data_.clear();
  if (iface_) {
    iface_->Release();
  }
  iface_ = nullptr;
  type_ = ComPrivateDataType::None;
}

}  // namespace dxmt9::util
