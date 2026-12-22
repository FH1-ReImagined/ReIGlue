"""Source checks for where the Vulkan command processor ends its occlusion queries (patch 1490,
FH1 #1216).

BeginGuestOcclusionQuery ends the render pass before it records vkCmdBeginQuery, so a query is
always begun outside a render pass. Vulkan then wants it ended outside one too
(VUID-vkCmdEndQuery-None-07007: a query ended inside a subpass must have been begun in it). The
draws inside the query may begin and end render passes of their own; that is allowed. So every
place that records vkCmdEndQuery ends the render pass first, with no command recorded between.
The command processor needs a Vulkan device, so this reads the source.

Run with: python -m pytest scripts/tests/test_occlusion_query_order.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
VULKAN = REPO_ROOT / "src/graphics/vulkan/command_processor.cpp"

# Anything that records a command or may begin a render pass.
RECORDS = re.compile(r"deferred_command_buffer(?:_|\(\))\.Cmd\w+\(|command_buffer\.Cmd\w+\(|"
                     r"SubmitBarriers\w*\(|BeginSubmission\(")


def statements_before(source: str, position: int) -> str:
    """The function body from its opening brace to `position`."""
    start = source.rfind("\nbool VulkanCommandProcessor::", 0, position)
    start = max(start, source.rfind("\nvoid VulkanCommandProcessor::", 0, position))
    return source[source.index("{", start) + 1:position]


def test_begin_is_outside_a_render_pass():
    source = VULKAN.read_text(encoding="utf-8")
    begins = [m.start() for m in re.finditer(r"\.CmdVkBeginQuery\(", source)]
    assert begins, "no vkCmdBeginQuery found"
    for position in begins:
        before = statements_before(source, position)
        last_end = before.rfind("EndRenderPass();")
        assert last_end >= 0, "a query begun without ending the render pass first"
        between = before[last_end + len("EndRenderPass();"):]
        # Only the pool reset may come between.
        assert [m.group(0) for m in RECORDS.finditer(between)] in ([], ["command_buffer.CmdVkResetQueryPool("]), between


def test_every_end_is_outside_a_render_pass():
    source = VULKAN.read_text(encoding="utf-8")
    ends = [m.start() for m in re.finditer(r"\.CmdVkEndQuery\(", source)]
    assert len(ends) >= 5, ends  # the guest end, a begin without an end, EndGuestOcclusionQuery,
    # DisableHostOcclusionQueries, EndSubmission
    for position in ends:
        before = statements_before(source, position)
        last_end = before.rfind("EndRenderPass();")
        line = source.count("\n", 0, position) + 1
        assert last_end >= 0, f"line {line}: vkCmdEndQuery without ending the render pass first"
        between = before[last_end + len("EndRenderPass();"):]
        recorded = [m.group(0) for m in RECORDS.finditer(between)]
        assert not recorded, f"line {line}: recorded between the render pass end and the query end: {recorded}"
