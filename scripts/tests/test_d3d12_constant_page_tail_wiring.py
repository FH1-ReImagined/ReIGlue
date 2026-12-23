"""Source checks for the Direct3D 12 constants page tail test switch (patch 1530, FH1 #1093).

The Direct3D 12 command processor only builds on Windows, so these checks read the sources:
d3d12_constant_page_tail_bytes is defined once (0, a debug-only restart setting) and read once in
SetupContext, where it goes to the constants upload pool and one log line says its value; every
root constant buffer view the command processor sets has its address from that pool; nothing sets
a root shader resource or unordered access view; no other upload pool gets a tail; the pool's
pages are made page_buffer_size() bytes; and the device-lost address log compares canonical
addresses (fh1_constant_pages.h, tested in tests/d3d12_readback_lifetime_test.cpp).

Run with: python -m pytest scripts/tests/test_d3d12_constant_page_tail_wiring.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
SRC = REPO_ROOT / "src"
INCLUDE = REPO_ROOT / "include"
D3D12 = SRC / "graphics/d3d12/command_processor.cpp"
POOL = SRC / "ui/d3d12/d3d12_upload_buffer_pool.cpp"
POOL_HEADER = INCLUDE / "rex/ui/d3d12/d3d12_upload_buffer_pool.h"
BASE_HEADER = INCLUDE / "rex/ui/graphics_upload_buffer_pool.h"
DEFERRED = SRC / "graphics/d3d12/deferred_command_list.cpp"


def read(path):
    return path.read_text(encoding="utf-8")


def squash(text):
    """The text without line comments and white space."""
    return re.sub(r"\s+", "", re.sub(r"//[^\n]*", "", text))


def function_body(source, owner, name):
    """The body of `owner::name(...)` (from its first brace to the matching one)."""
    match = re.search(r"\b" + owner + "::" + name + r"\(", source)
    assert match, name
    start = source.index("{", match.end())
    depth = 0
    for index in range(start, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[start : index + 1]
    raise AssertionError(name)


def all_sources():
    for root in (SRC, INCLUDE):
        for path in list(root.rglob("*.cpp")) + list(root.rglob("*.h")):
            yield path, read(path)


def test_switch_defined_once_off_by_default():
    definitions = [
        path
        for path, text in all_sources()
        if re.search(r"REXCVAR_DEFINE_\w+\(\s*d3d12_constant_page_tail_bytes\b", text)
    ]
    assert definitions == [D3D12]
    definition = re.search(
        r"REXCVAR_DEFINE_UINT32\(\s*d3d12_constant_page_tail_bytes,\s*0,\s*\"GPU/D3D12\","
        r"(.*?\.debug_only\(\);)",
        read(D3D12),
        re.S,
    )
    assert definition, "a uint32, 0 by default, in GPU/D3D12, debug only"
    assert "REXCVAR_DEFINE" not in definition.group(1)
    assert "kRequiresRestart" in definition.group(1)
    reads = [
        (path, len(re.findall(r"REXCVAR_GET\(d3d12_constant_page_tail_bytes\)", text)))
        for path, text in all_sources()
    ]
    assert [(path, count) for path, count in reads if count] == [(D3D12, 1)]


def test_read_in_setup_and_given_to_the_constants_pool_with_one_log_line():
    setup = function_body(read(D3D12), "D3D12CommandProcessor", "SetupContext")
    assert "REXCVAR_GET(d3d12_constant_page_tail_bytes)" in setup
    flat = squash(setup)
    assert (
        "constuint32_tconstant_page_tail_bytes="
        "fh1_constant_pages::ClampTailBytes(constant_page_tail_requested);"
    ) in flat
    assert '"constantsupload",constant_page_tail_bytes);' in flat
    # The line is unconditional: after the pool is made and before the next block.
    made = flat.index('"constantsupload",constant_page_tail_bytes);')
    line = flat.index('REXGPU_INFO("Constantspagetail:', made)
    assert flat.index("if(bindless_resources_used_){", made) > line
    assert "(d3d12_constant_page_tail_bytes={}{}, a test switch{})" in setup


def test_every_root_constant_buffer_view_comes_from_the_constants_pool():
    source = read(D3D12)
    flat = squash(source)
    # Every root constant buffer view set takes one of the bindings' addresses.
    views = re.findall(r"D3DSet(?:Graphics|Compute)RootConstantBufferView\((\w+),([^;]*)\);", flat)
    assert len(views) == 7, "fetch, float vertex and pixel, system, bool/loop, 2 descriptor indices"
    bindings = set()
    for _, address in views:
        match = re.fullmatch(r"(cbuffer_binding_\w+_)\.address\)?", address)
        assert match, address
        bindings.add(match.group(1))
    assert bindings == {
        "cbuffer_binding_system_",
        "cbuffer_binding_float_vertex_",
        "cbuffer_binding_float_pixel_",
        "cbuffer_binding_bool_loop_",
        "cbuffer_binding_fetch_",
        "cbuffer_binding_descriptor_indices_vertex_",
        "cbuffer_binding_descriptor_indices_pixel_",
    }
    # Each binding's address is written only as the out parameter of a constants pool request.
    for binding in bindings:
        assert not re.search(binding + r"\.address=", flat), binding
        writes = [m.start() for m in re.finditer("&" + binding + r"\.address", flat)]
        assert len(writes) == 1, binding
        request = flat.rfind("constant_buffer_pool_->Request(", 0, writes[0])
        assert request != -1 and ";" not in flat[request : writes[0]], binding
    # Root shader resource and unordered access views: only the deferred list's replay has them.
    for path, text in all_sources():
        if path in (DEFERRED, INCLUDE / "rex/graphics/d3d12/deferred_command_list.h"):
            continue
        assert not re.search(r"Root(?:ShaderResource|UnorderedAccess)View\(", text), path
        assert not re.search(r"D3D12_ROOT_PARAMETER_TYPE_(?:SRV|UAV)\b", text), path


def test_only_the_constants_pool_gets_a_tail():
    pools = []
    for path, text in all_sources():
        for match in re.finditer(r"std::make_unique<(?:ui::d3d12::)?D3D12UploadBufferPool>\(", text):
            depth = 1
            end = match.end()
            while depth:
                depth += {"(": 1, ")": -1}.get(text[end], 0)
                end += 1
            pools.append((path, squash(text[match.end() : end - 1])))
    assert len(pools) == 5, "constants, frame index, transfer vertex, shared memory upload, UI"
    with_tail = [args for _, args in pools if args.endswith(",constant_page_tail_bytes")]
    assert len(with_tail) == 1 and '"constantsupload"' in with_tail[0]
    for path, args in pools:
        if args in with_tail:
            continue
        # provider, page size, name: the tail's default (none) for every other pool.
        depth = 0
        commas = 0
        for char in args:
            depth += {"(": 1, ")": -1}.get(char, 0)
            commas += char == "," and depth == 0
        assert commas == 2, (path, args)


def test_pool_makes_its_buffers_with_the_tail_and_the_base_is_untouched():
    header = squash(read(POOL_HEADER))
    assert "constchar*name=nullptr,size_ttail_bytes=0);" in header
    pool = read(POOL)
    create = squash(function_body(pool, "D3D12UploadBufferPool", "CreatePageImplementation"))
    assert "constsize_tbuffer_size=page_buffer_size();" in create
    assert "FillBufferResourceDesc(buffer_desc,buffer_size,D3D12_RESOURCE_FLAG_NONE);" in create
    assert "page_size_" not in create.replace("page_size_+", "")
    size = squash(function_body(pool, "D3D12UploadBufferPool", "page_buffer_size"))
    assert (
        "returnrex::align(page_size_+tail_bytes_,size_t(D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT));"
        in size
    )
    # The base class (shared with Vulkan) hands out page_size_ and knows nothing of a tail.
    assert not re.search(r"\btail", read(BASE_HEADER))
    assert not re.search(r"\btail", read(SRC / "ui/graphics_upload_buffer_pool.cpp"))


def test_address_log_compares_canonical_addresses():
    body = function_body(read(D3D12), "D3D12CommandProcessor", "LogReadbackAddressesNear")
    flat = squash(body)
    assert flat.startswith("{usingfh1_constant_pages::CanonicalGpuAddress;"
                           "constuint64_tfault_address=CanonicalGpuAddress(fault_address_raw);")
    assert "fault_address_raw" not in flat[flat.index("fault_address_raw)") + 18 :]
    assert "RangeDistance(CanonicalGpuAddress(ring.Newest(i).address)," in flat
    assert "constuint64_tevent_address=CanonicalGpuAddress(event.address);" in flat
    assert "event.address" not in flat.replace("ring.Newest(i).address", "").replace(
        "CanonicalGpuAddress(event.address)", ""
    )
    assert "starts[i]=CanonicalGpuAddress(pages[i].gpu_address);" in flat
    assert "fh1_constant_pages::NearestPages(starts,buffer_size,fault_address,4);" in flat
    assert '"{} bytes past the end of constants page {}"' in body
    assert '"inside constants page {}, {} bytes before its end{}"' in body
