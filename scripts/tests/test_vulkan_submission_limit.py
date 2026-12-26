"""Exercise the Vulkan draw counter and split decision without a driver or GPU."""

import os
from pathlib import Path
import re
import subprocess


ROOT = Path(__file__).resolve().parents[2]
VK = ROOT / "src/graphics/vulkan"


def method(source, name):
    # Definitions in these files end with a column-zero brace. Limit all
    # marker searches to this method so they can't pick up a later command.
    signature = re.search(rf"^(?:bool|void) VulkanCommandProcessor::{name}\(", source, re.M)
    assert signature, name
    end = source.index("\n}", signature.end())
    return source[source.index("{", signature.end(), end) + 1:end]


def emitted_count(draw):
    draw = re.sub(r"//[^\n]*|/\*.*?\*/", "", draw, flags=re.S)
    indexed = re.search(r"deferred_command_buffer_\.CmdVkDrawIndexed\([^;]*\);\s*\n  }", draw)
    assert indexed, "missing end of indexed draw branch"
    emitted = draw[indexed.end():draw.index("if (fh1_breadcrumbs_on)", indexed.end())]
    # ReIGlue #56 optionally records the resolve producer here. Remove just
    # that call and its guard, keeping the accounting on either side of it.
    assert emitted.count("fh1_draws_in_submission") == 1, emitted
    emitted = re.sub(
        r"if \(is_rasterization_done\) \{\s*"
        r"render_target_cache_->Fh1RecordResolveProducer\([^;{}]*\);\s*\}",
        "", emitted, count=1,
    )
    # Both draw paths must reach one unconditional increment. Check the whole
    # method too, so a second charge during setup or inside a branch can't hide.
    assert re.fullmatch(r"\s*\+\+\s*fh1_draws_in_submission\s*;\s*", emitted), emitted
    writes = re.findall(
        r"(?:\+\+|--)\s*\(*\s*fh1_draws_in_submission\b"
        r"|\bfh1_draws_in_submission\s*\)*\s*(?:\+\+|--|[+-]?=(?!=))",
        draw,
    )
    assert len(writes) == 1, writes
    return emitted


def test_first_draw_of_submission(tmp_path):
    # Compile the actual split, opening reset and draw/resolve accounting sites.
    # The queue and command recording are simulated.
    source = (VK / "command_processor.cpp").read_text(encoding="utf-8")
    header = (ROOT / "include/rex/graphics/vulkan/command_processor.h").read_text(encoding="utf-8")
    ao = (VK / "fh1_world_ao.cpp").read_text(encoding="utf-8")
    draw = method(source, "IssueDraw")
    copy = method(source, "IssueCopy")
    readback = method(source, "IssueCopy_ReadbackResolvePath")
    note = method(source, "Fh1NoteResolve")
    begin = method(source, "BeginSubmission")
    before_draw = method(ao, "Fh1WorldAoBeforeDraw")

    def call(text):
        return re.search(r"\bBeginSubmission\([^()]*\)", text)[0]

    parts = {
        "BEGIN": re.search(r"bool BeginSubmission\([^;]+\);", header)[0][:-1],
        "OPEN": begin[begin.index("if (!submission_open_)"):begin.index("// Start a new deferred")],
        "COUNT": draw[
            draw.index("if (submission_open_ && frame_open_)"):draw.index("const RegisterFile&")
        ],
        "DRAW": call(draw),
        "COPY": call(copy),
        "EMITTED": emitted_count(draw),
        "NOTE": note[:note.index("if (!fh1_split_enabled_")],
        "RESOLVE": copy[copy.index("if (resolved)"):copy.index("if (resolved && fh1_test_aids_")],
        "READBACK": readback[
            readback.index("if (!render_target_cache_->Resolve("):readback.index("if (fh1_test_aids_")
        ],
        "RESUME": call(before_draw.split("ao_policy::PrepareResourcesForDraw(", 1)[1]),
    }
    code = Path(__file__).with_suffix(".cpp.in").read_text(encoding="utf-8")
    for name, part in parts.items():
        code = code.replace("@" + name + "@", part.strip())
    test = tmp_path / "submission.cpp"
    binary = tmp_path / ("submission.exe" if os.name == "nt" else "submission")
    test.write_text(code, encoding="utf-8")
    cxx = os.environ.get("CXX", "clang-cl" if os.name == "nt" else "c++")
    if Path(cxx).stem.lower() in ("cl", "clang-cl"):
        args = ["/nologo", "/std:c++20", "/EHsc", f"/I{VK}", str(test), f"/Fe:{binary}"]
    else:
        args = ["-std=c++20", "-I", str(VK), str(test), "-o", str(binary)]
    subprocess.run([cxx, *args], cwd=tmp_path, check=True, timeout=60)
    subprocess.run([binary], cwd=tmp_path, check=True, timeout=10)
