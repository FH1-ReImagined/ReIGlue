#pragma once
// FH1 (#1093): names for Direct3D 12 objects, and the device-lost report's page fault lists.
//
// On an Intel UHD laptop with Intel's 2020 driver the Direct3D 12 renderer lost the device with a
// GPU page fault, and DRED (Device Removed Extended Data, on by default through
// gpu_device_lost_breadcrumbs) said what was at the fault address only as
// "freed there lately: unnamed (type 34)": a resource, but which one could not be told. Most
// resources (textures, buffers, pool pages, heaps) had no name, and the report read only the
// narrow name (ObjectNameA), while the objects that did have one (render targets, the EDRAM
// buffer, the pipelines) had a wide one, set with SetName: so "unnamed" did not rule those out
// either. Every object that can be in DRED's page fault lists (the resources, heaps, descriptor
// heaps, pipeline states, command queue, allocators and lists, fences and query heaps) now gets a
// short ASCII name when it is created: the kind of object, what it is for and the facts that tell
// two of them apart (for a texture its guest address, size, format and mips; for a render target
// its size, format, samples and key; for a pooled page its pool and index), and the report reads
// the wide name when there is no narrow one (NodeName). The names are set only while DRED or the
// debug layer is on and d3d12_object_names (default on) is on (NamesWanted,
// rex::ui::d3d12::util::AreObjectNamesEnabled). Render targets and the objects that already had
// names (the EDRAM buffer, the guest and render target cache pipelines) are named always, as
// before.
//
// Formatting is std::vsnprintf into a fixed buffer on the stack (Name), no heap allocation. While
// names are on, the time spent building and setting them is counted (util::ObjectNameScope,
// SetObjectNameF), and logged when the count of names reaches 1024, 2048, 4096 and so on
// (ShouldLogNameStats), and in the device-lost report. Not at shutdown: a window close ends the
// process with a hard exit before the GPU shuts down.
//
// DescribeAllocations puts one of DRED's page fault lists in words for the log: one line per
// distinct name and type (with a count when the same one is listed more than once), in DRED's
// order, at most a given number of lines and then the count of the rest. DRED gives no address
// ranges for the nodes; its lists already hold only the allocations whose range contains the
// faulting address.
//
// Free of the Windows headers (the node is a template parameter with DRED's field names) so that
// tests/d3d12_object_names_test.cpp can test it on every platform.

#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#if defined(__GNUC__) || defined(__clang__)
#define FH1_OBJECT_NAMES_PRINTF(format_index, first_arg) \
  __attribute__((format(printf, format_index, first_arg)))
#else
#define FH1_OBJECT_NAMES_PRINTF(format_index, first_arg)
#endif

namespace rex::ui::d3d12::object_names {

// The longest name, in characters without the terminator. Longer text is cut.
inline constexpr size_t kMaxLength = 127;

struct Name {
  char text[kMaxLength + 1] = {};
  size_t length = 0;
  const char* c_str() const { return text; }
};

// Every character outside printable ASCII becomes '?', so that a name is plain ASCII whatever
// a format string or a format name holds.
inline void MakeAscii(char* text, size_t length) {
  for (size_t i = 0; i < length; ++i) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c < 0x20 || c > 0x7E) {
      text[i] = '?';
    }
  }
}

FH1_OBJECT_NAMES_PRINTF(1, 0) inline Name FormatV(const char* format, va_list args) {
  Name name;
  if (!format) {
    return name;
  }
  const int written = std::vsnprintf(name.text, sizeof(name.text), format, args);
  if (written <= 0) {
    name.text[0] = '\0';
    return name;
  }
  name.length = size_t(written) < kMaxLength ? size_t(written) : kMaxLength;
  name.text[name.length] = '\0';
  MakeAscii(name.text, name.length);
  return name;
}

FH1_OBJECT_NAMES_PRINTF(1, 2) inline Name Format(const char* format, ...) {
  va_list args;
  va_start(args, format);
  Name name = FormatV(format, args);
  va_end(args);
  return name;
}

// ASCII to the wide string ID3D12Object::SetName takes (UTF-16 code units on Windows). Writes at
// most out_count - 1 characters and the terminator; returns the characters written.
inline size_t Widen(const char* text, wchar_t* out, size_t out_count) {
  if (!out || !out_count) {
    return 0;
  }
  size_t i = 0;
  if (text) {
    for (; text[i] && i + 1 < out_count; ++i) {
      const unsigned char c = static_cast<unsigned char>(text[i]);
      out[i] = (c >= 0x20 && c <= 0x7E) ? wchar_t(c) : wchar_t('?');
    }
  }
  out[i] = 0;
  return i;
}

