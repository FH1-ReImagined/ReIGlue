// FH1 (#1131, patch 1350): taking VK_EXT_device_fault back out of the Vulkan device creation
// (src/ui/vulkan/fh1_device_creation.h, header only, no GPU): the extension list and the pNext
// chain of feature structures.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "fh1_device_creation.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace c = rex::ui::vulkan::fh1_device_creation;

namespace {

// Shaped like VkBaseOutStructure.
struct Node {
  int sType;
  Node* pNext;
};

std::string Chain(const Node& head) {
  std::string out;
  for (const Node* n = head.pNext; n; n = n->pNext)
    out += std::to_string(n->sType) + " ";
  return out;
}

void TestUnlink() {
  // head -> 1 -> 2 -> 3
  Node n3{3, nullptr}, n2{2, &n3}, n1{1, &n2}, head{0, &n1};
  Node absent{9, nullptr};
  assert(!c::UnlinkFromChain(&head, &absent) && Chain(head) == "1 2 3 ");
  assert(c::UnlinkFromChain(&head, &n2) && Chain(head) == "1 3 ");  // in the middle
  assert(c::UnlinkFromChain(&head, &n3) && Chain(head) == "1 ");    // last
  assert(c::UnlinkFromChain(&head, &n1) && Chain(head).empty());    // the first after the head
  assert(!c::UnlinkFromChain(&head, &n1));                          // no longer there
  Node only{5, nullptr}, h2{0, &only};
  assert(c::UnlinkFromChain(&h2, &only) && h2.pNext == nullptr);
  Node empty{0, nullptr};
  assert(!c::UnlinkFromChain(&empty, &only));
  assert(!c::UnlinkFromChain<Node>(nullptr, &only));
}

void TestErase() {
  const char* const fault = "VK_EXT_device_fault";
  std::string copy = fault;  // a different pointer to the same name: compared by text
  std::vector<const char*> none;
  assert(!c::EraseExtension(none, fault) && none.empty());
  std::vector<const char*> one{copy.c_str()};
  assert(c::EraseExtension(one, fault) && one.empty());
  std::vector<const char*> several{"VK_KHR_swapchain", copy.c_str(), "VK_AMD_buffer_marker",
                                   "VK_EXT_robustness2"};
  assert(c::EraseExtension(several, fault));
  assert(several.size() == 3 && std::strcmp(several[0], "VK_KHR_swapchain") == 0 &&
         std::strcmp(several[1], "VK_AMD_buffer_marker") == 0 &&
         std::strcmp(several[2], "VK_EXT_robustness2") == 0);  // the others, in their order
  assert(!c::EraseExtension(several, fault) && several.size() == 3);
  std::vector<const char*> first_last{copy.c_str(), "VK_KHR_swapchain"};
  assert(c::EraseExtension(first_last, fault) && first_last.size() == 1);
  std::vector<const char*> last{"VK_KHR_swapchain", copy.c_str()};
  assert(c::EraseExtension(last, fault) && last.size() == 1 &&
         std::strcmp(last[0], "VK_KHR_swapchain") == 0);
}

}  // namespace

int main() {
  TestUnlink();
  TestErase();
  std::printf("device creation: OK\n");
  return 0;
}
