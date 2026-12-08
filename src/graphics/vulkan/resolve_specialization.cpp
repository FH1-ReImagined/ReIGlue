// ReIGlue 1280 (FH1 #1032): resolve copy pipelines specialized for one kind of resolve. See
// rex/graphics/vulkan/resolve_specialization.h.
#include <rex/graphics/vulkan/resolve_specialization.h>

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace rex::graphics::vulkan::resolve_specialization {

namespace {

// SPIR-V opcodes and enumerants this file reads or writes (the SPIR-V specification's values).
enum Op : uint32_t {
  kOpTypeVoid = 19,
  kOpTypeBool = 20,
  kOpTypeInt = 21,
  kOpTypeFloat = 22,
  kOpTypeVector = 23,
  kOpTypeStruct = 30,
  kOpTypePointer = 32,
  kOpConstant = 43,
  kOpConstantComposite = 44,
  kOpSpecConstantFalse = 49,
  kOpSpecConstant = 50,
  kOpFunction = 54,
  kOpVariable = 59,
  kOpLoad = 61,
  kOpAccessChain = 65,
  kOpInBoundsAccessChain = 66,
  kOpDecorate = 71,
  kOpMemberDecorate = 72,
  kOpDecorationGroup = 73,
  kOpGroupDecorate = 74,
  kOpGroupMemberDecorate = 75,
  kOpCompositeConstruct = 80,
  kOpCompositeExtract = 81,
  kOpBitcast = 124,
  kOpIAdd = 128,
  kOpISub = 130,
  kOpIMul = 132,
  kOpSelect = 169,
  kOpShiftRightLogical = 194,
  kOpShiftRightArithmetic = 195,
  kOpShiftLeftLogical = 196,
  kOpBitwiseOr = 197,
  kOpBitwiseXor = 198,
  kOpBitwiseAnd = 199,
  kOpNot = 200,
  kOpBitFieldSExtract = 202,
  kOpBitFieldUExtract = 203,
  kOpDecorateId = 332,
  kOpDecorateString = 5632,
  kOpMemberDecorateString = 5633,
};
constexpr uint32_t kMagic = 0x07230203;
constexpr uint32_t kStorageClassPushConstant = 9;
constexpr uint32_t kDecorationSpecId = 1;
constexpr size_t kHeaderWords = 5;

using Bits = std::array<uint32_t, 4>;
constexpr Bits kAllBits = {~UINT32_C(0), ~UINT32_C(0), ~UINT32_C(0), ~UINT32_C(0)};

bool IsAnnotation(uint32_t op) {
  return (op >= kOpDecorate && op <= kOpGroupMemberDecorate) || op == kOpDecorateId ||
         op == kOpDecorateString || op == kOpMemberDecorateString;
}

// Debug instructions (OpSourceContinued, OpSource, OpSourceExtension, OpName, OpMemberName,
// OpString, OpLine, OpNoLine, OpModuleProcessed) name ids but do not use their values.
bool IsDebug(uint32_t op) {
  return (op >= 2 && op <= 8) || op == 317 || op == 330;
}

// Bits up to and including the highest set one: an add, a subtraction or a multiplication's bit
// i depends only on the operands' bits 0...i.
uint32_t LowBitsUpToHighest(uint32_t bits) {
  if (!bits) {
    return 0;
  }
  uint32_t highest = 31;
  while (!(bits >> highest)) {
    --highest;
  }
  return highest == 31 ? ~UINT32_C(0) : (UINT32_C(2) << highest) - 1;
}

class Module {
 public:
  Module(const uint32_t* code, size_t word_count) : code_(code), word_count_(word_count) {}

  bool Parse(std::string& error) {
    if (word_count_ < kHeaderWords || code_[0] != kMagic) {
      error = "not a SPIR-V module";
      return false;
    }
    for (size_t offset = kHeaderWords; offset < word_count_;) {
      const uint32_t count = code_[offset] >> 16;
      if (!count || offset + count > word_count_) {
        error = "malformed instruction";
        return false;
      }
      instructions_.push_back({offset, count});
      offset += count;
    }
    for (size_t index = 0; index < instructions_.size(); ++index) {
      const uint32_t op = Opcode(index);
      const uint32_t count = instructions_[index].count;
      const uint32_t* w = Words(index);
      switch (op) {
        case kOpTypeBool:
          if (count >= 2)
            bool_type_ = w[1];
          break;
        case kOpTypeFloat:
          has_float_ = true;
          break;
        case kOpTypeInt:
          if (count >= 4) {
            types_[w[1]] = {32 == w[2], 1};
            if (w[2] == 32 && w[3] == 0)
              uint_type_ = w[1];
          }
          break;
        case kOpTypeVector:
          if (count >= 4) {
            auto component = types_.find(w[2]);
            if (component != types_.end() && component->second.is_int32) {
              types_[w[1]] = {true, w[3]};
            }
          }
          break;
        case kOpTypePointer:
          if (count >= 4)
            pointers_[w[1]] = {w[2], w[3]};
          break;
        case kOpConstant:
          if (count == 4 && IsInt32(w[1], 1))
            constants_[w[2]] = {w[3], 0, 0, 0};
          break;
        case kOpConstantComposite:
          if (count >= 4 && count - 3 <= 4) {
            Bits values = {};
            bool all = true;
            for (uint32_t i = 3; i < count; ++i) {
              auto constituent = constants_.find(w[i]);
              if (constituent == constants_.end()) {
                all = false;
                break;
              }
              values[i - 3] = constituent->second[0];
            }
            if (all)
              constants_[w[2]] = values;
          }
          break;
        case kOpVariable:
          if (count >= 4 && w[3] == kStorageClassPushConstant) {
            if (push_variable_) {
              error = "more than one push constant block";
              return false;
            }
            push_variable_ = w[2];
          }
          break;
        case kOpDecorate:
          if (count >= 3 && w[2] == kDecorationSpecId) {
            error = "the module already has specialization constants";
            return false;
          }
          break;
        default:
          break;
      }
      if (HasTypeAndResult(op) && count >= 3) {
        definitions_[w[2]] = index;
        value_types_[w[2]] = w[1];
      }
      // Every other word of every instruction that may be an id: a literal that happens to have
      // an id's value only makes the analysis more conservative. Annotations and debug
      // instructions name ids without using their values.
      if (!IsAnnotation(op) && !IsDebug(op)) {
        for (uint32_t i = 1; i < count; ++i) {
          uses_[w[i]].push_back({index, i});
        }
      }
    }
    if (!uint_type_ || !push_variable_) {
      error = "no 32-bit unsigned type or no push constants";
      return false;
    }
    return true;
  }

  // The bits of value `id` its uses may depend on, per component.
  Bits Demand(uint32_t id) {
    auto memo = demand_.find(id);
    if (memo != demand_.end()) {
      return memo->second;
    }
    // A cycle (only possible through instructions the analysis does not follow): all bits.
    demand_[id] = kAllBits;
    Bits demand = {};
    auto uses = uses_.find(id);
    if (uses != uses_.end()) {
      for (const auto& [index, word] : uses->second) {
        if (definitions_.count(id) && definitions_[id] == index) {
          continue;  // Its own definition.
        }
        const Bits use = UseDemand(index, word);
        for (uint32_t i = 0; i < 4; ++i) {
          demand[i] |= use[i];
        }
      }
    }
    demand_[id] = demand;
    return demand;
  }

  // The bits of the value at word `word` of instruction `index` that instruction's result may
  // depend on, per component of that value. All bits for anything not understood.
  Bits UseDemand(size_t index, uint32_t word) {
    const uint32_t op = Opcode(index);
    const uint32_t count = instructions_[index].count;
    const uint32_t* w = Words(index);
    Bits out = {};
    switch (op) {
      case kOpBitwiseAnd:
      case kOpBitwiseOr:
      case kOpBitwiseXor: {
        if (count != 5 || (word != 3 && word != 4))
          return kAllBits;
        const Bits result = Demand(w[2]);
        auto other = constants_.find(w[word == 3 ? 4 : 3]);
        for (uint32_t i = 0; i < 4; ++i) {
          out[i] = op == kOpBitwiseAnd && other != constants_.end() ? result[i] & other->second[i]
                                                                    : result[i];
        }
        return out;
      }
      case kOpNot: {
        if (count != 4 || word != 3)
          return kAllBits;
        return Demand(w[2]);
      }
      case kOpShiftRightLogical:
      case kOpShiftLeftLogical:
      case kOpShiftRightArithmetic: {
        if (count != 5 || word != 3)
          return kAllBits;
        auto shift = constants_.find(w[4]);
        if (shift == constants_.end())
          return kAllBits;
        const Bits result = Demand(w[2]);
        for (uint32_t i = 0; i < 4; ++i) {
          const uint32_t s = shift->second[i];
          if (s >= 32)
            return kAllBits;
          if (op == kOpShiftRightLogical) {
            out[i] = result[i] << s;
          } else if (op == kOpShiftLeftLogical) {
            out[i] = result[i] >> s;
          } else {
            // The top s bits of the result are copies of the sign bit.
            const uint32_t copies = s ? ~UINT32_C(0) << (32 - s) : 0;
            out[i] = (result[i] << s) | ((result[i] & copies) ? UINT32_C(0x80000000) : 0);
          }
        }
        return out;
      }
      case kOpBitcast: {
        if (count != 4 || word != 3)
          return kAllBits;
        const uint32_t from = ValueType(w[3]);
        if (!IsInt32(w[1], ComponentCount(from)) || !IsInt32(from, ComponentCount(w[1]))) {
          return kAllBits;
        }
        return Demand(w[2]);
      }
      case kOpBitFieldUExtract:
      case kOpBitFieldSExtract: {
        if (count != 6 || word != 3)
          return kAllBits;
        auto offset = constants_.find(w[4]);
        auto bit_count = constants_.find(w[5]);
        if (offset == constants_.end() || bit_count == constants_.end() ||
            ComponentCount(w[1]) != 1) {
          return kAllBits;
        }
        const uint32_t o = offset->second[0], c = bit_count->second[0];
        if (o >= 32 || c > 32 - o)
          return kAllBits;
        const uint32_t field = c == 32 ? ~UINT32_C(0) : (UINT32_C(1) << c) - 1;
        const uint32_t result = Demand(w[2])[0];
        out[0] = (result & field) << o;
        if (op == kOpBitFieldSExtract && c && (result & ~field)) {
          out[0] |= UINT32_C(1) << (o + c - 1);
        }
        return out;
      }
      case kOpIAdd:
      case kOpISub:
      case kOpIMul: {
        if (count != 5 || (word != 3 && word != 4))
          return kAllBits;
        const Bits result = Demand(w[2]);
        for (uint32_t i = 0; i < 4; ++i) {
          out[i] = LowBitsUpToHighest(result[i]);
        }
        return out;
      }
      case kOpCompositeConstruct: {
        // Scalars into a vector: the value at operand k is the result's component k.
        const uint32_t components = ComponentCount(w[1]);
        if (word < 3 || count - 3 != components || components > 4 || !IsInt32(w[1], components)) {
          return kAllBits;
        }
        for (uint32_t i = 3; i < count; ++i) {
          if (ComponentCount(ValueType(w[i])) != 1)
            return kAllBits;
        }
        out[0] = Demand(w[2])[word - 3];
        return out;
      }
      case kOpCompositeExtract: {
        if (count != 5 || word != 3)
          return kAllBits;
        const uint32_t component = w[4];
        if (component >= 4 || !IsInt32(w[1], 1))
          return kAllBits;
        out[component] = Demand(w[2])[0];
        return out;
      }
      default:
        return kAllBits;
    }
  }

  const uint32_t* code_;
  size_t word_count_;
  struct Instruction {
    size_t offset;
    uint32_t count;
  };
  std::vector<Instruction> instructions_;

  uint32_t Opcode(size_t index) const { return code_[instructions_[index].offset] & 0xFFFF; }
  const uint32_t* Words(size_t index) const { return code_ + instructions_[index].offset; }

  static bool HasTypeAndResult(uint32_t op) {
    switch (op) {
      case kOpConstant:
      case kOpConstantComposite:
      case kOpSpecConstantFalse:
      case kOpSpecConstant:
      case kOpVariable:
      case kOpLoad:
      case kOpAccessChain:
      case kOpInBoundsAccessChain:
      case kOpCompositeConstruct:
      case kOpCompositeExtract:
      case kOpBitcast:
      case kOpIAdd:
      case kOpISub:
      case kOpIMul:
      case kOpSelect:
      case kOpShiftRightLogical:
      case kOpShiftRightArithmetic:
      case kOpShiftLeftLogical:
      case kOpBitwiseOr:
      case kOpBitwiseXor:
      case kOpBitwiseAnd:
      case kOpNot:
      case kOpBitFieldSExtract:
      case kOpBitFieldUExtract:
        return true;
      default:
        return false;
    }
  }

  uint32_t ValueType(uint32_t id) const {
    auto type = value_types_.find(id);
    return type != value_types_.end() ? type->second : 0;
  }
  uint32_t ComponentCount(uint32_t type) const {
    auto found = types_.find(type);
    return found != types_.end() ? found->second.components : 0;
  }
  bool IsInt32(uint32_t type, uint32_t components) const {
    auto found = types_.find(type);
    return found != types_.end() && found->second.is_int32 &&
           found->second.components == components;
  }

  struct Type {
    bool is_int32;
    uint32_t components;
  };
  std::unordered_map<uint32_t, Type> types_;
  struct Pointer {
    uint32_t storage_class;
    uint32_t pointee;
  };
  std::unordered_map<uint32_t, Pointer> pointers_;
  std::unordered_map<uint32_t, Bits> constants_;
  std::unordered_map<uint32_t, size_t> definitions_;
  std::unordered_map<uint32_t, uint32_t> value_types_;
  std::unordered_map<uint32_t, std::vector<std::pair<size_t, uint32_t>>> uses_;
  std::unordered_map<uint32_t, Bits> demand_;
  bool has_float_ = false;
  uint32_t bool_type_ = 0;
  uint32_t uint_type_ = 0;
  uint32_t push_variable_ = 0;
};

}  // namespace

bool RewriteResolveShader(const uint32_t* code, size_t word_count, Rewrite& out,
                          bool allow_float_math) {
  out = Rewrite();
  Module module(code, word_count);
  if (!module.Parse(out.error)) {
    return false;
  }
  if (module.has_float_ && !allow_float_math) {
    out.error = "float math: not bit-identical when specialized";
    return false;
  }

  // The 32-bit words of the push constant block, by pointer id.
  std::unordered_map<uint32_t, uint32_t> word_pointers;
  for (size_t index = 0; index < module.instructions_.size(); ++index) {
    const uint32_t op = module.Opcode(index);
    const uint32_t* w = module.Words(index);
    if ((op == kOpAccessChain || op == kOpInBoundsAccessChain) &&
        module.instructions_[index].count == 5 && w[3] == module.push_variable_) {
      auto pointer = module.pointers_.find(w[1]);
      auto member = module.constants_.find(w[4]);
      if (pointer != module.pointers_.end() && pointer->second.pointee == module.uint_type_ &&
          member != module.constants_.end() && member->second[0] < kWordCount) {
        word_pointers[w[2]] = member->second[0];
      }
    }
  }

  // The loads of the words, and the uses of each that read the specialization constant.
  struct Load {
    size_t index;
    uint32_t value;
    uint32_t word;
    uint32_t select;
  };
  std::vector<Load> loads;
  // (instruction, word) -> the id it reads instead: a select, or a copy of a vector.
  std::unordered_map<uint64_t, uint32_t> replacements;
  // Copies of vectors made of a load, by the vector's instruction.
  struct Clone {
    uint32_t id;
    uint32_t value;
    uint32_t select;
  };
  std::unordered_map<size_t, Clone> clones;
  uint32_t bound = code[3];
  const uint32_t enable_id = bound++;
  std::array<uint32_t, kWordCount> word_ids;
  for (uint32_t& id : word_ids) {
    id = bound++;
  }
  for (size_t index = 0; index < module.instructions_.size(); ++index) {
    const uint32_t* w = module.Words(index);
    if (module.Opcode(index) != kOpLoad || module.instructions_[index].count < 4 ||
        w[1] != module.uint_type_) {
      continue;
    }
    auto pointer = word_pointers.find(w[3]);
    if (pointer == word_pointers.end()) {
      continue;
    }
    const uint32_t word = pointer->second;
    Load load = {index, w[2], word, bound++};
    ++out.loads[word];
    auto uses = module.uses_.find(load.value);
    if (uses != module.uses_.end()) {
      for (const auto& [use_index, use_word] : uses->second) {
        if (use_index == index) {
          continue;
        }
        ++out.uses[word];
        const uint32_t demand = module.UseDemand(use_index, use_word)[0];
        if (demand && !(demand & ~kSpecializedBits[word])) {
          ++out.specialized_uses[word];
          replacements[(uint64_t(use_index) << 32) | use_word] = load.select;
          continue;
        }
        // A vector of the word (uint2(w, w), then shifted by uint2(16, 19) for the scale and by
        // uint2(0, 4) for the offsets): its uses that see only specialized bits of the word's
        // components read a copy of the vector made of the select instead.
        const uint32_t* uw = module.Words(use_index);
        if (module.Opcode(use_index) != kOpCompositeConstruct || clones.count(use_index)) {
          continue;
        }
        auto vector_uses = module.uses_.find(uw[2]);
        if (vector_uses == module.uses_.end()) {
          continue;
        }
        uint32_t clone = 0;
        for (const auto& [vector_use_index, vector_use_word] : vector_uses->second) {
          if (vector_use_index == use_index) {
            continue;
          }
          const auto vector_demand = module.UseDemand(vector_use_index, vector_use_word);
          bool specialized = false, dynamic = false;
          for (uint32_t i = 3; i < module.instructions_[use_index].count && i - 3 < 4; ++i) {
            if (uw[i] == load.value && vector_demand[i - 3]) {
              (vector_demand[i - 3] & ~kSpecializedBits[word] ? dynamic : specialized) = true;
            }
          }
          if (!specialized || dynamic) {
            continue;
          }
          if (!clone) {
            clone = bound++;
            clones[use_index] = {clone, load.value, load.select};
          }
          ++out.specialized_uses[word];
          replacements[(uint64_t(vector_use_index) << 32) | vector_use_word] = clone;
        }
      }
    }
    loads.push_back(load);
  }
  if (loads.empty()) {
    out.error = "no loads of the resolve's push constants";
    return false;
  }

  // Where the decorations and the constants go.
  size_t types_begin = module.instructions_.size(), annotations_begin = SIZE_MAX,
         functions_begin = SIZE_MAX;
  for (size_t index = 0; index < module.instructions_.size(); ++index) {
    const uint32_t op = module.Opcode(index);
    if (annotations_begin == SIZE_MAX && IsAnnotation(op)) {
      annotations_begin = index;
    }
    if (types_begin == module.instructions_.size() &&
        ((op >= kOpTypeVoid && op <= kOpSpecConstant + 2) || op == kOpVariable)) {
      types_begin = index;
    }
    if (op == kOpFunction) {
      functions_begin = index;
      break;
    }
  }
  if (functions_begin == SIZE_MAX) {
    out.error = "no function";
    return false;
  }
  const size_t decorations_at = std::min(annotations_begin, types_begin);
  uint32_t bool_type = module.bool_type_;
  const bool new_bool_type = !bool_type;
  if (new_bool_type) {
    bool_type = bound++;
  }

  std::vector<uint32_t>& code_out = out.code;
  code_out.reserve(word_count + 32 + loads.size() * 6);
  code_out.insert(code_out.end(), code, code + kHeaderWords);
  code_out[3] = bound;
  size_t next_load = 0;
  for (size_t index = 0; index < module.instructions_.size(); ++index) {
    if (index == decorations_at) {
      code_out.insert(code_out.end(),
                      {(4u << 16) | kOpDecorate, enable_id, kDecorationSpecId, kSpecIdEnable});
      for (uint32_t i = 0; i < kWordCount; ++i) {
        code_out.insert(code_out.end(), {(4u << 16) | kOpDecorate, word_ids[i], kDecorationSpecId,
                                         kSpecIdWordFirst + i});
      }
    }
    if (index == functions_begin) {
      if (new_bool_type) {
        code_out.insert(code_out.end(), {(2u << 16) | kOpTypeBool, bool_type});
      }
      code_out.insert(code_out.end(), {(3u << 16) | kOpSpecConstantFalse, bool_type, enable_id});
      for (uint32_t i = 0; i < kWordCount; ++i) {
        code_out.insert(code_out.end(),
                        {(4u << 16) | kOpSpecConstant, module.uint_type_, word_ids[i], 0});
      }
    }
    const size_t begin = code_out.size();
    const uint32_t* w = module.Words(index);
    const uint32_t count = module.instructions_[index].count;
    code_out.insert(code_out.end(), w, w + count);
    for (uint32_t i = 1; i < count; ++i) {
      auto replacement = replacements.find((uint64_t(index) << 32) | i);
      if (replacement != replacements.end()) {
        code_out[begin + i] = replacement->second;
      }
    }
    auto clone = clones.find(index);
    if (clone != clones.end()) {
      const size_t clone_begin = code_out.size();
      code_out.insert(code_out.end(), w, w + count);
      code_out[clone_begin + 2] = clone->second.id;
      for (uint32_t i = 3; i < count; ++i) {
        if (code_out[clone_begin + i] == clone->second.value) {
          code_out[clone_begin + i] = clone->second.select;
        }
      }
    }
    if (next_load < loads.size() && loads[next_load].index == index) {
      const Load& load = loads[next_load++];
      code_out.insert(code_out.end(), {(6u << 16) | kOpSelect, module.uint_type_, load.select,
                                       enable_id, word_ids[load.word], load.value});
    }
  }
  return true;
}

std::array<uint32_t, 4> DemandedBitsForTest(const uint32_t* code, size_t word_count, uint32_t id) {
  Module module(code, word_count);
  std::string error;
  if (!module.Parse(error)) {
    return kAllBits;
  }
  return module.Demand(id);
}

}  // namespace rex::graphics::vulkan::resolve_specialization
