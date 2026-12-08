// Specialized resolve copy pipelines (ReIGlue 1280, resolve_specialized_pipelines), no GPU:
//  - the demanded-bits analysis on small hand-written modules: fields read through masks,
//    shifts, a signed field through a bitcast, a vector of the same word, adds, and the
//    conservative cases (a phi, an unknown instruction, a field across specialized and dynamic
//    bits);
//  - every resolve copy shader (9 kinds, unscaled and scaled): the rewrite succeeds for the fast
//    ones and refuses the full ones (float math) unless allowed; taking out what it added (the
//    specialization constants, their decorations and one select after each load of a push constant
//    word) gives back the original module word for word, so a specialized pipeline runs the generic
//    shader with only those reads changed; with spirv-val and spirv-opt (paths as the arguments,
//    from CMake, if found) each rewritten module validates, and with a key's constants frozen
//    spirv-opt folds the shader smaller;
//  - the keys and the specialization data;
//  - the background builder: Get never waits for a build, a build runs once per key, a failed
//    build (a lost device) leaves the generic pipeline, the entry limit, and Shutdown joining
//    the thread and destroying each built pipeline once while builds are queued.
// The bit-for-bit compare of the generic and specialized shaders on a GPU is
// resolve_specialization_gpu_test.cpp.
#include <rex/graphics/vulkan/background_pipeline_builder.h>
#include <rex/graphics/vulkan/resolve_specialization.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#define CHECK(x)                                                                 \
  do {                                                                           \
    if (!(x)) {                                                                  \
      std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #x); \
      std::exit(1);                                                              \
    }                                                                            \
  } while (0)

namespace shaders {
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_32bpp_1x2xmsaa_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_32bpp_1x2xmsaa_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_32bpp_4xmsaa_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_32bpp_4xmsaa_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_64bpp_1x2xmsaa_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_64bpp_1x2xmsaa_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_64bpp_4xmsaa_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_fast_64bpp_4xmsaa_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_128bpp_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_128bpp_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_16bpp_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_16bpp_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_32bpp_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_32bpp_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_64bpp_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_64bpp_scaled_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_8bpp_cs.h"
#include "../src/graphics/shaders/vulkan_spirv/resolve_full_8bpp_scaled_cs.h"
}  // namespace shaders

using namespace rex::graphics::vulkan;
namespace rs = rex::graphics::vulkan::resolve_specialization;

