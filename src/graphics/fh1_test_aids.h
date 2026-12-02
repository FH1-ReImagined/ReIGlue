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
// captures go to; /tmp when unset), the recorder deletes it, copies what each resolve to that
// address in the next frame wrote back from the GPU (waiting for it), and at that frame's swap
// writes each to forza_resolve_<address>_f<frame>_<n>.bin in the same folder (n = its order in
// the frame from 0; the bytes as the resolve left them in guest memory, tiled, guest endianness,
// from the address to the end of its write, zero before its write), with a .json beside it
// naming that resolve's registers. A frame can resolve to one address several times: FH1 resolves
// its pre-pass depth and its scene depth to WorldDepth (1DAC5000), and the post chain resolves a
// colour target there later. Render scale 1 only (the resolve is then in shared memory).
//
// This header is the part without the GPU, for tests/fh1_test_aids_test.cpp.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace rex::graphics::fh1_test_aids {

// The pixel shader that draws photo mode's held copy into EDRAM (R1 design fact 8).
constexpr uint64_t kHeldPhotoCopyPixelShader = 0x765EC96F15343447ull;

// FORZA_TEST_PHOTO_LIVE: on only for the value "1".
inline bool ParseOn(const char* value) {
  return value && value[0] == '1' && value[1] == '\0';
}

// FORZA_TEST_DUMP_RESOLVE: 1-8 hex digits, an optional 0x, not 0. Anything else is refused (the
// caller logs it and leaves the dump off).
inline bool ParseGuestAddress(const char* value, uint32_t* address) {
  if (!value) return false;
  if (value[0] == '0' && (value[1] == 'x' || value[1] == 'X')) value += 2;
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
    if (++digits > 8) return false;
    result = (result << 4) | d;
  }
  if (!digits || !result) return false;
  *address = result;
  return true;
}

// FORZA_TEST_PHOTO_LIVE on the recorder: a draw with the held copy's pixel shader is dropped and
// so is the next resolve of the same frame (d4206 / d4207 in the R1 step 0 trace: the resolve
// follows the draw). A held-copy draw left without a resolve at the swap is counted, not carried
// into the next frame.
class PhotoLive {
 public:
  // True: drop this draw.
  bool Draw(uint64_t pixel_shader_hash) {
    if (pixel_shader_hash != kHeldPhotoCopyPixelShader) return false;
    resolve_pending_ = true;
    ++draws_dropped_;
    return true;
  }
  // True: drop this resolve.
  bool Resolve() {
    if (!resolve_pending_) return false;
    resolve_pending_ = false;
    ++resolves_dropped_;
    return true;
  }
  void Swap() {
    if (resolve_pending_) ++unpaired_;
    resolve_pending_ = false;
  }
  uint64_t draws_dropped() const { return draws_dropped_; }
  uint64_t resolves_dropped() const { return resolves_dropped_; }
  uint64_t unpaired() const { return unpaired_; }

 private:
  bool resolve_pending_ = false;
  uint64_t draws_dropped_ = 0;
  uint64_t resolves_dropped_ = 0;
  uint64_t unpaired_ = 0;
};

// FORZA_TEST_DUMP_RESOLVE's steps: a trigger seen at a swap arms the next frame; while armed,
// each resolve to the address is copied; the swap that ends the armed frame writes the copies (if
// any) and disarms.
class ResolveDump {
 public:
  explicit ResolveDump(uint32_t address) : address_(address) {}
  uint32_t address() const { return address_; }
  bool armed() const { return armed_; }

  // At a resolve: true when it must be copied.
  bool Wants(uint32_t dest_base) const { return armed_ && dest_base == address_; }
  void Copied() { copied_ = true; }

  enum class SwapAction { kNone, kWrite, kWriteNothingResolved };
  // At a swap, trigger_seen = the trigger file was there (and was deleted). kWrite: write the
  // copies; kWriteNothingResolved: the armed frame had no resolve to the address (log it).
  SwapAction Swap(bool trigger_seen) {
    SwapAction action = SwapAction::kNone;
    if (armed_) action = copied_ ? SwapAction::kWrite : SwapAction::kWriteNothingResolved;
    armed_ = trigger_seen;
    copied_ = false;
    return action;
  }

 private:
  uint32_t address_;
  bool armed_ = false;
  bool copied_ = false;
};

// Where a resolve's write lands in its dump (which starts at the address): the part of
// [written_address, + written_length) at or after the address. False when none of it is.
inline bool DumpPlace(uint32_t address, uint32_t written_address, uint32_t written_length,
                      uint32_t* source_skip, uint32_t* offset, uint32_t* length) {
  const uint64_t begin = written_address, end = uint64_t(written_address) + written_length;
  if (end <= address) return false;
  const uint64_t from = begin < address ? address : begin;
  *source_skip = uint32_t(from - begin);
  *offset = uint32_t(from - address);
  *length = uint32_t(end - from);
  return true;
}

// What the .json beside a dump says: the resolve's registers as the guest set them, and the bytes
// it wrote (the .bin runs from the address to the end of the write).
struct DumpInfo {
  uint64_t frame = 0;
  uint32_t index = 0;            // the resolve's order among the frame's resolves to the address
  uint32_t address = 0;          // RB_COPY_DEST_BASE
  uint32_t written_address = 0;  // first byte it wrote (at or after address)
  uint32_t written_length = 0;
  uint32_t copy_control = 0;     // RB_COPY_CONTROL (source select: 0-3 colour, 4 depth)
  uint32_t dest_info = 0;        // RB_COPY_DEST_INFO (format, endian, array, slice, number)
  uint32_t dest_pitch = 0;       // RB_COPY_DEST_PITCH (pitch and height in pixels)
  uint32_t window_offset = 0;    // PA_SC_WINDOW_OFFSET (a tile's resolve)
  uint32_t resolves = 0;         // resolves to the address in the armed frame
};

inline std::string DumpStem(uint32_t address, uint64_t frame, uint32_t index) {
  char name[80];
  std::snprintf(name, sizeof(name), "forza_resolve_%08X_f%llu_%u", address,
                static_cast<unsigned long long>(frame), index);
  return name;
}

inline std::string DumpJson(const DumpInfo& d) {
  const uint32_t source_select = d.copy_control & 7u;
  char text[768];
  std::snprintf(
      text, sizeof(text),
      "{\"frame\": %llu, \"index\": %u, \"address\": \"%08X\", \"written_address\": \"%08X\", "
      "\"written_length\": %u, \"source\": \"%s\", \"copy_control\": \"%08X\", "
      "\"dest_info\": \"%08X\", \"dest_pitch\": \"%08X\", \"window_offset\": \"%08X\", "
      "\"pitch\": %u, \"height\": %u, \"format\": %u, \"endian\": %u, "
      "\"resolves_in_frame\": %u}\n",
      static_cast<unsigned long long>(d.frame), d.index, d.address, d.written_address,
      d.written_length, source_select >= 4 ? "depth" : "color", d.copy_control, d.dest_info,
      d.dest_pitch, d.window_offset, d.dest_pitch & 0x3FFFu, (d.dest_pitch >> 16) & 0x3FFFu,
      (d.dest_info >> 7) & 0x3Fu, d.dest_info & 7u, d.resolves);
  return text;
}

}  // namespace rex::graphics::fh1_test_aids