// A guest texture of the texture cache.
struct TextureFacts {
  const char* dimension = "2D";                             // TextureKey::GetLogDimensionName
  uint32_t width = 0, height = 0, depth_or_array_size = 1;  // guest size
  const char* format = nullptr;                             // FormatInfo name, k_8_8_8_8
  uint32_t mip_levels = 1;
  uint32_t base_address = 0, mip_address = 0;  // guest physical
  bool tiled = false, packed_mips = false, signed_separate = false;
  bool scaled = false;                       // a resolution-scaled resolve target
  uint32_t host_width = 0, host_height = 0;  // the host texture's size when scaled
  bool as_2d = false;                        // the 2D copy of a 3D texture
};

// "tex 2D 512x256x1 k_DXT4_5 mips10 base 0x1A2B3000 mip 0x1A2F3000 tiled packed"; a scaled one
// ends with "scaled 1024x512" (the host size), the 2D copy of a 3D texture starts "tex 3D-as-2D".
inline Name TextureName(const TextureFacts& f) {
  char scaled[32] = "";
  if (f.scaled) {
    std::snprintf(scaled, sizeof(scaled), " scaled %ux%u", unsigned(f.host_width),
                  unsigned(f.host_height));
  }
  return Format("tex %s %ux%ux%u %s mips%u base 0x%08X mip 0x%08X %s%s%s%s",
                f.as_2d ? "3D-as-2D" : (f.dimension ? f.dimension : "?"), unsigned(f.width),
                unsigned(f.height), unsigned(f.depth_or_array_size),
                f.format ? f.format : "unknown", unsigned(f.mip_levels), unsigned(f.base_address),
                unsigned(f.mip_address), f.tiled ? "tiled" : "linear",
                f.packed_mips ? " packed" : "", f.signed_separate ? " signed" : "", scaled);
}

// A render target of the render target cache, with host render targets.
struct RenderTargetFacts {
  bool depth = false;
  uint32_t width = 0, height = 0;  // host size, the draw resolution scale applied
  uint32_t samples = 1;            // host samples
  const char* format = nullptr;    // guest format name
  uint32_t key = 0;                // RenderTargetKey::key
  uint32_t base_tiles = 0, pitch_tiles = 0;
};

// "rt color 1280x720 s1 k_8_8_8_8 key 0x0028A000 base 0t pitch 80t".
inline Name RenderTargetName(const RenderTargetFacts& f) {
  return Format("rt %s %ux%u s%u %s key 0x%08X base %ut pitch %ut", f.depth ? "depth" : "color",
                unsigned(f.width), unsigned(f.height), unsigned(f.samples),
                f.format ? f.format : "unknown", unsigned(f.key), unsigned(f.base_tiles),
                unsigned(f.pitch_tiles));
}

// A page of a pool, numbered in creation order from 0: "constants upload page 3 1024K".
inline Name PoolPageName(const char* pool, uint32_t index, uint64_t bytes) {
  if (bytes >= 1024 && !(bytes & 1023)) {
    return Format("%s page %u %lluK", pool ? pool : "pool", unsigned(index),
                  static_cast<unsigned long long>(bytes >> 10));
  }
  return Format("%s page %u %llu", pool ? pool : "pool", unsigned(index),
                static_cast<unsigned long long>(bytes));
}

// A descriptor heap of a pool, numbered in creation order from 0, with its size in descriptors:
// "view heap page 2 32768".
inline Name DescriptorPageName(const char* pool, uint32_t index, uint32_t descriptors) {
  return Format("%s page %u %u", pool ? pool : "descriptors", unsigned(index),
                unsigned(descriptors));
}

// Whether objects get names: only where something reports them (DRED, or the debug layer's
// messages), and not when the d3d12_object_names setting turns them off.
constexpr bool NamesWanted(bool names_setting, bool debug_layer, bool dred_enabled) {
  return names_setting && (debug_layer || dred_enabled);
}

// The counts of names at which the naming time is logged: 1024 and every power of two after.
constexpr bool ShouldLogNameStats(uint64_t names_set) {
  return names_set >= 1024 && !(names_set & (names_set - 1));
}

// D3D12_DRED_ALLOCATION_TYPE in words.
inline const char* AllocationTypeName(uint32_t type) {
  switch (type) {
    case 19:
      return "command queue";
    case 20:
      return "command allocator";
    case 21:
      return "pipeline state";
    case 22:
      return "command list";
    case 23:
      return "fence";
    case 24:
      return "descriptor heap";
    case 25:
      return "heap";
    case 27:
      return "query heap";
    case 28:
      return "command signature";
    case 29:
      return "pipeline library";
    case 34:
      return "resource";
    case 35:
      return "pass";
    case 42:
      return "state object";
    default:
      return nullptr;
  }
}

