"""Source checks for the clear view on its 1x owner switched off (patches 1510 and 1590, FH1 #1221).

The switch vulkan_clear_view_on_owner is on by default (1590). Switched off, a draw must be
drawn as before 1510: the classifier is not called, nothing is counted, so the minute line is not
written; the pipeline lookahead asks only with the switch on. These read the Vulkan command processor's sources (a device would be needed
to run them).

Run with: python -m pytest scripts/tests/test_clear_view_wiring.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
CP = REPO_ROOT / "src/graphics/vulkan/command_processor.cpp"
LOOKAHEAD = REPO_ROOT / "src/graphics/vulkan/fh1_pipeline_lookahead.cpp"
HEADER = REPO_ROOT / "include/rex/graphics/fh1_clear_view.h"


def squash(text):
    """The text without line comments and white space."""
    return re.sub(r"\s+", "", re.sub(r"//[^\n]*", "", text))


def function_body(source, qualified_name):
    match = re.search(r"\b" + re.escape(qualified_name) + r"\(", source)
    assert match, qualified_name
    start = source.index("{", source.index(")", match.end()))
    depth = 0
    for index in range(start, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[start : index + 1]
    raise AssertionError(qualified_name)


def block_after(text, head):
    """The braced block that follows `head` in squashed text."""
    start = text.index(head) + len(head)
    assert text[start] == "{", head
    depth = 0
    for index in range(start, len(text)):
        if text[index] == "{":
            depth += 1
        elif text[index] == "}":
            depth -= 1
            if depth == 0:
                return text[start : index + 1]
    raise AssertionError(head)


def test_default_on():
    assert "REXCVAR_DEFINE_BOOL(vulkan_clear_view_on_owner,true," in squash(CP.read_text())


def test_issue_draw_asks_only_with_the_switch_on():
    body = squash(function_body(CP.read_text(), "VulkanCommandProcessor::IssueDraw"))
    head = "if(is_rasterization_done&&REXCVAR_GET(vulkan_clear_view_on_owner))"
    assert body.count("Fh1ClearViewVerdict(") == 1
    assert "Fh1ClearViewVerdict(" in block_after(body, head)
    # The request is made only in that block, and the verdict starts as "not a view".
    assert body.count("Fh1RequestClearViewOnOwner(true)") == 1
    assert "Fh1RequestClearViewOnOwner(true)" in block_after(body, head)
    assert "fh1_clear_view::Verdictfh1_clear_view_verdict=fh1_clear_view::Verdict::kNotView;" in body
    # Assigned only in that block (apart from the owner answer after Update, which needs a request).
    outside = body.replace(block_after(body, head), "")
    assigned = re.findall(r"fh1_clear_view_verdict=(?!=)([^;=]+);", outside)
    assert assigned == ["fh1_clear_view::Verdict::kNotView", "fh1_clear_view::Verdict::kOwner"], assigned
    assert "if(fh1_clear_view_verdict==fh1_clear_view::Verdict::kOnOwner&&!fh1_clear_view_on_owner)" in outside


def test_counts_and_minute_line_only_for_views():
    source = squash(CP.read_text())
    body = squash(function_body(CP.read_text(), "VulkanCommandProcessor::IssueDraw"))
    count = block_after(body, "if(fh1_clear_view_verdict!=fh1_clear_view::Verdict::kNotView)")
    assert "++fh1_clear_view_counts_.verdicts[" in count
    assert body.count("++fh1_clear_view_counts_") == 1
    # The minute line only when a view was counted; there is no "switched off" verdict.
    assert (
        "if(constuint64_tclear_views=fh1_clear_view_counts_.candidates();"
        "clear_views&&fh1_clear_view_counts_.WorthAMinuteLine())" in source
    )
    assert "kOff" not in squash(HEADER.read_text())
    assert "switchedoff" not in squash(HEADER.read_text())


def test_host_setting_logged_once():
    body = squash(function_body(CP.read_text(), "VulkanCommandProcessor::Fh1ClearViewHostAllows"))
    once = block_after(body, "if(!fh1_clear_view_host_logged_)")
    assert "fh1_clear_view_host_logged_=true;" in once
    assert 'REXGPU_INFO("Clearviewsontheir1xowner:notusedwith{}",setting);' in once
    assert body.count("REXGPU_INFO(") == 1


def test_lookahead_asks_only_with_the_switch_on():
    text = squash(LOOKAHEAD.read_text())
    assert text.count("Fh1ClearViewVerdict(") == 1
    assert (
        "constboolclear_view_on_owner=is_rasterization_done&&REXCVAR_GET(vulkan_clear_view_on_owner)"
        "&&cp.Fh1ClearViewVerdict(" in text
    ), "the lookahead must test the switch (not negated) right before it asks"
