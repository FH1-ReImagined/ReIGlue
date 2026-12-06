"""rexglue.exe's Windows application manifest (1230): the UTF-8 active code page and asInvoker,
embedded through the resource script with the linker's own manifest off. A source check that
runs everywhere; the built exe is checked on Windows by the game's CI (its sdk-windows job)."""

import re
import xml.etree.ElementTree as ET
from pathlib import Path

REXGLUE = Path(__file__).resolve().parents[2] / "src" / "rexglue"
ASM_V3 = "{urn:schemas-microsoft-com:asm.v3}"
WS_2019 = "{http://schemas.microsoft.com/SMI/2019/WindowsSettings}"


def test_manifest_asks_for_the_utf8_code_page_and_as_invoker():
    root = ET.parse(REXGLUE / "rexglue.manifest").getroot()
    pages = root.findall(f"./{ASM_V3}application/{ASM_V3}windowsSettings/{WS_2019}activeCodePage")
    assert [p.text.strip() for p in pages] == ["UTF-8"]
    levels = root.findall(f".//{ASM_V3}requestedExecutionLevel")
    assert [lv.get("level") for lv in levels] == ["asInvoker"]


def test_resource_script_embeds_it_as_the_process_manifest():
    rc = (REXGLUE / "rexglue_manifest.rc.in").read_text(encoding="utf-8")
    assert re.search(r'^1 24 "@REXGLUE_MANIFEST_FILE@"$', rc, re.M)


def test_cmake_embeds_it_on_windows_only_with_the_linker_manifest_off():
    text = (REXGLUE / "CMakeLists.txt").read_text(encoding="utf-8")
    block = re.search(r"^if\(WIN32\)\n(.*?)^endif\(\)", text[text.index("rexglue.manifest"):], re.M | re.S)
    assert block, "the manifest lines are not in an if(WIN32) block"
    body = block.group(1)
    assert '"${CMAKE_CURRENT_SOURCE_DIR}/rexglue.manifest"' in body
    assert "configure_file(rexglue_manifest.rc.in" in body
    assert re.search(r"target_sources\(rexglue PRIVATE", body)
    assert '"LINKER:/MANIFEST:NO"' in body
