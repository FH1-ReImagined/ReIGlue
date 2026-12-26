#pragma once
// FH1 (#1131): small steps of the Vulkan device creation that take an extension back out once it
// is known not to be wanted (VK_EXT_device_fault with gpu_device_lost_fault_info off, or offered
// without its deviceFault feature). Free of the Vulkan headers so that
// tests/fh1_device_creation_test.cpp can test them: Node is VkBaseOutStructure there.
#include <algorithm>
#include <cstring>
#include <vector>

namespace rex::ui::vulkan::fh1_device_creation {

// Removes `name` from the extensions to enable, keeping the others in their order. Returns
// whether it was there.
inline bool EraseExtension(std::vector<const char*>& extensions, const char* name) {
  const auto end = std::remove_if(extensions.begin(), extensions.end(),
                                  [name](const char* e) { return std::strcmp(e, name) == 0; });
  const bool erased = end != extensions.end();
  extensions.erase(end, extensions.end());
  return erased;
}

// Takes `target` out of the pNext chain that starts after `head` (a structure whose pNext leads
// to it: the create info itself). Node is a type with a `Node* pNext` member, as
// VkBaseOutStructure. Returns whether it was in the chain.
template <typename Node>
bool UnlinkFromChain(Node* head, const Node* target) {
  for (Node* node = head; node && node->pNext; node = node->pNext) {
    if (node->pNext == target) {
      node->pNext = target->pNext;
      return true;
    }
  }
  return false;
}

}  // namespace rex::ui::vulkan::fh1_device_creation
