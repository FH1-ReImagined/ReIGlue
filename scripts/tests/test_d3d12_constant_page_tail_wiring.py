"""Source checks for the Direct3D 12 constants page tail test switch (patch 1530, FH1 #1093).

The Direct3D 12 command processor only builds on Windows, so these checks read the sources:
d3d12_constant_page_tail_bytes and d3d12_constant_page_tail_inside are defined once (0 and false,
debug-only restart settings) and read once in SetupContext, where they shape the constants upload
pool through ConstantPoolShape and one log line says their values and the form; every
root constant buffer view the command processor sets has its address from that pool; nothing sets
a root shader resource or unordered access view; no other upload pool gets a tail; the pool's
pages are made page_buffer_size() bytes through the tested PageBufferBytes; the device-lost
address log compares canonical addresses; and the readback buffers made right after a constants
page's buffer are counted only with the address log, once per buffer made
(include/rex/ui/d3d12/fh1_constant_pages.h, tested in tests/d3d12_readback_lifetime_test.cpp).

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
PAGES = INCLUDE / "rex/ui/d3d12/fh1_constant_pages.h"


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


def test_switches_defined_once_off_by_default():
    for name, kind, default in (
        ("d3d12_constant_page_tail_bytes", "UINT32", "0"),
        ("d3d12_constant_page_tail_inside", "BOOL", "false"),
    ):
        definitions = [
            path
            for path, text in all_sources()
            if re.search(r"REXCVAR_DEFINE_\w+\(\s*" + name + r"\b", text)
        ]
        assert definitions == [D3D12], name
        definition = re.search(
            r"REXCVAR_DEFINE_" + kind + r"\(\s*" + name + r",\s*" + default
            + r",\s*\"GPU/D3D12\",(.*?\.debug_only\(\);)",
            read(D3D12),
            re.S,
        )
        assert definition, name + ": off by default, in GPU/D3D12, debug only"
        assert "REXCVAR_DEFINE" not in definition.group(1)
        assert "kRequiresRestart" in definition.group(1)
        reads = [
            (path, len(re.findall(r"REXCVAR_GET\(" + name + r"\)", text)))
            for path, text in all_sources()
        ]
        assert [(path, count) for path, count in reads if count] == [(D3D12, 1)], name


def test_read_in_setup_and_given_to_the_constants_pool_with_one_log_line():
    setup = function_body(read(D3D12), "D3D12CommandProcessor", "SetupContext")
    assert "REXCVAR_GET(d3d12_constant_page_tail_bytes)" in setup
    assert "REXCVAR_GET(d3d12_constant_page_tail_inside)" in setup
    flat = squash(setup)
    assert (
        "constuint32_tconstant_page_tail_bytes="
        "fh1_constant_pages::ClampTailBytes(constant_page_tail_requested);"
    ) in flat
    # The page size of before goes through ConstantPoolShape, which gives it back with no tail.
    assert (
        "fh1_constant_pages::ConstantPoolShape(std::max(ui::d3d12::D3D12UploadBufferPool::"
        "kDefaultPageSize,sizeof(float)*4*D3D12_REQ_CONSTANT_BUFFER_ELEMENT_COUNT),"
        "constant_page_tail_bytes,constant_page_tail_inside,"
        "D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT);"
    ) in flat
    made_text = (
        'provider,size_t(constant_pool_shape.page_size),"constantsupload",'
        "size_t(constant_pool_shape.tail_bytes));"
    )
    assert made_text in flat
    # The line is unconditional: after the pool is made and before the next block.
    made = flat.index(made_text)
    line = flat.index('REXGPU_INFO("Constantspagetail:', made)
    assert flat.index("if(bindless_resources_used_){", made) > line
    assert "d3d12_constant_page_tail_inside={}, a test " in setup
    pages = squash(read(PAGES))
    assert "if(!tail_bytes){return{page_size,0};}" in pages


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
    with_tail = [
        args for _, args in pools if args.endswith(",size_t(constant_pool_shape.tail_bytes)")
    ]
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
    # The header's function, which the unit test covers.
    assert (
        "returnsize_t(fh1_constant_pages::PageBufferBytes(page_size_,tail_bytes_,"
        "D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT));"
    ) == size[1:-1]
    assert "#include <rex/ui/d3d12/fh1_constant_pages.h>" in pool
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


def test_readback_neighbours_counted_with_the_address_log_only():
    source = read(D3D12)
    note = squash(function_body(source, "D3D12CommandProcessor", "NoteReadbackBufferObtained"))
    assert note.startswith(
        "{if(readback_release_mode_==ReadbackReleaseMode::kNormal&&!readback_address_log_){return;}"
    )
    guard = note.index("if(readback_address_log_){")
    counted = note.index("++readback_buffers_after_constants_page_;")
    assert guard < note.index("if(!reused&&constant_buffer_pool_){++readback_buffers_made_;") < counted
    assert (
        "StartsAtAPageEnd(starts,constant_buffer_pool_->page_buffer_size(),"
        "fh1_constant_pages::CanonicalGpuAddress(buffer->GetGPUVirtualAddress()))"
    ) in note
    flat = squash(source)
    # Counted nowhere else; the minute line only with the switch, at a frame's close.
    assert flat.count("++readback_buffers_after_constants_page_") == 1
    assert flat.count("++readback_buffers_made_") == 1
    assert flat.count("LogReadbackNeighboursMinute();") == 1
    assert "Fh1D3D12EndFrameCost();if(readback_address_log_){LogReadbackNeighboursMinute();}" in flat
    minute = function_body(source, "D3D12CommandProcessor", "LogReadbackNeighboursMinute")
    assert "std::chrono::minutes(1)" in minute
    assert '"live readback buffers sit right at the end of one now",' in minute
    # The line says when by the frame and the seconds, not a count of its own lines.
    assert '"Readback address log at frame {} ({} s after the first frame): ' in minute
    assert "frame_current_," in minute
    lost = function_body(source, "D3D12CommandProcessor", "LogReadbackAddressesNear")
    assert "readback_buffers_after_constants_page_" in lost
    # The live check: once a minute and at a loss, never elsewhere.
    assert flat.count("=CountLiveReadbackNeighbours();") == 2
    assert "constLiveReadbackNeighbourslive=CountLiveReadbackNeighbours();" in squash(minute)
    assert "constLiveReadbackNeighbourslive_neighbours=CountLiveReadbackNeighbours();" in squash(lost)
    live = squash(function_body(source, "D3D12CommandProcessor", "CountLiveReadbackNeighbours"))
    # Every live readback buffer: the shared one, every slot of both maps, kept and late ones.
    for part in (
        "add(readback_buffer_);",
        "for(constauto*buffer_map:{&readback_buffers_,&memexport_readback_buffers_})",
        "for(ID3D12Resource*buffer:readback_pair.second.buffers){add(buffer);}",
        "for(constKeptReadbackBuffer&kept:readback_buffers_kept_){add(kept.buffer);}",
        "for(constLateReadbackBuffer&late:readback_buffers_late_){add(late.buffer);}",
        "CountStartingAtAPageEnd(starts,constant_buffer_pool_->page_buffer_size(),addresses);",
    ):
        assert part in live, part


def test_a_fault_in_the_tail_says_how_far_past_the_part_handed_out():
    body = function_body(read(D3D12), "D3D12CommandProcessor", "LogReadbackAddressesNear")
    assert "bytes past the part handed out)" in body
    assert "offset-page_size" in squash(body)
