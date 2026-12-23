"""Source checks for the release of Vulkan readback buffers (patch 1500, FH1 #1182).

A buffer that leaves its map with a copy in flight needs more than 256 keys, which a normal run does
not reach, so these checks read the source: the eviction and the give-back free only through
Fh1DestroyReadback, which waits for the submission of the last copy, and the paths that copy into a
buffer record that submission.

Run with: python -m pytest scripts/tests/test_vulkan_readback_release_wiring.py
"""

from pathlib import Path
import re

VULKAN = Path(__file__).resolve().parents[2] / "src/graphics/vulkan/command_processor.cpp"


def body(name):
    """The body of `VulkanCommandProcessor::name(...)` without line comments and white space."""
    source = re.sub(r"//[^\n]*", "", VULKAN.read_text(encoding="utf-8"))
    match = re.search(r"\bVulkanCommandProcessor::" + name + r"\([^;{]*\{", source)
    assert match, name
    depth = 0
    for index in range(match.end() - 1, len(source)):
        depth += {"{": 1, "}": -1}.get(source[index], 0)
        if depth == 0:
            return re.sub(r"\s+", "", source[match.end() - 1 : index + 1])
    raise AssertionError(name)


def test_eviction_and_give_back_free_only_through_the_rule():
    for name, call in (
        ("EvictOldReadbackBuffers", "for(uint32_ti=0;i<2;++i)Fh1DestroyReadback(readback,i);"),
        ("Fh1GiveBackReadback", "else{Fh1DestroyReadback(readback,index);return;}"),
    ):
        flat = body(name)
        assert call in flat, name
        for direct in ("vkDestroyBuffer", "vkFreeMemory", "destroy_buffers_", "destroy_memory_"):
            assert direct not in flat, (name, direct)


def test_destroy_waits_for_the_last_copy():
    flat = body("Fh1DestroyReadback")
    assert (
        "constuint64_tdestroy_after=fh1_readback_release::ReleaseAfterSubmission("
        "readback.submission_written[index],submission_completed_);if(destroy_after){"
    ) in flat
    late, now = flat[flat.index("if(destroy_after){") :].split("}else{", 1)
    assert "destroy_buffers_.emplace_back(destroy_after,readback.buffers[index]);" in late
    assert "destroy_memory_.emplace_back(destroy_after,readback.memories[index]);" in late
    assert "vkDestroyBuffer" not in late and "vkFreeMemory" not in late
    assert "vkDestroyBuffer(" in now and "vkFreeMemory(" in now
    # The slot is emptied after the rule has read its submission.
    assert flat.index("ReleaseAfterSubmission(") < flat.index("readback.submission_written[index]=0;")


def test_a_spare_waits_for_the_newest_copy_of_its_slot():
    assert (
        "spare.submission=std::max(submission,readback.submission_written[index]);"
    ) in body("Fh1GiveBackReadback")


def test_copies_record_their_submission():
    for name in ("IssueCopy_ReadbackResolvePath", "IssueDraw_MemexportReadbackFastPath"):
        flat = body(name)
        record = "readback.submission_written[write_index]=GetCurrentSubmission();"
        assert flat.count(record) == 1, name
        assert flat.rindex("CmdVkCopyBuffer(") < flat.index(record), name


def test_the_full_memexport_path_waits_when_its_wait_fails():
    flat = body("IssueDraw_MemexportReadbackFullPath")
    submission = flat.index("constuint64_tcopy_submission=GetCurrentSubmission();")
    wait = flat.index("if(!AwaitAllQueueOperationsCompletion()){")
    assert flat.index("CmdVkCopyBuffer(") < submission < wait
    failed = flat[wait : flat.index("returntrue;", wait)]
    assert "unfinished.submission_written[0]=copy_submission;Fh1DestroyReadback(unfinished,0);" in failed
    assert "vkDestroyBuffer" not in failed and "vkFreeMemory" not in failed
