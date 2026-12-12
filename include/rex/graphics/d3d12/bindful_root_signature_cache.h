#pragma once

#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace rex::graphics::d3d12 {

// The command processor and pipeline creation workers share this cache. Keep creation
// inside the lock so each descriptor layout owns one reference even on simultaneous misses.
template <typename Signature>
class BindfulRootSignatureCache {
 public:
  template <typename Create>
  Signature* GetOrCreate(uint32_t index, Create create) {
    std::lock_guard lock(mutex_);
    auto it = signatures_.find(index);
    if (it != signatures_.end()) {
      return it->second;
    }
    Signature* signature = create();
    if (signature) {
      signatures_.emplace(index, signature);
    }
    return signature;
  }

  // All returned pointers are borrowed until shutdown, after the workers have joined.
  void Clear() {
    for (auto& entry : signatures_) {
      entry.second->Release();
    }
    signatures_.clear();
  }

 private:
  std::mutex mutex_;
  std::unordered_map<uint32_t, Signature*> signatures_;
};

}  // namespace rex::graphics::d3d12
