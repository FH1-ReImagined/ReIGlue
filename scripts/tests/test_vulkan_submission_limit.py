"""Exercise the Vulkan draw counter and split decision without a driver or GPU."""

import os
from pathlib import Path
import re
import subprocess


ROOT = Path(__file__).resolve().parents[2]
VK = ROOT / "src/graphics/vulkan"


def test_first_draw_of_submission(tmp_path):
    # Compile the actual split, opening reset and draw/resolve accounting sites.
    # The queue and command recording are simulated.
    source = (VK / "command_processor.cpp").read_text(encoding="utf-8")
    header = (ROOT / "include/rex/graphics/vulkan/command_processor.h").read_text(encoding="utf-8")
    ao = (VK / "fh1_world_ao.cpp").read_text(encoding="utf-8")
    draw = source.split("bool VulkanCommandProcessor::IssueDraw(", 1)[1]
    copy = source.split("bool VulkanCommandProcessor::IssueCopy()", 1)[1]
    readback = source.split("bool VulkanCommandProcessor::IssueCopy_ReadbackResolvePath()", 1)[1]
    note = source.split("void VulkanCommandProcessor::Fh1NoteResolve(", 1)[1].split("{", 1)[1]
    submitted = draw.split("deferred_command_buffer_.CmdVkDrawIndexed(", 1)[1].split("}", 1)[1]
    begin = source.split("bool VulkanCommandProcessor::BeginSubmission(", 1)[1]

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
        "EMITTED": submitted[:submitted.index("if (fh1_breadcrumbs_on)")],
        "NOTE": note[:note.index("if (!fh1_split_enabled_")],
        "RESOLVE": copy[copy.index("if (resolved)"):copy.index("if (resolved && fh1_test_aids_")],
        "READBACK": readback[
            readback.index("if (!render_target_cache_->Resolve("):readback.index("if (fh1_test_aids_")
        ],
        "RESUME": call(ao.split("ao_policy::PrepareResourcesForDraw(", 1)[1]),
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