// D3D12_DRED_DEVICE_STATE in words.
inline const char* DeviceStateName(uint32_t state) {
  switch (state) {
    case 3:
      return "hung";
    case 6:
      return "fault";
    case 7:
      return "page fault";
    default:
      return "unknown";
  }
}

// A name DRED gives as narrow and wide text, either of which may be null: the narrow one if it is
// there, else the wide one (characters outside printable ASCII as '?'), else "unnamed".
inline std::string NodeName(const char* name_a, const wchar_t* name_w) {
  std::string out;
  if (name_a && *name_a) {
    for (size_t i = 0; name_a[i] && i < 256; ++i) {
      const unsigned char c = static_cast<unsigned char>(name_a[i]);
      out += (c >= 0x20 && c <= 0x7E) ? char(c) : '?';
    }
  } else if (name_w && *name_w) {
    for (size_t i = 0; name_w[i] && i < 256; ++i) {
      const uint32_t c = uint32_t(name_w[i]);
      out += (c >= 0x20 && c <= 0x7E) ? char(c) : '?';
    }
  }
  return out.empty() ? std::string("unnamed") : out;
}

struct ListLimits {
  // Lines with a node, at most; then one line with the count of the rest.
  size_t max_lines = 12;
  // Nodes read, at most, so that a broken list cannot keep the report going.
  size_t max_nodes = 65536;
};

// One of DRED's page fault lists (pHeadExistingAllocationNode or pHeadRecentFreedAllocationNode;
// Node has ObjectNameA, ObjectNameW, AllocationType and pNext) as log lines:
//   <prefix><what>: resource "tex 2D 256x256x1 ..." x3
//   <prefix><what>: 40 more objects (7 more names) not listed
// The first line is the summary for the caller's own line: "none", or "N objects" with
// "(M names)" when some are listed more than once.
template <typename Node>
std::vector<std::string> DescribeAllocations(const Node* head, const char* prefix, const char* what,
                                             const ListLimits& limits = {}) {
  struct Group {
    std::string name;
    uint32_t type;
    size_t count;
  };
  std::vector<Group> groups;
  std::unordered_map<std::string, size_t> group_index;
  size_t nodes = 0;
  bool cut = false;
  for (const Node* node = head; node; node = node->pNext) {
    if (nodes >= limits.max_nodes) {
      cut = true;
      break;
    }
    ++nodes;
    const uint32_t type = uint32_t(node->AllocationType);
    std::string name = NodeName(node->ObjectNameA, node->ObjectNameW);
    std::string key = std::to_string(type) + '\n' + name;
    auto it = group_index.find(key);
    if (it != group_index.end()) {
      ++groups[it->second].count;
      continue;
    }
    group_index.emplace(std::move(key), groups.size());
    groups.push_back(Group{std::move(name), type, 1});
  }

  std::vector<std::string> lines;
  if (!nodes) {
    lines.emplace_back("none");
    return lines;
  }
  std::string summary = std::to_string(nodes) + (nodes == 1 ? " object" : " objects");
  if (cut) {
    summary += " or more";
  }
  if (groups.size() != nodes) {
    summary += " (" + std::to_string(groups.size()) + (groups.size() == 1 ? " name)" : " names)");
  }
  lines.push_back(std::move(summary));

  const std::string head_text = std::string(prefix ? prefix : "") + (what ? what : "") + ": ";
  const size_t shown = groups.size() < limits.max_lines ? groups.size() : limits.max_lines;
  size_t shown_nodes = 0;
  for (size_t i = 0; i < shown; ++i) {
    const Group& group = groups[i];
    std::string line = head_text;
    const char* type_name = AllocationTypeName(group.type);
    line += type_name ? std::string(type_name) : "type " + std::to_string(group.type);
    line += " \"" + group.name + "\"";
    if (group.count > 1) {
      line += " x" + std::to_string(group.count);
    }
    lines.push_back(std::move(line));
    shown_nodes += group.count;
  }
  if (shown < groups.size()) {
    const size_t rest_nodes = nodes - shown_nodes;
    const size_t rest_groups = groups.size() - shown;
    std::string line = head_text + std::to_string(rest_nodes) +
                       (rest_nodes == 1 ? " more object" : " more objects");
    if (rest_groups != rest_nodes) {
      line +=
          " (" + std::to_string(rest_groups) + (rest_groups == 1 ? " more name)" : " more names)");
    }
    line += " not listed";
    lines.push_back(std::move(line));
  }
  if (cut) {
    lines.push_back(head_text + "list cut after " + std::to_string(limits.max_nodes) + " objects");
  }
  return lines;
}

}  // namespace rex::ui::d3d12::object_names
