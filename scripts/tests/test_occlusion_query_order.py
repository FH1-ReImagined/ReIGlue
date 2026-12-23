"""Source checks for where the Vulkan command processor begins and ends its occlusion queries
(patch 1490, FH1 #1216).

BeginGuestOcclusionQuery ends the render pass before it records vkCmdBeginQuery, so a query is
always begun outside a render pass. Vulkan then wants it ended outside one too
(VUID-vkCmdEndQuery-None-07007: a query ended inside a subpass must have been begun in it). The
draws inside the query may begin and end render passes of their own; that is allowed. So every
place that records vkCmdBeginQuery or vkCmdEndQuery ends the render pass first (a statement of its
own, not under a condition), with no command recorded between, and a debug assert says no render
pass is open there. And a query is ended once: a function that records a query's end does not then
end the submission (which ends a query still marked open) before it clears the open query.
The command processor needs a Vulkan device, so this reads the source; the asserts check the same
in debug runs.

Run with: python -m pytest scripts/tests/test_occlusion_query_order.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
VULKAN = REPO_ROOT / "src/graphics/vulkan/command_processor.cpp"

# Anything that records a command or may begin a render pass.
RECORDS = re.compile(r"(?:deferred_command_buffer(?:_|\(\))|command_buffer)\.Cmd\w+\(|"
                     r"SubmitBarriers\w*\(|BeginSubmission\(")
QUERY = re.compile(r"\.CmdVk(Begin|End)Query\(")
# EndRenderPass() as a statement of its own: at the start of a line, not under an `if (...)` on
# that line, not CmdVkEndRenderPass.
END_PASS = re.compile(r"^[ \t]*EndRenderPass\(\);", re.M)
FUNCTION = re.compile(r"^[A-Za-z_][\w:<>,*& ]*\bVulkanCommandProcessor::(\w+)\(", re.M)


def without_comments(text: str) -> str:
    """Comments blanked out (same length, so positions and line numbers stay)."""
    text = re.sub(r"//[^\n]*", lambda m: " " * len(m.group(0)), text)
    return re.sub(r"/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m.group(0)), text, flags=re.S)


def source() -> str:
    return without_comments(VULKAN.read_text(encoding="utf-8"))


def functions(text: str):
    """(name, body start, body end) of every VulkanCommandProcessor member defined in the file."""
    for match in FUNCTION.finditer(text):
        open_brace = text.find("{", match.end())
        if text.find(";", match.end(), open_brace) >= 0:
            continue  # a declaration or a call, not a definition
        depth = 0
        for index in range(open_brace, len(text)):
            if text[index] == "{":
                depth += 1
            elif text[index] == "}":
                depth -= 1
                if depth == 0:
                    yield match.group(1), open_brace + 1, index
                    break


def enclosing(text: str, position: int):
    for name, start, end in functions(text):
        if start <= position < end:
            return name, start
    raise AssertionError(f"line {text.count(chr(10), 0, position) + 1}: not inside a member")


def test_every_query_command_comes_right_after_a_render_pass_end():
    text = source()
    found = list(QUERY.finditer(text))
    assert len(found) >= 5, len(found)  # one begin; the guest end, a begin without an end,
    # EndGuestOcclusionQuery, EndSubmission
    for match in found:
        line = text.count("\n", 0, match.start()) + 1
        name, start = enclosing(text, match.start())
        before = text[start:match.start()]
        ends = list(END_PASS.finditer(before))
        assert ends, f"line {line} ({name}): no render pass end before the query command"
        between = before[ends[-1].end():]
        recorded = [m.group(0) for m in RECORDS.finditer(between)]
        if match.group(1) == "Begin":  # the pool reset may come before a begin
            recorded = [r for r in recorded if r != "command_buffer.CmdVkResetQueryPool("]
        assert not recorded, f"line {line} ({name}): recorded in between: {recorded}"
        statement_start = text.rfind("\n", 0, match.start())
        assert "assert_false(in_render_pass_);" in text[text.rfind("\n", 0, statement_start):statement_start], \
            f"line {line} ({name}): no assert_false(in_render_pass_) right before the query command"


def test_a_query_is_ended_once():
    text = source()
    for name, start, end in functions(text):
        body = text[start:end]
        for match in re.finditer(r"\.CmdVkEndQuery\(", body):
            submission = body.find("EndSubmission(", match.end())
            if submission < 0:
                continue
            # The open query must be cleared before that EndSubmission (before or after its end
            # was recorded, as EndGuestOcclusionQuery clears it first).
            cleared = body.rfind("active_occlusion_query_ = {}", 0, submission)
            line = text.count("\n", 0, start + match.start()) + 1
            assert cleared >= 0, (
                f"line {line} ({name}): the query's end is recorded, then EndSubmission ends it "
                "again (it is still marked open)")
