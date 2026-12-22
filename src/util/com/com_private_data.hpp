#pragma once

#include "com_types.hpp"

#include <cstddef>
#include <mutex>
#include <vector>

namespace dxmt9::util {

enum class ComPrivateDataType {
  None,
  Data,
  Iface,
};

class ComPrivateDataEntry {
public:
  ComPrivateDataEntry();
  ComPrivateDataEntry(REFGUID guid, UINT size, const void* data);
  ComPrivateDataEntry(REFGUID guid, const IUnknown* iface);
  ~ComPrivateDataEntry();

  ComPrivateDataEntry(ComPrivateDataEntry&& other) noexcept;
  ComPrivateDataEntry& operator=(ComPrivateDataEntry&& other) noexcept;

  REFGUID guid() const { return guid_; }
  bool hasGuid(REFGUID guid) const;
  HRESULT get(UINT& size, void* data) const;

private:
  GUID guid_{};
  ComPrivateDataType type_ = ComPrivateDataType::None;
  std::vector<std::byte> data_;
  IUnknown* iface_ = nullptr;

  void destroy();
};

class ComPrivateData {
public:
  HRESULT setData(REFGUID guid, UINT size, const void* data);
  HRESULT setInterface(REFGUID guid, const IUnknown* iface);
  HRESULT getData(REFGUID guid, UINT* size, void* data);
  HRESULT removeData(REFGUID guid);

private:
  mutable std::mutex mutex_;
  std::vector<ComPrivateDataEntry> entries_;

  ComPrivateDataEntry* findEntry(REFGUID guid);
  void insertEntry(ComPrivateDataEntry&& entry);
  HRESULT removeDataLocked(REFGUID guid);
};

}  // namespace dxmt9::util
