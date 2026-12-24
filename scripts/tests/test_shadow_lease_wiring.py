"""Source checks for the shadow lease, vulkan_shadow_lease (patch 1580, FH1 #1233).

The switch is off by default, and off it must cost nothing measurable: the lease object is made
in one place (the Vulkan command processor's setup, from the setting) and is the only thing that
sets fh1_shadow_lease::active; it is cleared at shutdown, before the caches. Off, the places that
run in the game each test that null pointer once: a resolve (before the copy, and around the
copy's invalidation), a texture load (before it is queued, and after it), a texture's
destruction and creation, a draw's memory export (only when the draw exports), a vertex fetch slot
that is not in sync, an index buffer fetched from guest memory, the scene/UI split's mirror, the
copy's readback path and the swap. No log line. Direct3D 12 never sets the pointer: nothing under
src/graphics/d3d12 mentions the lease, and the code it shares (the texture cache and the
primitive processor) only tests the null pointer.

Run with: python -m pytest scripts/tests/test_shadow_lease_wiring.py
"""

from pathlib import Path
import re

REPO_ROOT = Path(__file__).resolve().parents[2]
SRC = REPO_ROOT / "src"
HEADER = SRC / "graphics/fh1_shadow_lease.h"
LEASE = SRC / "graphics/vulkan/fh1_shadow_lease.cpp"
VULKAN = SRC / "graphics/vulkan/command_processor.cpp"
VULKAN_RT = SRC / "graphics/vulkan/render_target_cache.cpp"
VULKAN_TC = SRC / "graphics/vulkan/texture_cache.cpp"
TEXTURES = SRC / "graphics/pipeline/texture/cache.cpp"
TESTS_CMAKE = REPO_ROOT / "tests/CMakeLists.txt"


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def code(path: Path) -> str:
    """The file without comments and whitespace."""
    text = re.sub(r"/\*.*?\*/", "", read(path), flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return re.sub(r"\s+", "", text)


def body(flat: str, signature: str) -> str:
    start = flat.index(signature)
    index = flat.index("{", start)
    depth = 0
    for end in range(index, len(flat)):
        depth += {"{": 1, "}": -1}.get(flat[end], 0)
        if depth == 0:
            return flat[index : end + 1]
    raise AssertionError(signature)


def sources():
    for path in SRC.rglob("*"):
        if path.suffix in (".cpp", ".h", ".hpp", ".inl", ".mm"):
            yield path


def test_the_settings_are_read_once_where_the_lease_is_made():
    for name in ("vulkan_shadow_lease", "vulkan_shadow_lease_ranges"):
        readers = [p for p in sources() if f"REXCVAR_GET({name})" in read(p)]
        assert readers == [LEASE], name
    flat = code(LEASE)
    create = body(flat, "Fh1ShadowLease*Fh1ShadowLease::Create(")
    assert "REXCVAR_GET(vulkan_shadow_lease)" in create
    # Off (the default) makes nothing.
    assert 'REXCVAR_DEFINE_STRING(vulkan_shadow_lease,"off"' in flat
    assert "if(mode==sl::Mode::kOff)returnnullptr;" in create
    assert 'REXCVAR_DEFINE_STRING(vulkan_shadow_lease_ranges,"1D295000"' in flat
    assert 'REXCVAR_DEFINE_STRING(vulkan_shadow_lease_write,"storage"' in flat


def test_active_is_set_and_cleared_only_by_the_lease():
    setters = []
    for path in sources():
        if re.search(r"(fh1_shadow_lease|sl)::active\s*=", read(path)):
            setters.append(path)
    assert setters == [LEASE]
    flat = code(LEASE)
    assert flat.count("sl::active=lease;") == 1
    assert flat.count("sl::active=nullptr;") == 1
    assert "sl::active=nullptr;" in body(flat, "Fh1ShadowLease::~Fh1ShadowLease()")


def test_the_command_processor_makes_it_once_and_deletes_it_before_the_caches():
    flat = code(VULKAN)
    assert flat.count("fh1_shadow_lease_=Fh1ShadowLease::Create(*this);") == 1
    shutdown = body(flat, "voidVulkanCommandProcessor::ShutdownContext()")
    assert "deletefh1_shadow_lease_;" in shutdown
    assert shutdown.index("deletefh1_shadow_lease_;") < shutdown.index("Fh1WorldAoShutdown();")


def test_off_each_place_tests_the_pointer_once():
    rt = code(VULKAN_RT)
    resolve = body(rt, "boolVulkanRenderTargetCache::Resolve(")
    assert resolve.count("constboolfh1_lease=fh1_shadow_lease::active!=nullptr;") == 1
    # Before the copy (a lease returns before any dump or copy), around its invalidation.
    before = resolve.index("if(fh1_lease)[[unlikely]]{if(Fh1ShadowLeaseBefore(")
    assert before < resolve.index("TryResolveCopyDirectly(")
    assert before < resolve.index("DumpRenderTargets(")
    assert resolve.count("if(fh1_lease)[[unlikely]]{Fh1ShadowLeaseCaptureBegin(texture_cache);}") == 1
    assert resolve.count("if(fh1_lease)[[unlikely]]{Fh1ShadowLeaseAfter(texture_cache,copy_info);}") == 1
    mark = resolve.index("texture_cache.MarkRangeAsResolved(copy_info.copy_dest_extent_start,")
    assert resolve.index("Fh1ShadowLeaseCaptureBegin(") < mark < resolve.index("Fh1ShadowLeaseAfter(")
    tex = code(TEXTURES)
    hook = "if(fh1_shadow_lease::State*constlease=fh1_shadow_lease::active)[[unlikely]]{"
    assert hook in body(tex, "boolTextureCache::PrepareTextureLoad(")
    assert hook in body(tex, "boolTextureCache::CommitPreparedTextureLoad(")
    assert hook in body(tex, "TextureCache::Texture::~Texture()")
    assert tex.count(hook) == 3
    # And the eviction walk's own test of the pointer (once per pass, not per draw).
    assert tex.count("fh1_shadow_lease::State*constfh1_lease=fh1_shadow_lease::active;") == 1
    # A texture's creation: only with the switch on can it get the storage usage.
    vtc = code(VULKAN_TC)
    create = body(vtc, "std::unique_ptr<TextureCache::Texture>VulkanTextureCache::CreateTexture(")
    assert create.count("if(fh1_shadow_lease::active)[[unlikely]]{") == 1
    assert vtc.count("fh1_shadow_lease::active") == 3
    cp = code(VULKAN)
    # Every use of the pointer in the command processor, so that a new one (per draw) fails here:
    # made (1), the device-lost report (2), deleted and nulled (2), the swap (2), a vertex buffer
    # that is not in sync (2), a draw's memory export (3), IssueCopy's readback mode (2), the UI
    # mirror (3: the leased resolve's skip, the count), the readback path's write-back (1), the
    # closed frame's test eviction (2), the live graphics change's copy (3) and its test request (2).
    assert cp.count("fh1_shadow_lease_") == 25, cp.count("fh1_shadow_lease_")
    assert cp.count("if(fh1_shadow_lease_)[[unlikely]]{fh1_shadow_lease_->FrameEnd();}") == 1
    assert ("if(fh1_shadow_lease_)[[unlikely]]{fh1_shadow_lease_->SharedRead(vfetch_constant.address"
            "<<2,vfetch_constant.size<<2);}") in cp
    sync = body(cp, "boolVulkanCommandProcessor::Fh1SynchronizeResolve(")
    # The mirror is counted only where it really runs (after the early returns).
    assert sync.index("returnfalse;") < sync.index("fh1_shadow_lease_->Mirrored(address,length);")
    pp = code(SRC / "graphics/primitive_processor.cpp")
    assert pp.count("fh1_shadow_lease::active") == 1
    assert "lease->SharedRead(guest_index_base,guest_index_buffer_needed_bytes);" in pp
    assert "fh1_shadow_lease_->set_readback_fast(" in body(cp, "boolVulkanCommandProcessor::IssueCopy()")
    readback = body(cp, "boolVulkanCommandProcessor::IssueCopy_ReadbackResolvePath()")
    assert "render_target_cache_->Fh1ShadowLeaseWriteBack(" in readback
    # The write-back comes after "some"'s early return (a key already copied is not copied).
    assert readback.index("readback.resolve_cpu_copy_valid){returntrue;}") < readback.index(
        "Fh1ShadowLeaseWriteBack(")
    # The memory export count only for a draw that exports.
    assert ("if(fh1_shadow_lease_&&(!memexport_ranges_.empty()||memexport_writes_possible))"
            "[[unlikely]]{") in cp


def test_direct3d_12_only_meets_the_null_test():
    for path in (SRC / "graphics/d3d12").rglob("*"):
        if path.suffix in (".cpp", ".h"):
            assert "fh1_shadow_lease" not in read(path), path
    # Outside the Vulkan backend, only the shared texture cache and primitive processor use it,
    # and every use there is the null test of `active` (or the header's include).
    shared = {TEXTURES, SRC / "graphics/primitive_processor.cpp"}
    users = {p for p in sources() if "fh1_shadow_lease" in read(p)}
    assert {p for p in users if "/vulkan/" not in str(p)} == shared | {HEADER}
    test = "if(fh1_shadow_lease::State*constlease=fh1_shadow_lease::active)[[unlikely]]{"
    # The texture cache's eviction walk reads it once a pass (its keep test is a null test too).
    walk = {TEXTURES: 1}
    for path in shared:
        flat = code(path)
        extra = walk.get(path, 0)
        assert flat.count("fh1_shadow_lease::active") == flat.count(test) + extra, path
        # Nothing but the include and the tests' own lines name it.
        assert flat.count("fh1_shadow_lease") == flat.count(test) * 2 + 1 + extra * 2, path


def test_what_makes_a_retire_and_a_stock_write_work():
    flat = code(LEASE)
    before = body(flat, "boolFh1ShadowLease::Before(")
    # A retired range is kept, before the mode decides between keep and lease.
    keep = "if(mode==sl::Mode::kLease&&!Leasable(range))mode=sl::Mode::kKeep;"
    assert keep in before
    assert before.index(keep) < before.index("plan.mode=mode;")
    assert before.index(keep) < before.index("if(mode!=sl::Mode::kLease){")
    after = body(flat, "voidFh1ShadowLease::After(")
    # A stock write of the range drops the lease waiting for its load (verify).
    stock = after[after.index("if(plan.stock){"):]
    stock = stock[: stock.index("return;}") + 8]
    assert "lease.pending_[size_t(plan.range)].valid=false;" in stock
    # So does a lease write that failed.
    failed = after[after.index("lease.Refuse(plan.range,sl::Refusal::kGpu);"):]
    assert failed.index("lease.pending_[size_t(plan.range)].valid=false;") < failed.index("return;")


def test_a_leased_texture_is_not_evicted():
    tex = code(TEXTURES)
    loop = body(tex, "voidTextureCache::CompletedSubmissionUpdated(")
    walk = "Texture*texture=texture_used_first_;while(texture!=nullptr){"
    keep = ("Texture*constnext=texture->fh1_used_next();if(fh1_lease&&fh1_lease->Pinned(texture))"
            "[[unlikely]]{fh1_lease->EvictionKept();++fh1_kept;texture=next;continue;}")
    assert walk in loop and keep in loop
    # After the checks that end the walk, before the texture is destroyed.
    assert loop.index(walk) < loop.rindex("if(texture->last_usage_submission_index()>"
                                          "completed_submission_index){break;}") < loop.index(keep)
    assert loop.index(keep) < loop.index("textures_.erase(found_texture_it);")
    assert loop.index("textures_.erase(found_texture_it);") < loop.rindex("texture=next;}")
    # Nothing else in the walk erases a texture.
    assert loop.count("textures_.erase(") == 1


def test_a_cache_teardown_copies_and_the_next_load_is_served():
    cp = code(VULKAN)
    apply = body(cp, "voidVulkanCommandProcessor::Fh1ApplyGraphicsRequest()")
    save = ("if(fh1_shadow_lease_&&fh1_shadow_lease_->HasStaleHolders()&&BeginSubmission(false))"
            "[[unlikely]]{fh1_shadow_lease_->SaveHolders();}")
    assert save in apply
    # The copy is recorded before the wait, and the wait comes before the old caches go.
    assert apply.index(save) < apply.index("if(!AwaitAllQueueOperationsCompletion()){")
    assert apply.index("if(!AwaitAllQueueOperationsCompletion()){") < apply.index(
        "old_textures.reset();")
    assert apply.index("if(!AwaitAllQueueOperationsCompletion()){") < apply.index(
        "old_scene_textures.reset();")
    prepare = body(code(TEXTURES), "boolTextureCache::PrepareTextureLoad(")
    serve = ("if(base_outdated&&!mips_outdated&&lease->ServeLoad(&texture)&&"
             "texture.MakeUpToDateAndWatch(global_critical_region_.Acquire())){returnfalse;}")
    assert serve in prepare
    assert prepare.index(serve) < prepare.index("lease->TextureLoading(")
    # The copy needs the copy source usage on the textures `lease` may hold.
    create = body(code(VULKAN_TC), "std::unique_ptr<TextureCache::Texture>VulkanTextureCache::CreateTexture(")
    assert ("->WantsCopySource(key,formats[0]))image_create_info.usage|=VK_IMAGE_USAGE_TRANSFER_SRC_BIT;"
            in create)
    lease = code(LEASE)
    assert "returnmode()==sl::Mode::kLease&&LeaseTexture(key,format);" in lease
    # A saved copy is older than the range's next resolve.
    after = body(lease, "voidFh1ShadowLease::After(")
    assert after.index("saved_[size_t(plan.range)].valid=false;") < after.index(
        "lease.StockWrote(plan.range,start,length);")


def test_the_vertex_hook_is_not_per_draw():
    cp = code(VULKAN)
    hook = ("if(fh1_shadow_lease_)[[unlikely]]{fh1_shadow_lease_->SharedRead(vfetch_constant.address"
            "<<2,vfetch_constant.size<<2);}")
    in_sync = ("if(state.address==vfetch_constant.address&&state.size==vfetch_constant.size){"
               "vertex_buffers_in_sync_[vfetch_index>>6]|=vfetch_bit;continue;}")
    assert cp.count(hook) == 1 and cp.count(in_sync) == 1
    # After the in-sync skip and right before the request, inside the same fetch loop.
    assert cp.index(in_sync) < cp.index(hook) < cp.index(
        "if(!shared_memory_->RequestRange(vfetch_constant.address<<2,vfetch_constant.size<<2)){")
    assert cp.index(hook) - cp.index(in_sync) < 200


def test_a_leased_resolve_is_not_mirrored():
    sync = body(code(VULKAN), "boolVulkanCommandProcessor::Fh1SynchronizeResolve(")
    skip = "if(fh1_shadow_lease_&&render_target_cache_->Fh1ShadowLeaseTaken(address))[[unlikely]]{returntrue;}"
    assert skip in sync
    # The count of other mirrors where the mirror really runs: after the last early return.
    mirrored = sync.index("fh1_shadow_lease_->Mirrored(address,length);")
    assert sync.rindex("returnfalse;", 0, mirrored) < mirrored
    assert "returnfalse;" not in sync[mirrored:]
    # A write-back is mirrored as a stock resolve.
    readback = body(code(VULKAN), "boolVulkanCommandProcessor::IssueCopy_ReadbackResolvePath()")
    wb = readback.index("render_target_cache_->Fh1ShadowLeaseWriteBack(")
    assert readback.index("!Fh1SynchronizeResolve(written_address,written_length)", wb) > wb


def raw(text, name):
    return re.sub(r"\s+", "", re.search(name + r'\[\]\s*=\s*R"glsl\((.*?)\)glsl"', text, re.S).group(1))


def test_both_writes_share_the_round_trip_arithmetic():
    text = read(LEASE)
    body = raw(text, "kLeaseBody")
    # The dump (an unsigned conversion of RoundEven(depth * 16777215) into bits 8...31), then the
    # depth unorm load (>> 8, d + (d >> 23), to float, times 2^-24), once, for both writes.
    assert "floatdepth=texelFetch(xe_depth,pc.rect.xy+ivec2(p),0).x;" in body
    assert "uintpacked=bitfieldInsert(0u,uint(roundEven(depth*16777215.0))+pc.misc.x,8,24);" in body
    assert "uintd=packed>>8u;" in body
    assert "floattexel=float(d+(d>>23u))*uintBitsToFloat(0x33800000u);" in body
    assert body.endswith("LeaseStore(p,texel);}")
    # The two writes store that texel and nothing else.
    assert "texels[p.y*uint(pc.rect.z)+p.x]=floatBitsToUint(texel);" in raw(text, "kLeaseToBuffer")
    assert "imageStore(xe_texture,ivec2(pc.misc.yz+p),vec4(texel,0.0,0.0,0.0));" in raw(text, "kLeaseToImage")
    flat = code(LEASE)
    assert 'std::string(kLeaseHead)+kLeaseToBuffer+kLeaseBody' in flat
    assert 'std::string(kLeaseHead)+kLeaseToImage+kLeaseBody' in flat
    # verify compares the write the setting picks.
    assert "lease->verify_storage_=write!=\"copy\"&&mode==sl::Mode::kVerify;" in flat
    assert "(verify_storage_?kCompareFromImage:kCompareFromBuffer)" in flat
    # The counts are made visible to the host after the compare.
    assert "VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_SHADER_WRITE_BIT,VK_ACCESS_HOST_READ_BIT" in flat


def test_the_unit_test_is_registered():
    flat = code(TESTS_CMAKE)
    assert "add_executable(fh1_shadow_lease_testfh1_shadow_lease_test.cpp)" in flat
    assert "add_test(NAMEfh1.shadow_leaseCOMMANDfh1_shadow_lease_test)" in flat
