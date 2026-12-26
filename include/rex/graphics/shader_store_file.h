// Read a shareable Xenos shader store before appending newly encountered shaders.
#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace rex::graphics::shader_store_file {

// load validates the record's microcode hash before accepting it.
template <typename Record, typename Load, typename Truncate>
bool Prepare(std::FILE* file, const std::array<uint32_t, 2>& expected, Load load, Truncate truncate) {
  // Darwin opens an existing "a+b" stream at EOF. Start the reader at byte zero
  // and bound untrusted record lengths by the actual file size before allocating.
  if (std::fseek(file, 0, SEEK_END) != 0) return false;
  const long file_size = std::ftell(file);
  if (file_size < 0 || std::fseek(file, 0, SEEK_SET) != 0) return false;
  std::array<uint32_t, 2> header{};
  if (std::fread(header.data(), sizeof(header), 1, file) != 1 || header != expected) {
    return !std::ferror(file) && truncate(file, 0) &&
           std::fwrite(expected.data(), sizeof(expected), 1, file) == 1 && std::fflush(file) == 0;
  }
  uint64_t valid_bytes = sizeof(header);
  const uint64_t end = uint64_t(file_size);
  std::vector<uint32_t> ucode;
  while (valid_bytes <= end && end - valid_bytes >= sizeof(Record)) {
    Record record;
    if (std::fread(&record, sizeof(record), 1, file) != 1) break;
    const size_t count = record.ucode_dword_count;
    if (count > (end - valid_bytes - sizeof(record)) / sizeof(uint32_t)) break;
    ucode.resize(count);
    if (count && std::fread(ucode.data(), sizeof(uint32_t), count, file) != count) break;
    if (!load(record, ucode)) break;
    valid_bytes += sizeof(record) + count * sizeof(uint32_t);
  }
  // A read error may hide good records. Only repair a proven invalid tail.
  if (std::ferror(file)) return false;
  if (valid_bytes < end) return truncate(file, valid_bytes);
  return std::fseek(file, 0, SEEK_END) == 0;  // switch the update stream back to writing
}

}  // namespace rex::graphics::shader_store_file
