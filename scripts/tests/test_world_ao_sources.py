"""Check the Vulkan world AO input guards. With glslang on PATH, also compile each compute pass."""

from pathlib import Path
import re
import shutil
import subprocess
from unittest import SkipTest

SOURCE = Path(__file__).resolve().parents[2] / "src/graphics/vulkan/fh1_world_ao.cpp"


def shader(name: str) -> str:
    source = SOURCE.read_text(encoding="utf-8")
    return source.split(f'{name}[] = R"glsl(', 1)[1].split(')glsl"', 1)[0]


def code(name: str) -> str:
    return re.sub(r"\s+", "", re.sub(r"//[^\n]*", "", shader(name)))


def test_undersized_depth_clears_both_passes_before_sampling():
    # The AO grid may be half the size required by the source fetches.
    header = code("kComputeHeader")
    assert "boolcoversScene(ivec2extent){returnall(greaterThanEqual(extent,pc.size.zw));}" in header
    assert "textureSize(" not in header  # no repeated checks inside the per-tap helpers
    for name, store in (
        ("kPrepare", "imageStore(zImage,p,vec4(0.0));"),
        ("kCompose", "imageStore(factorImage,t,vec4(1.0));"),
    ):
        body = code(name)
        guard = "if(!coversScene(textureSize(depthTex,0).xy)){" + store + "return;}"
        # Padded invocations must exit before even the neutral store.
        assert body.index("return;") < body.index(guard)
        assert body.count("textureSize(depthTex,") == 1
        assert body.index(guard) < body.index("for(") < body.index("depthAt(")


def test_stencil_needs_a_real_view_covering_the_scene():
    # Without a packed view the descriptor aliases depth. The cache can also return a 1x1 view.
    body = code("kCompose")
    guard = "boolhasStencil=pc.misc.y!=0&&coversScene(textureSize(packedTex,0).xy);"
    assert body.count("textureSize(packedTex,") == 1
    assert body.index(guard) < body.index("for(") < body.index("hasStencil&&keepsItsShading(q)")


def test_world_ao_compute_shaders_compile(tmp_path):
    compiler = shutil.which("glslangValidator") or shutil.which("glslang")
    if not compiler:
        raise SkipTest("glslang CLI unavailable")
    header = shader("kComputeHeader")
    for name, define in (
        ("kPrepare", ""),
        ("kOcclusion", ""),
        ("kBlur", "#define BLUR_VERTICAL false\n"),
        ("kBlur", "#define BLUR_VERTICAL true\n"),
        ("kCompose", ""),
    ):
        source = tmp_path / f"{name}.comp"
        source.write_text(header + define + shader(name), encoding="utf-8")
        subprocess.run([compiler, "-V", "-Od", str(source)], cwd=tmp_path, check=True, timeout=30)