namespace {

// ---- Hand-written modules ---------------------------------------------------------------------

// Builds just enough of a module for the analysis: a 32-bit unsigned type, a push constant
// block of uint words and one function body.
class Asm {
 public:
  Asm() {
    words_ = {0x07230203, 0x00010000, 0, 0, 0};
    uint_ = Emit(21, {Id(), 32, 0}, 1);          // OpTypeInt
    v2_ = Emit(23, {Id(), uint_, 2}, 1);         // OpTypeVector
    int_ = Emit(21, {Id(), 32, 1}, 1);           // OpTypeInt signed
    bool_ = Emit(20, {Id()}, 1);                 // OpTypeBool
    block_ = Emit(30, {Id(), uint_, uint_}, 1);  // OpTypeStruct
    const uint32_t block_pointer = Emit(32, {Id(), 9, block_}, 1);
    word_pointer_ = Emit(32, {Id(), 9, uint_}, 1);
    push_ = Id();
    Raw(59, {block_pointer, push_, 9});  // OpVariable PushConstant
    void_ = Emit(19, {Id()}, 1);
    const uint32_t function_type = Emit(33, {Id(), void_}, 1);
    c0_ = Const(0);
    c1_ = Const(1);
    function_at_ = words_.size();
    Raw(54, {void_, Id(), 0, function_type});  // OpFunction
    Raw(248, {Id()});                          // OpLabel
  }
  uint32_t Id() { return next_id_++; }
  uint32_t Const(uint32_t value) {
    const uint32_t id = Id();
    // Constants go before the function.
    std::vector<uint32_t> instruction = {(4u << 16) | 43, uint_, id, value};
    words_.insert(words_.begin() + (function_at_ ? function_at_ : words_.size()),
                  instruction.begin(), instruction.end());
    if (function_at_)
      function_at_ += 4;
    return id;
  }
  uint32_t Composite(uint32_t a, uint32_t b) {
    const uint32_t id = Id();
    std::vector<uint32_t> instruction = {(5u << 16) | 44, v2_, id, a, b};
    words_.insert(words_.begin() + function_at_, instruction.begin(), instruction.end());
    function_at_ += 5;
    return id;
  }
  // Loads push constant word `member` (0 or 1).
  uint32_t LoadWord(uint32_t member) {
    const uint32_t pointer = Id();
    Raw(65, {word_pointer_, pointer, push_, member ? c1_ : c0_});
    const uint32_t value = Id();
    Raw(61, {uint_, value, pointer});
    return value;
  }
  uint32_t Op(uint32_t opcode, uint32_t type, std::vector<uint32_t> operands) {
    const uint32_t id = Id();
    operands.insert(operands.begin(), {type, id});
    Raw(opcode, operands);
    return id;
  }
  // An instruction the analysis does not know (OpIEqual with a bool result): all bits.
  void UseAll(uint32_t value) { Op(170, bool_, {value, value}); }
  void Raw(uint32_t opcode, const std::vector<uint32_t>& operands) {
    words_.push_back(uint32_t((operands.size() + 1) << 16) | opcode);
    words_.insert(words_.end(), operands.begin(), operands.end());
  }
  std::vector<uint32_t> Finish() {
    Raw(253, {});  // OpReturn
    Raw(56, {});   // OpFunctionEnd
    std::vector<uint32_t> out = words_;
    out[3] = next_id_;
    return out;
  }
  uint32_t uint_type() const { return uint_; }
  uint32_t int_type() const { return int_; }
  uint32_t v2_type() const { return v2_; }

