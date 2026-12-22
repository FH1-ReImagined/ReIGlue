// FH1 (#1093, patch 1380): the Direct3D 12 object names and the device-lost report's page fault
// lists (include/rex/ui/d3d12/fh1_object_names.h, header only, no GPU and no Windows headers).
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <rex/ui/d3d12/fh1_object_names.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace n = rex::ui::d3d12::object_names;

namespace {

bool Has(const std::string& s, const char* part) {
  return s.find(part) != std::string::npos;
}

void Print(const std::vector<std::string>& lines) {
  for (const std::string& line : lines)
    std::printf("%s\n", line.c_str());
}

// DRED's D3D12_DRED_ALLOCATION_NODE, with its field names.
struct Node {
  const char* ObjectNameA = nullptr;
  const wchar_t* ObjectNameW = nullptr;
  uint32_t AllocationType = 34;
  const Node* pNext = nullptr;
};

// Links the nodes in order and returns the head.
const Node* Link(std::vector<Node>& nodes) {
  for (size_t i = 0; i + 1 < nodes.size(); ++i)
    nodes[i].pNext = &nodes[i + 1];
  return nodes.empty() ? nullptr : &nodes[0];
}

void TestFormat() {
  // Cut at kMaxLength, always terminated.
  const std::string long_text(400, 'a');
  const n::Name cut = n::Format("%s", long_text.c_str());
  assert(cut.length == n::kMaxLength);
  assert(std::strlen(cut.c_str()) == n::kMaxLength);
  // Plain ASCII: a byte outside it (UTF-8 here) and a control character become '?'.
  const n::Name ascii = n::Format("tex \xC3\xB1%c", '\n');
  assert(std::string(ascii.c_str()) == "tex ???");
  // A null format is an empty name.
  assert(n::Format(nullptr).length == 0 && n::Format(nullptr).c_str()[0] == '\0');
}

void TestWiden() {
  wchar_t out[8];
  assert(n::Widen("rt", out, 8) == 2 && out[0] == L'r' && out[1] == L't' && out[2] == 0);
  // At most out_count - 1 characters, then the terminator.
  assert(n::Widen("abcdefghij", out, 4) == 3 && out[2] == L'c' && out[3] == 0);
  // Null text: an empty string.
  assert(n::Widen(nullptr, out, 8) == 0 && out[0] == 0);
  // Not ASCII: '?'.
  assert(n::Widen("\xC3", out, 8) == 1 && out[0] == L'?');
}

void TestTextureName() {
  n::TextureFacts f;
  f.dimension = "2D";
  f.width = 512;
  f.height = 256;
  f.depth_or_array_size = 1;
  f.format = "k_DXT4_5";
  f.mip_levels = 10;
  f.base_address = 0x1A2B3000;
  f.mip_address = 0x1A2F3000;
  f.tiled = true;
  f.packed_mips = true;
  const std::string name = n::TextureName(f).c_str();
  std::printf("%s\n", name.c_str());
  assert(name == "tex 2D 512x256x1 k_DXT4_5 mips10 base 0x1A2B3000 mip 0x1A2F3000 tiled packed");

  // A linear, signed, resolution-scaled one names its host size; the 2D copy of a 3D one says so.
  f.tiled = false;
  f.packed_mips = false;
  f.signed_separate = true;
  f.scaled = true;
  f.host_width = 1024;
  f.host_height = 512;
  const std::string scaled = n::TextureName(f).c_str();
  assert(Has(scaled, " linear signed scaled 1024x512") && !Has(scaled, "packed"));
  f.as_2d = true;
  assert(Has(n::TextureName(f).c_str(), "tex 3D-as-2D 512x256x1"));
  // Without a format name it still says so.
  f.format = nullptr;
  assert(Has(n::TextureName(f).c_str(), " unknown mips10"));
}

void TestRenderTargetName() {
  n::RenderTargetFacts f;
  f.depth = false;
  f.width = 1280;
  f.height = 720;
  f.samples = 1;
  f.format = "k_8_8_8_8";
  f.key = 0x0028A000;
  f.base_tiles = 0;
  f.pitch_tiles = 80;
  const std::string color = n::RenderTargetName(f).c_str();
  std::printf("%s\n", color.c_str());
  assert(color == "rt color 1280x720 s1 k_8_8_8_8 key 0x0028A000 base 0t pitch 80t");
  f.depth = true;
  f.samples = 4;
  f.format = "kD24S8";
  f.base_tiles = 1200;
  const std::string depth = n::RenderTargetName(f).c_str();
  assert(Has(depth, "rt depth ") && Has(depth, " s4 kD24S8 ") && Has(depth, " base 1200t "));
}

void TestPoolNames() {
  // Pool, index from 0 and size: kilobytes when whole.
  assert(std::string(n::PoolPageName("constants upload", 3, 2 << 20).c_str()) ==
         "constants upload page 3 2048K");
  assert(std::string(n::PoolPageName("ui vertex upload", 0, 1000).c_str()) ==
         "ui vertex upload page 0 1000");
  assert(std::string(n::PoolPageName(nullptr, 1, 4096).c_str()) == "pool page 1 4K");
  // Kilobytes only when whole: 1500 and 1536 bytes stay bytes.
  assert(std::string(n::PoolPageName("p", 0, 1500).c_str()) == "p page 0 1500");
  assert(std::string(n::PoolPageName("p", 0, 1536).c_str()) == "p page 0 1536");
  // Descriptor pages count descriptors, not bytes.
  assert(std::string(n::DescriptorPageName("view heap", 2, 32768).c_str()) ==
         "view heap page 2 32768");
}

void TestNodeName() {
  // The narrow name first, then the wide one, then "unnamed"; never a null.
  assert(n::NodeName("tex 2D", L"other") == "tex 2D");
  assert(n::NodeName(nullptr, L"rt color") == "rt color");
  assert(n::NodeName("", L"rt depth") == "rt depth");
  assert(n::NodeName(nullptr, nullptr) == "unnamed");
  assert(n::NodeName("", L"") == "unnamed");
  // Only printable ASCII reaches the log.
  assert(n::NodeName(nullptr,
                     L"a\x00F1"
                     L"b") == "a?b");
  assert(n::NodeName("a\nb", nullptr) == "a?b");
  // At most 256 characters from either name (a broken name cannot flood the log).
  const std::string long_a(300, 'n');
  const std::wstring long_w(300, L'w');
  assert(n::NodeName(long_a.c_str(), nullptr) == std::string(256, 'n'));
  assert(n::NodeName(nullptr, long_w.c_str()) == std::string(256, 'w'));
}

void TestTypeNames() {
  assert(std::string(n::AllocationTypeName(34)) == "resource");
  assert(std::string(n::AllocationTypeName(25)) == "heap");
  assert(std::string(n::AllocationTypeName(24)) == "descriptor heap");
  assert(std::string(n::AllocationTypeName(21)) == "pipeline state");
  assert(n::AllocationTypeName(999) == nullptr);
  assert(std::string(n::DeviceStateName(7)) == "page fault");
  assert(std::string(n::DeviceStateName(3)) == "hung");
  assert(std::string(n::DeviceStateName(1)) == "unknown");
}

void TestNamesWanted() {
  // Names only where something reports them (DRED or the debug layer), and never with the
  // d3d12_object_names setting off, even with DRED on.
  assert(n::NamesWanted(true, false, true));
  assert(n::NamesWanted(true, true, false));
  assert(!n::NamesWanted(true, false, false));
  assert(!n::NamesWanted(false, false, true));
  assert(!n::NamesWanted(false, true, true));
}

void TestNameStatsLines() {
  // The naming time is logged at 1024 names and every power of two after: a few lines a session.
  assert(!n::ShouldLogNameStats(0) && !n::ShouldLogNameStats(1) && !n::ShouldLogNameStats(512));
  assert(n::ShouldLogNameStats(1024) && n::ShouldLogNameStats(2048) &&
         n::ShouldLogNameStats(uint64_t(1) << 20));
  assert(!n::ShouldLogNameStats(1025) && !n::ShouldLogNameStats(3072));
  int lines = 0;
  for (uint64_t i = 1; i <= 100000; ++i)
    lines += n::ShouldLogNameStats(i) ? 1 : 0;
  assert(lines == 7);  // 1024 to 65536
}

void TestDescribeNone() {
  const std::vector<std::string> lines =
      n::DescribeAllocations<Node>(nullptr, "DRED page fault: ", "freed");
  assert(lines.size() == 1 && lines[0] == "none");
}

void TestDescribeGroups() {
  // Four freed textures of one name (the old report: "unnamed (type 34)" four times), an unnamed
  // heap, and a node of a type the report has no word for.
  std::vector<Node> nodes(6);
  for (int i = 0; i < 4; ++i)
    nodes[i].ObjectNameA = "tex 2D 256x256x1 k_DXT1";
  nodes[4].ObjectNameA = nullptr;
  nodes[4].AllocationType = 25;
  nodes[5].ObjectNameW = L"odd";
  nodes[5].AllocationType = 999;
  const std::vector<std::string> lines =
      n::DescribeAllocations(Link(nodes), "DRED page fault: ", "freed");
  Print(lines);
  assert(lines.size() == 4);
  assert(lines[0] == "6 objects (3 names)");
  assert(lines[1] == "DRED page fault: freed: resource \"tex 2D 256x256x1 k_DXT1\" x4");
  assert(lines[2] == "DRED page fault: freed: heap \"unnamed\"");
  assert(lines[3] == "DRED page fault: freed: type 999 \"odd\"");

  // The same name with another type is another line.
  std::vector<Node> two(2);
  two[0].ObjectNameA = two[1].ObjectNameA = "shared memory 512M tiled";
  two[1].AllocationType = 25;
  const std::vector<std::string> split = n::DescribeAllocations(Link(two), "", "allocated");
  assert(split.size() == 3 && split[0] == "2 objects");

  // One object: no plural, no name count.
  std::vector<Node> one(1);
  one[0].ObjectNameA = "rt color 1280x720";
  const std::vector<std::string> single = n::DescribeAllocations(Link(one), "", "allocated");
  assert(single.size() == 2 && single[0] == "1 object" &&
         single[1] == "allocated: resource \"rt color 1280x720\"");
}

void TestDescribeOrder() {
  // DRED's order is kept (no ranges to sort by): the first node's name is the first line.
  std::vector<Node> nodes(3);
  nodes[0].ObjectNameA = "c";
  nodes[1].ObjectNameA = "a";
  nodes[2].ObjectNameA = "c";
  const std::vector<std::string> lines = n::DescribeAllocations(Link(nodes), "", "freed");
  assert(lines.size() == 3 && Has(lines[1], "\"c\" x2") && Has(lines[2], "\"a\""));
}

void TestDescribeCap() {
  // 5000 distinct names: 12 lines, then one with the count of the rest.
  std::vector<std::string> names;
  std::vector<Node> nodes(5000);
  names.reserve(nodes.size());
  for (size_t i = 0; i < nodes.size(); ++i) {
    names.push_back("upload page " + std::to_string(i));
  }
  for (size_t i = 0; i < nodes.size(); ++i) {
    nodes[i].ObjectNameA = names[i].c_str();
  }
  // Two more of the first name, after the cap: counted with it.
  std::vector<Node> more(2);
  more[0].ObjectNameA = more[1].ObjectNameA = names[0].c_str();
  nodes.insert(nodes.end(), more.begin(), more.end());
  const std::vector<std::string> lines = n::DescribeAllocations(Link(nodes), "P: ", "freed");
  Print({lines[0], lines[1], lines.back()});
  assert(lines.size() == 1 + 12 + 1);
  assert(lines[0] == "5002 objects (5000 names)");
  assert(lines[1] == "P: freed: resource \"upload page 0\" x3");
  assert(lines.back() == "P: freed: 4988 more objects not listed");

  // A smaller cap, and the rest counted in names too when some repeat.
  std::vector<Node> few(5);
  few[0].ObjectNameA = "a";
  few[1].ObjectNameA = "b";
  few[2].ObjectNameA = few[3].ObjectNameA = few[4].ObjectNameA = "c";
  n::ListLimits limits;
  limits.max_lines = 2;
  const std::vector<std::string> capped = n::DescribeAllocations(Link(few), "", "freed", limits);
  assert(capped.size() == 4);
  assert(capped.back() == "freed: 3 more objects (1 more name) not listed");

  // A list longer than max_nodes stops there (a broken list cannot keep the report going).
  std::vector<Node> loop(2);
  loop[0].ObjectNameA = "x";
  loop[1].ObjectNameA = "y";
  loop[0].pNext = &loop[1];
  loop[1].pNext = &loop[0];  // a cycle
  n::ListLimits small;
  small.max_nodes = 7;
  const std::vector<std::string> cut = n::DescribeAllocations(&loop[0], "", "freed", small);
  Print(cut);
  assert(cut.size() == 4);
  assert(cut[0] == "7 objects or more (2 names)");
  assert(cut[1] == "freed: resource \"x\" x4" && cut[2] == "freed: resource \"y\" x3");
  assert(cut[3] == "freed: list cut after 7 objects");
}

}  // namespace

int main() {
  TestFormat();
  TestWiden();
  TestTextureName();
  TestRenderTargetName();
  TestPoolNames();
  TestNodeName();
  TestTypeNames();
  TestNamesWanted();
  TestNameStatsLines();
  TestDescribeNone();
  TestDescribeGroups();
  TestDescribeOrder();
  TestDescribeCap();
  std::printf("d3d12_object_names_test: all passed\n");
  return 0;
}
