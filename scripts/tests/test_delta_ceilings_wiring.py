"""Source checks for the change-mask counter's ceilings (patch 1520, FH1 #607).

The players' IssueDraw and UpdateBindings are the untimed instances of templates whose timed
instances only the change-mask counter calls (1 draw in 16), so a player pays nothing for the
timers: no clock read and no test. The ledger calls the counter only with fh1_pass_delta_stats on
and only for draws that are not resolves. The Vulkan command processor needs a device, so this
reads the source.

Run with: python -m pytest scripts/tests/test_delta_ceilings_wiring.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
VULKAN = REPO_ROOT / "src/graphics/vulkan/command_processor.cpp"
VULKAN_H = REPO_ROOT / "include/rex/graphics/vulkan/command_processor.h"
LEDGER = REPO_ROOT / "src/graphics/fh1_pass_ledger.cpp"
COMMON = REPO_ROOT / "src/graphics/command_processor.cpp"


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def squash(text: str) -> str:
    return re.sub(r"\s+", "", text)


def function_body(source: str, signature: str) -> str:
    start = source.index(signature)
    open_brace = source.index("{", start)
    depth = 0
    for index in range(open_brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[open_brace + 1:index]
    raise AssertionError(f"unbalanced braces after {signature}")


def test_players_get_the_untimed_instances():
    vulkan = read(VULKAN)
    issue = function_body(vulkan, "bool VulkanCommandProcessor::IssueDraw(")
    assert squash(issue) == squash(
        "return IssueDrawImpl<false>(prim_type, index_count, index_buffer_info, major_mode_explicit);")
    header = read(VULKAN_H)
    assert squash("return UpdateBindingsImpl<false>(vertex_shader, pixel_shader);") in squash(header)
    # The timed instances only from the counter.
    timed_calls = re.findall(r"(?:IssueDrawImpl|UpdateBindingsImpl)<true>", vulkan)
    assert len(timed_calls) == 1, timed_calls
    body = function_body(vulkan, "bool VulkanCommandProcessor::Fh1PassLedgerDeltaIssueDraw(")
    assert "IssueDrawImpl<true>" in body
    # Inside the templates, the step clocks go only through the two helpers, which are no-ops in
    # the untimed instance.
    impl = function_body(vulkan, "bool VulkanCommandProcessor::IssueDrawImpl(")
    assert "steady_clock::now()" not in "".join(
        line for line in impl.splitlines() if "Fh1Delta" in line)
    assert impl.count("Fh1DeltaNow<kFh1Timed>()") == 5
    assert impl.count("Fh1DeltaStop<kFh1Timed>(") == 5
    assert "UpdateBindingsImpl<kFh1Timed>(" in impl
    bindings = function_body(vulkan, "bool VulkanCommandProcessor::UpdateBindingsImpl(")
    assert bindings.count("Fh1DeltaNow<kFh1Timed>()") == 1
    assert bindings.count("Fh1DeltaStop<kFh1Timed>(") == 1
    helpers = header[header.index("static uint64_t Fh1DeltaNow()"):]
    helpers = helpers[:helpers.index("struct Fh1DeltaState;") if "struct Fh1DeltaState;" in helpers else 2000]
    assert squash("if constexpr (kFh1Timed) {") in squash(helpers)


def test_ledger_calls_the_counter_only_with_the_delta_switch():
    ledger = function_body(read(LEDGER), "bool CommandProcessor::Fh1LedgerIssueDraw(")
    assert squash("if (l.delta && !copy) {") in squash(ledger)
    assert squash("l.delta && !copy ? Fh1PassLedgerDeltaIssueDraw(") in squash(ledger)
    after = ledger.index("Fh1PassLedgerDeltaAfter(delta_timed);")
    assert ledger.rfind("if (l.delta) {", 0, after) >= 0
    # The players' path: the ledger hook stays behind the one test of fh1_ledger_rec_.
    common = read(COMMON)
    assert squash("if (fh1_ledger_rec_) [[unlikely]] {") in squash(common)