 private:
  uint32_t Emit(uint32_t opcode, std::vector<uint32_t> operands, uint32_t result_index) {
    const uint32_t id = operands[result_index - 1];
    Raw(opcode, operands);
    return id;
  }
  std::vector<uint32_t> words_;
  uint32_t next_id_ = 1;
  size_t function_at_ = 0;
  uint32_t uint_, v2_, int_, bool_, block_, word_pointer_, push_, void_, c0_, c1_;
};

enum : uint32_t {
  kIAdd = 128,
  kBitcast = 124,
  kShr = 194,
  kAshr = 195,
  kShl = 196,
  kAnd = 199,
  kConstruct = 80,
  kExtract = 81,
  kPhi = 245,
};

void TestDemandedBits() {
  // A field: (w >> 24) & 15.
  {
    Asm a;
    const uint32_t c24 = a.Const(24), c15 = a.Const(15);
    const uint32_t w = a.LoadWord(0);
    a.UseAll(a.Op(kAnd, a.uint_type(), {a.Op(kShr, a.uint_type(), {w, c24}), c15}));
    const auto code = a.Finish();
    CHECK(rs::DemandedBitsForTest(code.data(), code.size(), w)[0] == (UINT32_C(15) << 24));
  }
  // The exponent bias: int(w) << 10 >> 26 (arithmetic), bits 16:21.
  {
    Asm a;
    const uint32_t c10 = a.Const(10), c26 = a.Const(26);
    const uint32_t w = a.LoadWord(0);
    const uint32_t i = a.Op(kBitcast, a.int_type(), {w});
    a.UseAll(a.Op(kAshr, a.int_type(), {a.Op(kShl, a.int_type(), {i, c10}), c26}));
    const auto code = a.Finish();
    CHECK(rs::DemandedBitsForTest(code.data(), code.size(), w)[0] == UINT32_C(0x003F0000));
  }
  // Both offsets at once: (uint2(w, w) >> uint2(0, 4)) & uint2(15, 1), and one component taken.
  {
    Asm a;
    const uint32_t shifts = a.Composite(a.Const(0), a.Const(4));
    const uint32_t masks = a.Composite(a.Const(15), a.Const(1));
    const uint32_t w = a.LoadWord(1);
    const uint32_t v = a.Op(kConstruct, a.v2_type(), {w, w});
    const uint32_t m = a.Op(kAnd, a.v2_type(), {a.Op(kShr, a.v2_type(), {v, shifts}), masks});
    a.UseAll(m);
    const auto code = a.Finish();
    const auto vector_bits = rs::DemandedBitsForTest(code.data(), code.size(), v);
    CHECK(vector_bits[0] == 15 && vector_bits[1] == 0x10);
    CHECK(rs::DemandedBitsForTest(code.data(), code.size(), w)[0] == 0x1F);
  }
  {
    Asm a;
    const uint32_t shifts = a.Composite(a.Const(0), a.Const(4));
    const uint32_t masks = a.Composite(a.Const(15), a.Const(1));
    const uint32_t w = a.LoadWord(1);
    const uint32_t v = a.Op(kConstruct, a.v2_type(), {w, w});
    const uint32_t m = a.Op(kAnd, a.v2_type(), {a.Op(kShr, a.v2_type(), {v, shifts}), masks});
    a.UseAll(a.Op(kExtract, a.uint_type(), {m, 1}));
    const auto code = a.Finish();
    CHECK(rs::DemandedBitsForTest(code.data(), code.size(), w)[0] == 0x10);
  }
  // An add: bit i of a sum depends on the operands' bits 0...i.
  {
    Asm a;
    const uint32_t c16 = a.Const(16), c5 = a.Const(5);
    const uint32_t w = a.LoadWord(0);
    a.UseAll(a.Op(kAnd, a.uint_type(), {a.Op(kIAdd, a.uint_type(), {w, c5}), c16}));
    const auto code = a.Finish();
    CHECK(rs::DemandedBitsForTest(code.data(), code.size(), w)[0] == 0x1F);
  }
  // A phi or an instruction the analysis does not know: every bit.
  {
    Asm a;
    const uint32_t c15 = a.Const(15);
    const uint32_t w = a.LoadWord(0);
    const uint32_t masked = a.Op(kAnd, a.uint_type(), {w, c15});
    a.Op(kPhi, a.uint_type(), {masked, 1});
    const auto code = a.Finish();
    CHECK(rs::DemandedBitsForTest(code.data(), code.size(), w)[0] == 15);
    CHECK(rs::DemandedBitsForTest(code.data(), code.size(), masked)[0] == ~UINT32_C(0));
  }
  // A shift by a value that is not a constant: every bit.
  {
    Asm a;
    const uint32_t w = a.LoadWord(0), x = a.LoadWord(1);
    a.UseAll(a.Op(kShr, a.uint_type(), {w, x}));
    const auto code = a.Finish();
    CHECK(rs::DemandedBitsForTest(code.data(), code.size(), w)[0] == ~UINT32_C(0));
    CHECK(rs::DemandedBitsForTest(code.data(), code.size(), x)[0] == ~UINT32_C(0));
  }
  // The rewrite of a module: of word 0 (specialized: all but bits 13:23), the format at 24:27
  // reads the constant; a field at 12:15, across the dynamic base, and the base itself keep the
  // push constant; word 1 (specialized: bits 16:21) is read whole and keeps it.
  {
    Asm a;
    const uint32_t c24 = a.Const(24), c15 = a.Const(15), c12 = a.Const(12), c13 = a.Const(13),
                   c2047 = a.Const(2047);
    const uint32_t w = a.LoadWord(0);
    const uint32_t format_shift = a.Op(kShr, a.uint_type(), {w, c24});
    a.UseAll(a.Op(kAnd, a.uint_type(), {format_shift, c15}));
    a.UseAll(a.Op(kAnd, a.uint_type(), {a.Op(kShr, a.uint_type(), {w, c12}), c15}));
    a.UseAll(a.Op(kAnd, a.uint_type(), {a.Op(kShr, a.uint_type(), {w, c13}), c2047}));
    const uint32_t x = a.LoadWord(1);
    a.UseAll(x);
    const auto code = a.Finish();
    rs::Rewrite rewrite;
    CHECK(rs::RewriteResolveShader(code.data(), code.size(), rewrite));
    CHECK(rewrite.loads[0] == 1 && rewrite.loads[1] == 1);
    // Uses count every word equal to the id, also a literal that happens to have its value.
    CHECK(rewrite.uses[0] >= 3 && rewrite.specialized_uses[0] == 1);
    CHECK(rewrite.uses[1] >= 2 && rewrite.specialized_uses[1] == 0);  // OpIEqual x, x.
    // The select is right after the load, and the format's shift reads it.
    bool found_select = false, shift_reads_select = false;
    uint32_t select = 0;
    for (size_t i = 5; i < rewrite.code.size();) {
      const uint32_t op = rewrite.code[i] & 0xFFFF, count = rewrite.code[i] >> 16;
      if (op == 169 && rewrite.code[i + 5] == w) {
        found_select = true;
        select = rewrite.code[i + 2];
      }
      if (op == kShr && rewrite.code[i + 2] == format_shift) {
        shift_reads_select = select && rewrite.code[i + 3] == select;
      }
      i += count;
    }
    CHECK(found_select && shift_reads_select);
  }
  // A module that already has specialization constants is left alone.
  {
    Asm a;
    const uint32_t w = a.LoadWord(0);
    a.UseAll(w);
    auto code = a.Finish();
    code.insert(code.begin() + 5, {(4u << 16) | 71, w, 1, 7});  // OpDecorate SpecId
    rs::Rewrite rewrite;
    CHECK(!rs::RewriteResolveShader(code.data(), code.size(), rewrite));
    CHECK(rewrite.code.empty() && !rewrite.error.empty());
  }
  std::printf("demanded bits: ok\n");
}

// ---- The resolve copy shaders ------------------------------------------------------------------

struct Shader {
  const char* name;
  const uint32_t* code;
  size_t words;
  bool scaled;
};
#define SHADER(name, scaled) \
  {#name, shaders::name, sizeof(shaders::name) / sizeof(uint32_t), scaled}
const Shader kShaders[] = {
    SHADER(resolve_fast_32bpp_1x2xmsaa_cs, false),
    SHADER(resolve_fast_32bpp_4xmsaa_cs, false),
    SHADER(resolve_fast_64bpp_1x2xmsaa_cs, false),
    SHADER(resolve_fast_64bpp_4xmsaa_cs, false),
    SHADER(resolve_full_8bpp_cs, false),
    SHADER(resolve_full_16bpp_cs, false),
    SHADER(resolve_full_32bpp_cs, false),
    SHADER(resolve_full_64bpp_cs, false),
    SHADER(resolve_full_128bpp_cs, false),
    SHADER(resolve_fast_32bpp_1x2xmsaa_scaled_cs, true),
    SHADER(resolve_fast_32bpp_4xmsaa_scaled_cs, true),
    SHADER(resolve_fast_64bpp_1x2xmsaa_scaled_cs, true),
    SHADER(resolve_fast_64bpp_4xmsaa_scaled_cs, true),
    SHADER(resolve_full_8bpp_scaled_cs, true),
    SHADER(resolve_full_16bpp_scaled_cs, true),
    SHADER(resolve_full_32bpp_scaled_cs, true),
    SHADER(resolve_full_64bpp_scaled_cs, true),
    SHADER(resolve_full_128bpp_scaled_cs, true),
};

// Takes out what the rewrite added (ids from the original bound on: the specialization
// constants, their decorations, the selects after the loads and the copies of vectors made of a
// load, each right after its vector) and puts back the loads and the vectors where those were
// read.
std::vector<uint32_t> Unrewrite(const std::vector<uint32_t>& code, uint32_t original_bound) {
  std::unordered_map<uint32_t, uint32_t> select_to_load;
  uint32_t previous_vector = 0;
  for (size_t i = 5; i < code.size();) {
    const uint32_t op = code[i] & 0xFFFF, count = code[i] >> 16;
    if (op == 169 && code[i + 2] >= original_bound) {
      select_to_load[code[i + 2]] = code[i + 5];
    }
    if (op == 80) {
      if (code[i + 2] >= original_bound) {
        select_to_load[code[i + 2]] = previous_vector;
      } else {
        previous_vector = code[i + 2];
      }
    }
    i += count;
  }
  std::vector<uint32_t> out(code.begin(), code.begin() + 5);
  out[3] = original_bound;
  for (size_t i = 5; i < code.size();) {
    const uint32_t op = code[i] & 0xFFFF, count = code[i] >> 16;
    const bool drop = (op == 71 && code[i + 1] >= original_bound && code[i + 2] == 1) ||
                      ((op == 49 || op == 50) && code[i + 2] >= original_bound) ||
                      (op == 20 && code[i + 1] >= original_bound) ||
                      ((op == 169 || op == 80) && code[i + 2] >= original_bound);
    if (!drop) {
      for (uint32_t j = 0; j < count; ++j) {
        auto it = select_to_load.find(code[i + j]);
        out.push_back(j && it != select_to_load.end() ? it->second : code[i + j]);
      }
    }
    i += count;
  }
  return out;
}

std::string g_spirv_val, g_spirv_opt, g_temp;

bool WriteFile(const std::string& path, const std::vector<uint32_t>& code) {
  std::ofstream file(path, std::ios::binary);
  file.write(reinterpret_cast<const char*>(code.data()), code.size() * sizeof(uint32_t));
  return bool(file);
}

std::vector<uint32_t> ReadFile(const std::string& path) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);
  if (!file)
    return {};
  const size_t size = size_t(file.tellg());
  std::vector<uint32_t> code(size / 4);
  file.seekg(0);
  file.read(reinterpret_cast<char*>(code.data()), code.size() * 4);
  return code;
}

