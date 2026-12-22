#include "com_private_data.hpp"

#include <cstring>
#include <utility>

namespace dxmt9::util {

ComPrivateDataEntry::ComPrivateDataEntry() {
  guid_ = GUID{};
}

ComPrivateDataEntry::ComPrivateDataEntry(REFGUID guid, UINT size, const void* data)
    : guid_(guid), type_(ComPrivateDataType::Data), data_(size) {
  if (size > 0u) {
    std::memcpy(data_.data(), data, size);
  }
}

ComPrivateDataEntry::~ComPrivateDataEntry() {
  destroy();
}

ComPrivateDataEntry::ComPrivateDataEntry(ComPrivateDataEntry&& other) noexcept
    : guid_(other.guid_), type_(other.type_), data_(std::move(other.data_)), iface_(other.iface_) {
  other.guid_ = GUID{};
  other.type_ = ComPrivateDataType::None;
  other.iface_ = nullptr;
}

ComPrivateDataEntry& ComPrivateDataEntry::operator=(ComPrivateDataEntry&& other) noexcept {
  if (this == &other) {
    return *this;
  }
  destroy();
  guid_ = other.guid_;
  type_ = other.type_;
  data_ = std::move(other.data_);
  iface_ = other.iface_;

  other.guid_ = GUID{};
  other.type_ = ComPrivateDataType::None;
  other.iface_ = nullptr;
  return *this;
}

bool ComPrivateDataEntry::hasGuid(REFGUID guid) const {
  return InlineIsEqualGUID(guid_, guid);
}

HRESULT ComPrivateData::setData(REFGUID guid, UINT size, const void* data) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!data) {
    return removeDataLocked(guid);
  }
  insertEntry(ComPrivateDataEntry(guid, size, data));
  return S_OK;
}

HRESULT ComPrivateData::setInterface(REFGUID guid, const IUnknown* iface) {
  std::lock_guard<std::mutex> lock(mutex_);
  insertEntry(ComPrivateDataEntry(guid, iface));
  return S_OK;
}

HRESULT ComPrivateData::getData(REFGUID guid, UINT* size, void* data) {
  if (!size) {
    return D3DERR_INVALIDCALL;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  auto* entry = findEntry(guid);
  if (!entry) {
    *size = 0;
    return D3DERR_NOTFOUND;
  }

  return entry->get(*size, data);
}

HRESULT ComPrivateData::removeData(REFGUID guid) {
  std::lock_guard<std::mutex> lock(mutex_);
  return removeDataLocked(guid);
}

HRESULT ComPrivateData::removeDataLocked(REFGUID guid) {
  for (auto it = entries_.begin(); it != entries_.end(); ++it) {
    if (it->hasGuid(guid)) {
      entries_.erase(it);
      return S_OK;
    }
  }
  return D3DERR_NOTFOUND;
}

ComPrivateDataEntry* ComPrivateData::findEntry(REFGUID guid) {
  for (auto& entry : entries_) {
    if (entry.hasGuid(guid)) {
      return &entry;
    }
  }
  return nullptr;
}

void ComPrivateData::insertEntry(ComPrivateDataEntry&& entry) {
  ComPrivateDataEntry source = std::move(entry);
  auto* existing = findEntry(source.guid());
  if (existing) {
    *existing = std::move(source);
  } else {
    entries_.push_back(std::move(source));
  }
}

}  // namespace dxmt9::util
