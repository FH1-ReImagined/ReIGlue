"""Check Vulkan dynamic constants wiring (patch 1760, FH1 #1137).

Offsets select per-draw slices of the same buffer. Only the buffer and range
identify the descriptor, and a recycled set must be written again.

The CPU retry test needs a C++20 compiler on PATH (CXX). No Vulkan SDK or GPU is needed.
Run with: python -m pytest scripts/tests/test_vulkan_constants_wiring.py
"""

import os
from pathlib import Path
import re
import subprocess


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


def test_constants_publish_only_written_misses(tmp_path):
    """Fail either texture allocation after staging constants, then retry in the same frame."""
    source = (ROOT / "src/graphics/vulkan/command_processor.cpp").read_text(encoding="utf-8")
    header = (ROOT / "include/rex/graphics/vulkan/command_processor.h").read_text(encoding="utf-8")
    memo = header.index("  using DynamicConstantsKey")
    declarations = header[memo:header.index("  uint64_t binding_draws_", memo)]
    update = source.index("bool VulkanCommandProcessor::UpdateBindings(")
    start = source.index("  std::array<VkWriteDescriptorSet,", update)
    batch = source[start:source.index("  uint32_t descriptor_sets_needed =", start)]

    harness = Path(__file__).with_suffix(".cpp.in").read_text(encoding="utf-8")
    harness = harness.replace("  // CONSTANTS_MEMO", declarations)
    harness = harness.replace("    // DESCRIPTOR_BATCH", batch)
    cpp = tmp_path / "constants.cpp"
    binary = tmp_path / ("constants.exe" if os.name == "nt" else "constants")
    cpp.write_text(harness, encoding="utf-8")
    cxx = os.environ.get("CXX", "clang-cl" if os.name == "nt" else "c++")
    include = ROOT / "include"
    if Path(cxx).stem.lower() in ("cl", "clang-cl"):
        flags = ["/nologo", "/std:c++20", "/EHsc", "/W4", f"/I{include}", f"/Fe:{binary}"]
    else:
        flags = ["-std=c++20", "-Wall", "-Wextra", f"-I{include}", "-o", str(binary)]
    subprocess.run([cxx, *flags, str(cpp)], cwd=tmp_path, check=True, timeout=60)
    subprocess.run([str(binary)], cwd=tmp_path, check=True, timeout=10)