// Instructions of the function bodies, and OpSwitch / OpBranchConditional among them.
void CountBody(const std::vector<uint32_t>& code, uint32_t& instructions, uint32_t& branches) {
  instructions = branches = 0;
  bool in_function = false;
  for (size_t i = 5; i < code.size();) {
    const uint32_t op = code[i] & 0xFFFF, count = code[i] >> 16;
    if (!count)
      break;
    if (op == 54)
      in_function = true;
    if (in_function) {
      ++instructions;
      if (op == 250 || op == 251)
        ++branches;
    }
    i += count;
  }
}

// A typical key for each kind of resolve (FH1-like formats), as push constant words.
std::array<uint32_t, 4> TypicalWords(uint32_t index) {
  // edram_info: pitch 80 tiles, MSAA, format at 24, 64bpp at 28; dest_info: endian k8in32 (2),
  // format at 7; dest coordinate: sample select at 28.
  const uint32_t msaa = (index == 1 || index == 3) ? 2 : 0;
  const bool source_64bpp = index == 2 || index == 3 || index == 8;
  const uint32_t source_format = source_64bpp ? (index == 8 ? 15 : 7) : 0;
  static const uint32_t dest_formats[] = {6, 6, 32, 32, 2, 4, 6, 26, 38};
  const uint32_t edram =
      80 | (msaa << 10) | (5 << 13) | (source_format << 24) | (uint32_t(source_64bpp) << 28);
  const uint32_t coordinate = 1 | (40 << 5) | (2 << 16) | (2 << 19);
  const uint32_t dest_info = 2 | (dest_formats[index] << 7);
  const uint32_t dest_coordinate = 40 | (23 << 10) | (msaa ? (6u << 28) : 0);
  return {edram, coordinate, dest_info, dest_coordinate};
}

