// FH1 picture-test aids (patch 0681, test only; FH1 native renderer R1, PR 0). Two environment
// variables, read once when the Vulkan command processor starts, both unset by default and never
// for play: unset, nothing of this exists (the command processor holds a null pointer).
//
// FORZA_TEST_PHOTO_LIVE=1: paused photo mode shows a held copy of the scene, not the live one:
// while the camera is still the game draws a stored picture (1E759000) into EDRAM with the pixel
// shader 765EC96F15343447 and resolves it over the scene's own resolve (WorldRender). A picture
// test there would compare the same held picture twice. With the switch the recorder drops that
// draw and the next resolve of the same frame, so the frame shows the scene drawn this frame.
//
// FORZA_TEST_DUMP_RESOLVE=<guest address> (hex, e.g. 1DAC5000 = WorldDepth): when the file
// resolve.trigger appears in FORZA_FRAMEDUMP_DIR (the folder the game's FORZA_SCREENSHOT_TRIGGER
// captures go to; /tmp when unset, which on Windows is \tmp on the current drive), the recorder
// deletes it, copies what each resolve to that address in the next frame wrote back from the GPU
// (waiting for it), and at that frame's swap
// writes each to forza_resolve_<address>_f<frame>_<n>.bin (n = its order in the frame from 0; the
// bytes as the resolve left them in guest memory, tiled, guest endianness, from the address to the
// end of its write, zero before its write), with a .json beside it naming that resolve's
// registers. The frame's files go to a fresh folder forza_resolve_<address>_f<frame>_0_capture_<k>
// in FORZA_FRAMEDUMP_DIR (k the first free number from 0), written as <that name>.partial and
// renamed when every file is written (PublishFrame), so a folder without .partial is complete.
// A frame can resolve to one address several times: FH1 resolves its pre-pass depth and its scene
// depth to WorldDepth (1DAC5000), and the post chain resolves a colour target there later. Render
// scale 1 only (the resolve is then in shared memory).
//
// This header is the part without the GPU, for tests/fh1_test_aids_test.cpp.
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace rex::graphics::fh1_test_aids {

// The pixel shader that draws photo mode's held copy into EDRAM (seen in an EDRAM trace of paused
// photo mode: the draw that reads the stored picture, 1E759000).
constexpr uint64_t kHeldPhotoCopyPixelShader = 0x765EC96F15343447ull;
// WorldRender, where FH1 resolves its scene, and where photo mode's held copy is resolved over it.
constexpr uint32_t kSceneResolveBase = 0x1C4E1000u;

// FORZA_TEST_PHOTO_LIVE: on only for the value "1".
inline bool ParseOn(const char* value) {
  return value && value[0] == '1' && value[1] == '\0';
}

// FORZA_TEST_DUMP_RESOLVE: 1-8 hex digits, an optional 0x, not 0. Anything else is refused (the
// caller logs it and leaves the dump off).
inline bool ParseGuestAddress(const char* value, uint32_t* address) {
  if (!value)
    return false;
  if (value[0] == '0' && (value[1] == 'x' || value[1] == 'X'))
    value += 2;
  uint32_t result = 0;
  int digits = 0;
  for (; *value; ++value) {
    const char c = *value;
    uint32_t d;
    if (c >= '0' && c <= '9') {
      d = uint32_t(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      d = uint32_t(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
      d = uint32_t(c - 'A' + 10);
    } else {
      return false;
    }
    if (++digits > 8)
      return false;
    result = (result << 4) | d;
  }
  if (!digits || !result)
    return false;
  *address = result;
  return true;
}

// FORZA_TEST_PHOTO_LIVE on the recorder: a draw with the held copy's pixel shader is dropped and
// so is the next resolve of the same frame (in FH1 the held copy's resolve follows its draw). A
// held-copy draw left without a resolve at the swap is counted, not carried into the next frame.
// The rule drops the next resolve whatever its destination, so each dropped resolve's destination
// is checked against the scene's: one that goes elsewhere is counted (the held picture may then
// have stayed), and a harness asserts that count is 0.
class PhotoLive {
 public:
  // What the recorder does with a resolve.
  struct ResolveVerdict {
    bool drop = false;             // drop this resolve
    bool first = false;            // the first resolve dropped: log it in full
    bool first_elsewhere = false;  // the first dropped resolve not to kSceneResolveBase: warn
  };

  // True: drop this draw.
  bool Draw(uint64_t pixel_shader_hash) {
    if (pixel_shader_hash != kHeldPhotoCopyPixelShader)
      return false;
    resolve_pending_ = true;
    ++draws_dropped_;
    return true;
  }
  // dest_base: the resolve's RB_COPY_DEST_BASE.
  ResolveVerdict Resolve(uint32_t dest_base) {
    ResolveVerdict verdict;
    if (!resolve_pending_)
      return verdict;
    resolve_pending_ = false;
    verdict.drop = true;
    verdict.first = ++resolves_dropped_ == 1;
    if (dest_base != kSceneResolveBase) {
      verdict.first_elsewhere = ++dropped_elsewhere_ == 1;
    }
    return verdict;
  }
  void Swap() {
    if (resolve_pending_)
      ++unpaired_;
    resolve_pending_ = false;
  }
  uint64_t draws_dropped() const { return draws_dropped_; }
  uint64_t resolves_dropped() const { return resolves_dropped_; }
  // Dropped resolves whose destination was not kSceneResolveBase (0 when the rule held).
  uint64_t dropped_elsewhere() const { return dropped_elsewhere_; }
  uint64_t unpaired() const { return unpaired_; }

 private:
  bool resolve_pending_ = false;
  uint64_t draws_dropped_ = 0;
  uint64_t resolves_dropped_ = 0;
  uint64_t dropped_elsewhere_ = 0;
  uint64_t unpaired_ = 0;
};

// FORZA_TEST_DUMP_RESOLVE's steps: a trigger seen at a swap arms the next frame; while armed,
// each resolve to the address is copied; the swap that ends the armed frame writes the copies (if
// any) and disarms. A resolve to the address that could not be copied (render scale above 1, no
// readback buffer, the GPU wait failed) is logged where it happens; the swap then says that none
// was copied, not that there was none.
class ResolveDump {
 public:
  explicit ResolveDump(uint32_t address) : address_(address) {}
  uint32_t address() const { return address_; }
  bool armed() const { return armed_; }

  // At a resolve: true when it must be copied.
  bool Wants(uint32_t dest_base) const { return armed_ && dest_base == address_; }
  // A wanted resolve was seen (Matched), and its copy made (Copied).
  void Matched() { matched_ = true; }
  template <typename Copy>
  void CopyIfHostVisible(bool visible, Copy copy) {
    if (visible) {
      copy();
      copied_ = true;
    }
  }

  enum class SwapAction { kNone, kWrite, kWriteNothingResolved, kWriteNothingCopied };
  // At a swap, trigger_seen = the trigger file was there (and was deleted). kWrite: write the
  // copies; kWriteNothingResolved: the armed frame had no resolve to the address (log it);
  // kWriteNothingCopied: it had, but none could be copied (log it).
  SwapAction Swap(bool trigger_seen) {
    SwapAction action = SwapAction::kNone;
    if (armed_) {
      action = copied_    ? SwapAction::kWrite
               : matched_ ? SwapAction::kWriteNothingCopied
                          : SwapAction::kWriteNothingResolved;
    }
    armed_ = trigger_seen;
    matched_ = false;
    copied_ = false;
    return action;
  }

 private:
  uint32_t address_;
  bool armed_ = false;
  bool matched_ = false;
  bool copied_ = false;
};

// Where a resolve's write lands in its dump (which starts at the address): the part of
// [written_address, + written_length) at or after the address. False when none of it is.
inline bool DumpPlace(uint32_t address, uint32_t written_address, uint32_t written_length,
                      uint32_t* source_skip, uint32_t* offset, uint32_t* length) {
  const uint64_t begin = written_address, end = uint64_t(written_address) + written_length;
  if (end <= address)
    return false;
  const uint64_t from = begin < address ? address : begin;
  *source_skip = uint32_t(from - begin);
  *offset = uint32_t(from - address);
  *length = uint32_t(end - from);
  return true;
}

// RB_COPY_CONTROL's source select: 0-3 a colour render target, 4 and above the depth one.
inline bool SourceIsDepth(uint32_t copy_control) {
  return (copy_control & 7u) >= 4;
}

// What the .json beside a dump says: the resolve's registers as the guest set them, and the range
// of guest memory its copy covers (the .bin runs from the address to the end of that range).
struct DumpInfo {
  uint64_t frame = 0;
  uint32_t index = 0;    // the resolve's order among the frame's resolves to the address
  uint32_t address = 0;  // RB_COPY_DEST_BASE
  // The range the resolve's copy covers, from its first byte at or after the address: the tiled
  // extent of the destination rectangle, so it can hold bytes outside the rectangle (left as they
  // were in guest memory), not only the pixels the resolve wrote.
  uint32_t written_address = 0;
  uint32_t written_length = 0;
  uint32_t copy_control = 0;   // RB_COPY_CONTROL (source select: 0-3 colour, 4 depth)
  uint32_t dest_info = 0;      // RB_COPY_DEST_INFO (format, endian, array, slice, number)
  uint32_t dest_pitch = 0;     // RB_COPY_DEST_PITCH (pitch and height in pixels)
  uint32_t window_offset = 0;  // PA_SC_WINDOW_OFFSET (a tile's resolve)
  // The source render target's RB_COLOR*_INFO (the one the source select names) or RB_DEPTH_INFO.
  uint32_t source_info = 0;
  uint32_t resolves = 0;  // resolves to the address in the armed frame
};

inline std::string DumpStem(uint32_t address, uint64_t frame, uint32_t index) {
  char name[80];
  std::snprintf(name, sizeof(name), "forza_resolve_%08X_f%llu_%u", address,
                static_cast<unsigned long long>(frame), index);
  return name;
}

// Reserve a sibling staging directory exclusively. Only a completed, closed frame is
// renamed into view. A repeated frame number (including across game runs) gets a new path.
template <typename WriteFrame>
std::filesystem::path PublishFrame(const std::filesystem::path& root, const std::string& stem,
                                   WriteFrame write_frame) {
  namespace fs = std::filesystem;
  std::error_code ec;
  for (uint32_t n = 0;; ++n) {
    const auto dest = root / (stem + "_capture_" + std::to_string(n));
    const auto stage = root / (dest.filename().string() + ".partial");
    if (fs::exists(dest, ec))
      continue;
    if (ec)
      return {};
    if (!fs::create_directory(stage, ec)) {
      if (!ec || ec == std::errc::file_exists)
        continue;
      return {};
    }
    // Another writer may have renamed its staging directory just before our reservation.
    if (fs::exists(dest, ec)) {
      fs::remove(stage, ec);
      if (ec)
        return {};
      continue;
    }
    if (!ec && write_frame(stage)) {
      fs::rename(stage, dest, ec);
      if (!ec)
        return dest;
    }
    fs::remove_all(stage, ec);
    return {};
  }
}

inline bool WriteDumpFile(const std::filesystem::path& path, const void* data, size_t size) {
  std::ofstream out(path, std::ios::binary);
  out.write(static_cast<const char*>(data), size);
  out.close();
  return bool(out);
}

// The .json's decoded fields: pitch and height from RB_COPY_DEST_PITCH, format (xenos
// ColorFormat) and endian from RB_COPY_DEST_INFO, source_format from the source's info register
// (colour: xenos ColorRenderTargetFormat; depth: 0 D24S8, 1 D24FS8). A resolve's destination is
// always tiled ("tiled": true, for the reader's sake).
inline std::string DumpJson(const DumpInfo& d) {
  const bool depth = SourceIsDepth(d.copy_control);
  const uint32_t source_format = (d.source_info >> 16) & (depth ? 1u : 0xFu);
  char text[896];
  std::snprintf(
      text, sizeof(text),
      "{\"frame\": %llu, \"index\": %u, \"address\": \"%08X\", \"written_address\": \"%08X\", "
      "\"written_length\": %u, \"source\": \"%s\", \"copy_control\": \"%08X\", "
      "\"dest_info\": \"%08X\", \"dest_pitch\": \"%08X\", \"window_offset\": \"%08X\", "
      "\"source_info\": \"%08X\", \"source_format\": %u, \"tiled\": true, "
      "\"pitch\": %u, \"height\": %u, \"format\": %u, \"endian\": %u, "
      "\"resolves_in_frame\": %u}\n",
      static_cast<unsigned long long>(d.frame), d.index, d.address, d.written_address,
      d.written_length, depth ? "depth" : "color", d.copy_control, d.dest_info, d.dest_pitch,
      d.window_offset, d.source_info, source_format, d.dest_pitch & 0x3FFFu,
      (d.dest_pitch >> 16) & 0x3FFFu, (d.dest_info >> 7) & 0x3Fu, d.dest_info & 7u, d.resolves);
  return text;
}

}  // namespace rex::graphics::fh1_test_aids
