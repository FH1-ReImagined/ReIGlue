"""Check Vulkan dynamic constants wiring (patch 1760, FH1 #1137).

Offsets select per-draw slices of the same buffer. Only the buffer and range
identify the descriptor, and a recycled set must be written again.

Run with: python -m pytest scripts/tests/test_vulkan_constants_wiring.py
"""

from pathlib import Path
import re


ROOT = Path(__file__).resolve().parents[2]


def flat(path):
    source = (ROOT / path).read_text(encoding="utf-8")
    return re.sub(r"\s+", "", re.sub(r"//[^\n]*|/\*.*?\*/", "", source, flags=re.S))


CP = flat("src/graphics/vulkan/command_processor.cpp")
HEADER = flat("include/rex/graphics/vulkan/command_processor.h")
BIND = CP.split("boolVulkanCommandProcessor::UpdateBindings(", 1)[1].split(
    "uint32_tVulkanCommandProcessor::WriteTransientTextureBindings(", 1
)[0]


def test_constants_key_uses_every_buffer_and_range_but_binds_the_offset():
    assert (
        "usingDynamicConstantsKey=std::array<uint64_t,2*SpirvShaderTranslator::kConstantBufferCount>;"
        in HEADER
    )
    key = BIND.split("DynamicConstantsKeydynamic_key;", 1)[1].split(
        "dynamic_constants_sets_.Find(", 1
    )[0]
    assert "for(uint32_ti=0;i<SpirvShaderTranslator::kConstantBufferCount;++i){" in key
    assert "constVkDescriptorBufferInfo&info=current_constant_buffer_infos_[i];" in key
    assert "dynamic_key[2*i]=uint64_t(info.buffer);dynamic_key[2*i+1]=info.range;" in key
    assert key.count("dynamic_key[") == 2
    guard = key.index("if(info.offset>UINT32_MAX){")
    offset = key.index("dynamic_offsets[i]=uint32_t(info.offset);")
    assert "returnfalse;" in key[guard:offset]
    assert "dynamic_infos[i]=info;dynamic_infos[i].offset=0;" in key
    assert "dynamic_uniform_constants_?&dynamic_infos[i]:&current_constant_buffer_infos_[i]" in BIND
    assert (
        "bind_dynamic?SpirvShaderTranslator::kConstantBufferCount:0,"
        "bind_dynamic?dynamic_offsets:nullptr" in BIND
    )


def test_constants_memo_is_bounded_by_frame_and_pool_lifetime():
    assert "DescriptorMemo<VkDescriptorSet,512,256>dynamic_constants_sets_;" in HEADER
    reset = CP.split("voidVulkanCommandProcessor::ClearTransientDescriptorPools(){", 1)[1].split(
        "voidVulkanCommandProcessor::", 1
    )[0]
    assert "transient_descriptor_allocator_dynamic_uniform_buffer_.Reset();" in reset
    assert "dynamic_constants_sets_.Clear();dynamic_constants_frame_=UINT64_MAX;" in reset
    rollover = (
        "if(dynamic_constants_frame_!=frame_current_){dynamic_constants_sets_.Clear();"
        "dynamic_constants_frame_=frame_current_;}"
    )
    words = "dynamic_key.data(),uint32_t(dynamic_key.size()),dynamic_hash"
    find = BIND.index("constants_descriptor_set=dynamic_constants_sets_.Find(" + words + ");")
    insert = BIND.index("dynamic_constants_sets_.Insert(" + words + ",")
    hashed = BIND.index(
        "dynamic_hash=fh1_descriptor_memo::HashWords(dynamic_key.data(),dynamic_key.size())"
    )
    assert BIND.index(rollover) < hashed < find
    miss = BIND.index("if(constants_descriptor_set==VK_NULL_HANDLE){")
    retire = BIND.index(
        "constants_transient_descriptors_used_.emplace_back(frame_current_,constants_descriptor_set);"
    )
    assert find < miss < retire < insert