void TestShaders() {
  uint32_t shader_number = 0;
  for (const Shader& shader : kShaders) {
    const uint32_t index = shader_number++ % 9;
    rs::Rewrite rewrite;
    const std::vector<uint32_t> original(shader.code, shader.code + shader.words);
    // The full shaders (float math) are refused: never specialized. Rewritten anyway below, to
    // check the rewrite on them too and to see what spirv-opt would fold.
    const bool full = index >= rs::kShaderCount;
    CHECK(rs::RewriteResolveShader(shader.code, shader.words, rewrite) == !full);
    if (full) {
      CHECK(rewrite.code.empty() && rewrite.error.find("float") != std::string::npos);
      CHECK(rs::RewriteResolveShader(shader.code, shader.words, rewrite, true));
    }
    CHECK(rewrite.error.empty());
    CHECK(std::vector<uint32_t>(shader.code, shader.code + shader.words) == original);
    // Each of the four words is loaded once (glslang and spirv-opt keep one load).
    for (uint32_t i = 0; i < rs::kWordCount; ++i) {
      CHECK(rewrite.loads[i] == 1);
    }
    // The EDRAM info and the destination info have specialized reads in every shader; the
    // draw resolution scale is read only by the scaled ones.
    CHECK(rewrite.specialized_uses[0] > 0 && rewrite.specialized_uses[2] > 0);
    CHECK((rewrite.specialized_uses[1] > 0) == shader.scaled);
    CHECK(rewrite.specialized_uses[3] > 0);
    // Taken out again, the original module word for word.
    CHECK(Unrewrite(rewrite.code, shader.code[3]) == original);
    std::printf("%-40s specialized reads %u/%u %u/%u %u/%u %u/%u\n", shader.name,
                rewrite.specialized_uses[0], rewrite.uses[0], rewrite.specialized_uses[1],
                rewrite.uses[1], rewrite.specialized_uses[2], rewrite.uses[2],
                rewrite.specialized_uses[3], rewrite.uses[3]);

    if (g_spirv_val.empty()) {
      continue;
    }
    const std::string base = g_temp + "/" + shader.name;
    CHECK(WriteFile(base + ".spec.spv", rewrite.code));
    CHECK(WriteFile(base + ".spv", original));
    CHECK(std::system((g_spirv_val + " --target-env vulkan1.0 " + base + ".spec.spv").c_str()) ==
          0);
    if (g_spirv_opt.empty()) {
      continue;
    }
    // With a typical key frozen, spirv-opt -O against the generic shader through -O.
    const auto words = TypicalWords(index);
    const auto data = rs::SpecializationData(rs::MakeKey(index, words.data()));
    std::string values = "0:true";
    for (uint32_t i = 1; i < rs::kSpecConstantCount; ++i) {
      values += " " + std::to_string(i) + ":" + std::to_string(data[i]);
    }
    CHECK(std::system((g_spirv_opt + " -O " + base + ".spv -o " + base + ".opt.spv").c_str()) == 0);
    CHECK(
        std::system((g_spirv_opt + " --set-spec-const-default-value \"" + values +
                     "\" --freeze-spec-const -O " + base + ".spec.spv -o " + base + ".spec.opt.spv")
                        .c_str()) == 0);
    uint32_t generic_instructions, generic_branches, specialized_instructions, specialized_branches;
    CountBody(ReadFile(base + ".opt.spv"), generic_instructions, generic_branches);
    CountBody(ReadFile(base + ".spec.opt.spv"), specialized_instructions, specialized_branches);
    std::printf("  spirv-opt -O: %u instructions, %u branches; specialized: %u, %u\n",
                generic_instructions, generic_branches, specialized_instructions,
                specialized_branches);
    CHECK(specialized_instructions < generic_instructions);
    CHECK(specialized_branches < generic_branches);
  }
  std::printf("resolve shaders: ok\n");
}

