// ReIGlue 1260 (FH1 #1032): resolve copy pipelines specialized for one kind of resolve.
//
// The resolve copy shaders (src/graphics/shaders/vulkan_spirv/resolve_*_cs.h, built from Xenia's
// resolve shaders) read the resolve's format, MSAA, endianness, pitch and sample selection from
// push constants and branch on them for every pixel. A specialized pipeline gets the same SPIR-V
// with one change: a use of a push constant word whose result depends only on the bits of
// kSpecializedBits for that word reads a specialization constant instead of the push constant.
// The driver then folds those fields to constants and drops the code of the other kinds.
//
// Why the result is the same as the generic pipeline's: a pipeline is only used for a dispatch
// whose words have exactly its key's bits (Key::bits = word & kSpecializedBits), and every use
// that reads the specialization constant depends on no other bit of the word (a demanded-bits
// analysis, conservative: anything it does not understand demands every bit, and then the use
// keeps reading the push constant). With the specialization constant kSpecIdEnable false (its
// default), every use reads the push constant, as before.
//
// The idea of specializing the resolve pipelines is Pinyon Shift's (ShiftGlue 38d55bc, 3d69b06,
// Brandon G. Neri; see NOTICE). Their resolve shaders are their own and were compiled with
// specialization constants; this file rewrites Xenia's precompiled SPIR-V instead.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rex::graphics::vulkan::resolve_specialization {

// The push constant words a specialized pipeline may take as constants, in the order of
// draw_util::ResolveCopyShaderConstants (dest_base, the fifth word of the unscaled shaders, is
// never specialized: it changes with every destination).
inline constexpr uint32_t kWordCount = 4;
inline constexpr std::array<uint32_t, kWordCount> kSpecializedBits = {
    // ResolveEdramInfo: all but base_tiles (bits 13:23), which changes with the render target.
    // Pitch, MSAA, depth, format, 64bpp and the half-pixel fill are the kind.
    ~UINT32_C(0x00FFE000),
    // ResolveCoordinateInfo: the draw resolution scale (bits 16:21). The offsets and the width
    // (bits 0:15) change with the rectangle.
    UINT32_C(0x003F0000),
    // RB_COPY_DEST_INFO: all but copy_dest_exp_bias (bits 16:21), as Pinyon Shift keeps it.
    // Endianness, array, slice, format, number format and the red/blue swap are the kind.
    ~UINT32_C(0x003F0000),
    // ResolveCopyDestCoordinateInfo: copy_sample_select (bits 28:30). The destination pitch,
    // height and offsets change with the texture.
    UINT32_C(0x70000000),
};

// The copy shaders that get specialized pipelines: the fast ones (ResolveCopyShaderIndex
// kFast32bpp1x2xMSAA to kFast64bpp4xMSAA), which only move bits and have no float math at all.
// The full ones convert formats through float math. Specialized, the shader compiler sees the
// format's float constants together where the generic shader has a branch between them, and may
// fold them differently: lavapipe and RADV gave 1 unit in the last place in 5-bit channels, and
// with every float operation exact (NoContraction), other signs of NaN. Not bit-identical, so
// they always use the generic pipeline.
inline constexpr uint32_t kShaderCount = 4;

// Specialization constant IDs: a bool that turns the specialized reads on, then one uint32 per
// push constant word (its kSpecializedBits).
inline constexpr uint32_t kSpecIdEnable = 0;
inline constexpr uint32_t kSpecIdWordFirst = 1;
inline constexpr uint32_t kSpecConstantCount = 1 + kWordCount;

struct Key {
  // draw_util::ResolveCopyShaderIndex.
  uint32_t shader = 0;
  std::array<uint32_t, kWordCount> bits = {};

  bool operator==(const Key& other) const {
    return shader == other.shader && bits == other.bits;
  }
  bool operator!=(const Key& other) const { return !(*this == other); }
  struct Hasher {
    size_t operator()(const Key& key) const {
      uint64_t hash = 0xCBF29CE484222325ull ^ key.shader;
      for (uint32_t word : key.bits) {
        hash = (hash ^ word) * 0x100000001B3ull;
      }
      return size_t(hash ^ (hash >> 32));
    }
  };
};

// `words`: the first kWordCount 32-bit words of the dispatch's push constants.
inline Key MakeKey(uint32_t shader, const uint32_t* words) {
  Key key;
  key.shader = shader;
  for (uint32_t i = 0; i < kWordCount; ++i) {
    key.bits[i] = words[i] & kSpecializedBits[i];
  }
  return key;
}

// The values of the specialization constants for the key, in SpecId order (each 4 bytes; the
// bool as a VkBool32).
inline std::array<uint32_t, kSpecConstantCount> SpecializationData(const Key& key) {
  std::array<uint32_t, kSpecConstantCount> data = {};
  data[kSpecIdEnable] = 1;
  for (uint32_t i = 0; i < kWordCount; ++i) {
    data[kSpecIdWordFirst + i] = key.bits[i];
  }
  return data;
}

struct Rewrite {
  // The rewritten module (empty if the rewrite failed).
  std::vector<uint32_t> code;
  // Loads of each push constant word that were found.
  std::array<uint32_t, kWordCount> loads = {};
  // Uses of each word's loads that read the specialization constant, and all their uses.
  std::array<uint32_t, kWordCount> specialized_uses = {};
  std::array<uint32_t, kWordCount> uses = {};
  // Why there is no rewritten module.
  std::string error;
};

// Rewrites a resolve copy shader's SPIR-V. Returns false (with `error`) if the module is not one
// it understands, or has float math (see kShaderCount) unless allow_float_math (for tests); the
// generic pipeline is then used for that shader.
bool RewriteResolveShader(const uint32_t* code, size_t word_count, Rewrite& out,
                          bool allow_float_math = false);

// The bits of a 32-bit value `id` of the module the uses of it can see (for tests): bit i of the
// result set if any use may depend on bit i of the value. Per component for vectors.
std::array<uint32_t, 4> DemandedBitsForTest(const uint32_t* code, size_t word_count, uint32_t id);

}  // namespace rex::graphics::vulkan::resolve_specialization
