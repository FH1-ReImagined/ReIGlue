"""Source checks for the build title and build line (patch 1420).

The window title is what players see, and the fork's public name is ReIGlue.

Run with: python -m pytest scripts/tests/test_build_title.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
VERSION_H_IN = REPO_ROOT / "include/rex/version.h.in"
REX_APP = REPO_ROOT / "src/ui/rex_app.cpp"


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def definition(name: str) -> str:
    """The body of `#define name ...`, backslash continuations joined into one line."""
    source = read(VERSION_H_IN).replace("\r\n", "\n")
    joined = re.sub(r"\\\n[ \t]*", " ", source)
    match = re.search(rf"^#define {name}[ \t]+(.*)$", joined, re.MULTILINE)
    assert match, f"{name} is not defined in {VERSION_H_IN}"
    return match.group(1).strip()


def test_title_names_the_fork():
    assert definition("REXGLUE_BUILD_TITLE").startswith('"[ReIGlue v" REXGLUE_VERSION_STRING')


def test_build_line_names_the_fork():
    assert definition("REXGLUE_BUILD_STAMP").startswith('"build: ReIGlue v" REXGLUE_VERSION_STRING')


def test_no_lower_case_rexglue_in_the_definitions():
    for name in ("REXGLUE_BUILD_TITLE", "REXGLUE_BUILD_STAMP"):
        body = definition(name)
        text = re.sub(r"\bREXGLUE_\w+", "", body)  # the macros it uses are not what players see
        assert "rexglue" not in text.lower(), f"{name}: {body}"


def test_window_title_keeps_the_app_name_first():
    source = read(REX_APP)
    assert 'std::string(GetName()) + " " + REXGLUE_BUILD_TITLE' in source
    assert "window_->SetTitle(title)" in source