void TestKeys() {
  const uint32_t words[4] = {0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
  const rs::Key key = rs::MakeKey(6, words);
  CHECK(key.shader == 6);
  CHECK(key.bits[0] == 0xFF001FFF && key.bits[1] == 0x003F0000 && key.bits[2] == 0xFFC0FFFF &&
        key.bits[3] == 0x70000000);
  // The base tiles, the rectangle, the exponent bias and the destination's pitch and offsets
  // are not part of the key.
  const uint32_t a[4] = {80 | (5 << 13), 1 | (40 << 5), 6 << 7, 40 | (3 << 20)};
  const uint32_t b[4] = {80 | (900 << 13), 9 | (12 << 5), (6 << 7) | (5 << 16), 13 | (9 << 24)};
  CHECK(rs::MakeKey(0, a) == rs::MakeKey(0, b));
  CHECK(rs::MakeKey(0, a) != rs::MakeKey(1, a));
  const uint32_t c[4] = {81 | (5 << 13), 1 | (40 << 5), 6 << 7, 40 | (3 << 20)};
  CHECK(rs::MakeKey(0, a) != rs::MakeKey(0, c));
  CHECK(rs::Key::Hasher()(rs::MakeKey(0, a)) == rs::Key::Hasher()(rs::MakeKey(0, b)));
  const auto data = rs::SpecializationData(key);
  CHECK(data[rs::kSpecIdEnable] == 1);
  for (uint32_t i = 0; i < rs::kWordCount; ++i) {
    CHECK(data[rs::kSpecIdWordFirst + i] == key.bits[i]);
  }
  std::printf("keys: ok\n");
}

// ---- The background builder ------------------------------------------------------------------

struct IntHasher {
  size_t operator()(int key) const { return std::hash<int>()(key); }
};
using Builder = BackgroundPipelineBuilder<int, uintptr_t, IntHasher>;

// A gate the builds wait at, opened by the test.
struct Gate {
  std::mutex mutex;
  std::condition_variable cv;
  bool open = false;
  void Wait() {
    std::unique_lock<std::mutex> lock(mutex);
    cv.wait(lock, [this]() { return open; });
  }
  void Open() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      open = true;
    }
    cv.notify_all();
  }
};

