#pragma once
// FH1 (1480, #1093): the index of a relative float constant read in a translated shader, and the
// bytes such a read can reach from the address the constants are bound at.
//
// The Direct3D 12 renderer binds a shader's float constants as a root constant buffer view, which
// has no size, so Direct3D 12 does not bound the read. A shader with a0- or aL-relative float
// constants gets all 256 of its stage's constants uploaded (kRelativeCount, 4 KB), and the
// translated read is constant[address register + constant number]. a0 is clamped to -256..255 where
// it is written (maxa, maxas, maxasf), the constant number is 8 bits (0..255), aL is not bounded.
// DxbcShaderTranslator::LoadOperand clamps the address register so that the sum stays inside
// 0..kRelativeCount - 1 (ClampLow, ClampHigh) and keeps the constant number as the index's
// immediate part, two instructions a read. The index is taken when the operand is loaded, so
// maxa, maxas and maxasf, which use their operand again after they write a0, read a c[a0] operand
// with the a0 of before the write in every use (the old read took the new a0 after the first use;
// no FH1 shader has such an instruction). d3d12_float_constant_index_clamp=false gives the DXBC of
// before.
// Header only and free of the GPU code, so the rules are unit tested on every platform
// (tests/fh1_float_constant_index_test.cpp).

#include <cstdint>

namespace rex::graphics::fh1_float_constant_index {

// The float constants a shader with relative float constant addressing gets (float_count).
inline constexpr uint32_t kRelativeCount = 256;
// Bytes of one float constant (a vector of 4 floats) and of the upload for such a shader.
inline constexpr uint32_t kConstantBytes = 4 * sizeof(float);
inline constexpr uint32_t kRelativeUploadBytes = kRelativeCount * kConstantBytes;
// a0 as the translator writes it (the clamp after maxa, maxas, maxasf).
inline constexpr int32_t kA0Min = -256;
inline constexpr int32_t kA0Max = 255;
// The constant number in the microcode: 8 bits.
inline constexpr uint32_t kConstantNumberMax = 255;

// The index the old read takes: the address register plus the constant number.
constexpr int64_t UnclampedIndex(int64_t address_register, uint32_t constant_number) {
  return address_register + int64_t(constant_number);
}

// The bounds the address register is clamped to before a read of constant_number, so that
// address register + constant_number is in 0..count - 1. constant_number must be below count.
constexpr int32_t ClampLow(uint32_t constant_number) {
  return -int32_t(constant_number);
}
constexpr int32_t ClampHigh(uint32_t constant_number, uint32_t count = kRelativeCount) {
  return int32_t(count - 1) - int32_t(constant_number);
}

// The index the clamped read takes (imax, then imin, then the immediate part added).
constexpr int64_t ClampedIndex(int64_t address_register, uint32_t constant_number,
                               uint32_t count = kRelativeCount) {
  int64_t low = ClampLow(constant_number);
  int64_t high = ClampHigh(constant_number, count);
  int64_t clamped = address_register < low ? low : address_register;
  clamped = clamped > high ? high : clamped;
  return clamped + int64_t(constant_number);
}

// Bytes from the bound address that a read of index touches: [first, end).
struct ByteRange {
  int64_t first;
  int64_t end;
};
constexpr ByteRange ReadBytes(int64_t index) {
  return {index * int64_t(kConstantBytes), (index + 1) * int64_t(kConstantBytes)};
}

// What a0-relative reads of the old way can reach: index -256..510, so from 4 KB before the bound
// address to 4080 bytes past the end of the 4 KB upload (8176 from the bound address).
constexpr ByteRange UnclampedA0Reach() {
  return {ReadBytes(UnclampedIndex(kA0Min, 0)).first,
          ReadBytes(UnclampedIndex(kA0Max, kConstantNumberMax)).end};
}

// Whether a read of index stays inside the upload of a relative shader.
constexpr bool InsideUpload(int64_t index) {
  ByteRange bytes = ReadBytes(index);
  return bytes.first >= 0 && bytes.end <= int64_t(kRelativeUploadBytes);
}

}  // namespace rex::graphics::fh1_float_constant_index