template <typename F>
bool Eventually(F f) {
  for (int i = 0; i < 2000; ++i) {
    if (f())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}

void TestBuilder() {
  // Get does not wait for a build: with the build held at a gate, Get keeps returning null
  // (the generic pipeline) at once.
  {
    Gate gate;
    std::atomic<int> builds{0};
    std::mutex destroyed_mutex;
    std::map<uintptr_t, int> destroyed;
    std::atomic<bool> started{false};
    {
      Builder builder(
          16,
          [&](const int& key) {
            ++builds;
            gate.Wait();
            return uintptr_t(1000 + key);
          },
          [&](uintptr_t handle) {
            std::lock_guard<std::mutex> lock(destroyed_mutex);
            ++destroyed[handle];
          },
          [&]() { started = true; });
      const auto start = std::chrono::steady_clock::now();
      for (int i = 0; i < 1000; ++i) {
        CHECK(builder.Get(1) == 0);
        CHECK(builder.Get(2) == 0);
      }
      CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
      CHECK(Eventually([&]() { return builds == 1; }));
      CHECK(started);
      CHECK(!builder.Idle());
      gate.Open();
      CHECK(Eventually([&]() { return builder.Get(1) == 1001; }));
      CHECK(Eventually([&]() { return builder.Get(2) == 1002; }));
      // Each key built once, however often it was asked for.
      CHECK(builds == 2);
      CHECK(builder.counts().requested == 2 && builder.counts().built == 2);
      CHECK(builder.counts().failed == 0 && builder.Idle());
      CHECK(builder.counts().hits >= 2 && builder.counts().misses >= 2000);
    }
    // The destructor joined the thread and destroyed each built pipeline once.
    CHECK(destroyed.size() == 2 && destroyed[1001] == 1 && destroyed[1002] == 1);
  }
  // A failed build (a lost device, a driver error): null for good, never built again.
  {
    std::atomic<int> builds{0};
    int destroyed = 0;
    Builder builder(
        16,
        [&](const int& key) {
          ++builds;
          return key == 7 ? uintptr_t(0) : uintptr_t(key);
        },
        [&](uintptr_t) { ++destroyed; });
    CHECK(builder.Get(7) == 0);
    CHECK(Eventually([&]() { return builder.Idle(); }));
    for (int i = 0; i < 100; ++i) {
      CHECK(builder.Get(7) == 0);
    }
    // Idle again before counting: a key queued again would be built by now.
    CHECK(Eventually([&]() { return builder.Idle(); }));
    CHECK(builds == 1 && builder.counts().failed == 1 && builder.counts().built == 0);
    CHECK(builder.counts().requested == 1);
    builder.Shutdown();
    CHECK(destroyed == 0);
    // After Shutdown: null, and nothing is built any more.
    CHECK(builder.Get(8) == 0 && builds == 1);
  }
  // The entry limit: past it, null without a build.
  {
    std::atomic<int> builds{0};
    Builder builder(
        3,
        [&](const int& key) {
          ++builds;
          return uintptr_t(key + 1);
        },
        [](uintptr_t) {});
    for (int key = 0; key < 10; ++key) {
      builder.Get(key);
    }
    CHECK(Eventually([&]() { return builder.Idle(); }));
    CHECK(builds == 3 && builder.size() == 3);
    CHECK(builder.Get(9) == 0 && builder.Get(0) == 1);
  }
  // Shutdown with builds queued: the build in progress finishes, the queued ones are dropped,
  // the thread is joined and what was built is destroyed once.
  {
    Gate gate;
    std::atomic<int> builds{0};
    std::map<uintptr_t, int> destroyed;
    Builder builder(
        64,
        [&](const int& key) {
          ++builds;
          gate.Wait();
          return uintptr_t(key + 100);
        },
        [&](uintptr_t handle) { ++destroyed[handle]; });
    for (int key = 0; key < 20; ++key) {
      builder.Get(key);
    }
    CHECK(Eventually([&]() { return builds == 1; }));
    std::thread opener([&]() {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      gate.Open();
    });
    builder.Shutdown();
    opener.join();
    CHECK(builds == 1);
    CHECK(destroyed.size() == 1 && destroyed[100] == 1);
    builder.Shutdown();  // Twice is fine.
    CHECK(destroyed[100] == 1);
  }
  // Never asked: no thread at all.
  {
    bool built = false;
    Builder builder(
        4,
        [&](const int&) {
          built = true;
          return uintptr_t(1);
        },
        [](uintptr_t) {});
    builder.Shutdown();
    CHECK(!built && builder.counts().requested == 0);
  }
  std::printf("background builder: ok\n");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1)
    g_spirv_val = argv[1];
  if (argc > 2)
    g_spirv_opt = argv[2];
  if (!g_spirv_val.empty()) {
    const char* temp = std::getenv("TMPDIR");
    g_temp = std::string(temp ? temp : "/tmp") + "/resolve_specialization_test";
    std::system(("mkdir -p " + g_temp).c_str());
  } else {
    std::printf("spirv-val not given: the rewritten modules are not validated\n");
  }
  TestDemandedBits();
  TestKeys();
  TestShaders();
  TestBuilder();
  std::printf("all ok\n");
  return 0;
}
