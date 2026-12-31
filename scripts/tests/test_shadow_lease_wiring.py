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
    # closed frame's test eviction (2), the live graphics change's write-back or copy (4: the
    # test, the write-back or copy, its failure's discard), the discards when the change does not
    # happen (2 + 2), its test request (2), the test's CPU write after it (2) and the split's
    # change to the UI's layer before the scene is composited (2).
    assert cp.count("fh1_shadow_lease_") == 34, cp.count("fh1_shadow_lease_")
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
    # And the texture cache names the walk's template, the page test's type and the key's facts.
    names = {TEXTURES: ["fh1_shadow_lease::EvictionWalk(", "fh1_shadow_lease::State::GpuWritten",
                        "fh1_shadow_lease::TextureFacts"]}
    for path in shared:
        flat = code(path)
        extra = walk.get(path, 0)
        assert flat.count("fh1_shadow_lease::active") == flat.count(test) + extra, path
        for name in names.get(path, []):
            assert flat.count(name) == 1, (path, name)
        # Nothing but the include, the tests' own lines and those names.
        assert flat.count("fh1_shadow_lease") == (
            flat.count(test) * 2 + 1 + extra * 2 + len(names.get(path, []))), path


def test_what_makes_a_retire_and_a_stock_write_work():
    flat = code(LEASE)
    before = body(flat, "boolFh1ShadowLease::Before(")
    # A retired range is kept, before the mode decides between keep and lease.
    keep = "if(mode==sl::Mode::kLease&&!Leasable(range))mode=sl::Mode::kKeep;"
    assert keep in before
    assert before.index(keep) < before.index("plan.mode=mode;")
    assert before.index(keep) < before.index("if(mode!=sl::Mode::kLease){")
    after = body(flat, "voidFh1ShadowLease::After(")
    # Every stock write of a listed range, the readback path's bypass resolve included (it comes
    # back as plan.stock), is a StockWrote of what it wrote, before the stock return: that is what
    # ends the staleness after the CPU's copy (WrittenBack no longer does), so below the return
    # the car cascade would stay stale after every readback and its next load would be a hit.
    stock_wrote = "lease.StockWrote(plan.range,start,length);"
    assert after.count(stock_wrote) == 1
    assert after.index("if(plan.range<0){lease.OtherResolve(start,length);return;}") < after.index(stock_wrote)
    assert after.index(stock_wrote) < after.index("if(plan.stock){")
    assert "EndStale(" not in body(code(HEADER), "voidWrittenBack(intrange,boolwritten)")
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
    # The walk is the header's template (its unit test runs it): next, the stop checks, the keep,
    # the eviction, in that order of arguments.
    walk = "constuint32_tfh1_evicted=fh1_shadow_lease::EvictionWalk(texture_used_first_,[](Texture*texture){returntexture->fh1_used_next();},"
    assert loop.count(walk) == 1
    rest = loop[loop.index(walk) + len(walk):]
    stop = rest[: rest.index("[&](Texture*texture){if(!fh1_lease||!fh1_lease->Pinned(texture)){returnfalse;}")]
    # The stock checks that end the walk, as the loop had them.
    assert "if(total_host_memory_usage_mb<=limit_soft_mb&&!limit_hard_exceeded){returntrue;}" in stop
    assert "if(texture->last_usage_submission_index()>completed_submission_index){returntrue;}" in stop
    assert "return!limit_hard_exceeded&&(texture->last_usage_time()+limit_soft_lifetime)>current_time;" in stop
    keep = ("[&](Texture*texture){if(!fh1_lease||!fh1_lease->Pinned(texture)){returnfalse;}"
            "fh1_lease->EvictionKept();++fh1_kept;returntrue;},")
    assert keep in rest
    evict = rest[rest.index(keep) + len(keep):]
    assert evict.startswith("[&](Texture*texture){if(!destroyed_any){destroyed_any=true;ResetTextureBindings();}")
    assert evict.count("textures_.erase(found_texture_it);") == 1
    # Nothing else in the walk erases a texture.
    assert loop.count("textures_.erase(") == 1
    header = code(HEADER)
    template = body(header, "uint32_tEvictionWalk(T*first,Next&&next_of,Stop&&stop,Keep&&keep,Evict&&evict)")
    assert template == ("{uint32_tevicted=0;T*texture=first;while(texture!=nullptr){if(stop(texture))break;"
                        "T*constnext=next_of(texture);if(keep(texture))[[unlikely]]{texture=next;continue;}"
                        "evict(texture);++evicted;texture=next;}returnevicted;}")


def test_a_scene_drawn_in_the_ui_layer_finds_the_leased_map():
    # A frame whose scene goes to the UI's layer samples the map with the UI's texture cache, from
    # its scaled copy, which no lease writes: the lease is written back and mirrored before the
    # caches change places, only when the frame has not composited its scene (the usual change to
    # the HUD, once a frame, must stay free of it).
    cp = code(VULKAN)
    select = body(cp, "voidVulkanCommandProcessor::Fh1SelectNativeHud(")
    hook = ("if(fh1_shadow_lease_&&native_hud&&submission_open_&&!fh1_scene_composited_&&"
            "fh1_other_textures_)[[unlikely]]{fh1_shadow_lease_->SceneToUiLayer();}")
    assert select.count(hook) == 1 and cp.count("SceneToUiLayer();") == 1
    assert select.index(hook) < select.index("std::swap(texture_cache_,fh1_other_textures_);")
    # A frame's flag: cleared at its start, so an earlier frame's composite does not hide the change.
    assert "Fh1SelectNativeHud(false);" in cp and "fh1_scene_composited_=false;" in cp
    lease = code(LEASE)
    scene = body(lease, "voidFh1ShadowLease::SceneToUiLayer()")
    assert "LayerChange(int(i),Facts(cache,vt),SharedMemoryGpuWritten,&cache.shared_memory());" in scene
    mirror = body(lease, "boolFh1ShadowLease::MirrorWriteBack(")
    assert "returncommand_processor_.Fh1MirrorWrittenBack(r.extent_start,r.extent_length,info);" in mirror
    change = body(code(HEADER), "boolLayerChange(")
    # The write-back, then the marks, then the mirror (whose tripwire count needs the range not
    # stale any more).
    assert (change.index("!WriteBackHolder(range,r.holder)") < change.index("EndStale(r);")
            < change.index("MarkWrittenBack(r,&t);") < change.index("r.mirrored=all&&MirrorWriteBack(range);"))
    # The leased resolve's skip of the mirror is not for the write-back's.
    sync = body(code(VULKAN), "boolVulkanCommandProcessor::Fh1SynchronizeResolve(")
    assert "if(!written_back&&fh1_shadow_lease_&&render_target_cache_->Fh1ShadowLeaseTaken(address))" in sync


def test_a_cache_teardown_writes_back_or_copies_and_the_next_load_is_served():
    cp = code(VULKAN)
    apply = body(cp, "voidVulkanCommandProcessor::Fh1ApplyGraphicsRequest()")
    save = ("if(fh1_shadow_lease_&&fh1_shadow_lease_->HasStaleHolders())[[unlikely]]{"
            "constboolbegun=BeginSubmission(false);"
            "if(!begun||!fh1_shadow_lease_->SaveHolders()){"
            "fh1_shadow_lease_->DiscardSaved();")
    assert save in apply
    # A texture that could be neither written back nor copied: the change is refused, before
    # anything is torn down, in plain words (no second try of the same write-back).
    refused = apply[apply.index(save):]
    refused = refused[: refused.index("return;}") + 8]
    assert ('result("Couldnotapplythechangerightnow.Theprevioussettingsarekept.Tryagain.");'
            in refused)
    assert "REXGPU_ERROR(" in refused
    assert "WriteBackHolders" not in cp
    # The write-back or copy is recorded before the wait, and the wait comes before the old
    # caches go.
    assert apply.index(save) < apply.index("if(!AwaitAllQueueOperationsCompletion()){")
    assert apply.index(save) < apply.index("autoold_textures=std::move(texture_cache_);")
    assert apply.index("if(!AwaitAllQueueOperationsCompletion()){") < apply.index(
        "old_textures.reset();")
    assert apply.index("if(!AwaitAllQueueOperationsCompletion()){") < apply.index(
        "old_scene_textures.reset();")
    # The copies are discarded when the old caches stay (the wait failed, the new ones failed).
    assert apply.count("fh1_shadow_lease_->DiscardSaved();") == 3
    failed = apply[apply.index("if(!ready){"):]
    failed = failed[: failed.index('result("error:initializationfailed;previoussettingsrestored");')]
    assert "fh1_shadow_lease_->DiscardSaved();" in failed
    # The test's CPU write after the change, only once the new caches are in use.
    applied = "if(fh1_shadow_lease_)[[unlikely]]{fh1_shadow_lease_->LiveChangeApplied();}result(\"ok\");}"
    assert apply.endswith(applied)
    assert apply.index("old_textures.reset();") < apply.index(applied)
    prepare = body(code(TEXTURES), "boolTextureCache::PrepareTextureLoad(")
    # A serve only after the texture is made up to date: a load that goes ahead is never a serve.
    serve = ("if(base_outdated&&!mips_outdated){constintserved=lease->ServeCheck(&texture,gpu_written,"
             "&shared_memory());if(served>=0&&texture.MakeUpToDateAndWatch(global_critical_region_."
             "Acquire())){lease->ServeLoad(&texture,served);returnfalse;}}")
    assert serve in prepare
    assert prepare.index(serve) < prepare.index("lease->TextureLoading(")
    # The copy needs the copy source usage on the textures `lease` may hold.
    create = body(code(VULKAN_TC), "std::unique_ptr<TextureCache::Texture>VulkanTextureCache::CreateTexture(")
    assert ("->WantsCopySource(key,formats[0]))image_create_info.usage|=VK_IMAGE_USAGE_TRANSFER_SRC_BIT;"
            in create)
    lease = code(LEASE)
    assert "returnmode()==sl::Mode::kLease&&LeaseTexture(key,format);" in lease
    # The copy is single-use, and never for a retired range (the header's State).
    header = code(HEADER)
    servable = body(header, "intServableRange(uint32_tbase)const")
    assert "if(r.stale&&!r.retired&&!r.holder&&r.saved&&r.base==base)" in servable
    served = body(header, "voidServed(intrange,constvoid*texture)")
    assert "r.saved=false;" in served
    # What ends a copy: a lease, a stock write, a write-back or CPU rewrite (EndStale), a retire.
    assert "r.saved=false;" in body(header, "voidLeased(")
    assert "r.saved=false;" in body(header, "voidStockWrote(")
    assert "r.saved=false;" in body(header, "staticvoidEndStale(Range&r)")
    assert "r.saved=false;" in body(header, "voidHit(Range&r,uint64_t&kind)")
    # SaveHolders: for each stale, whole lease of a range that is not retired (HasStaleHolders),
    # the header's Teardown, whose failure says so and makes it false.
    save_holders = body(lease, "boolFh1ShadowLease::SaveHolders()")
    assert "if(!r.stale||!r.holder||r.retired||!r.whole)continue;" in save_holders
    step = "constTeardownStepstep=Teardown(int(i),Facts(cache,vt),SharedMemoryGpuWritten,&shared);"
    assert save_holders.count(step) == 1
    assert save_holders.index("for_teardown_=true;") < save_holders.index(step) < save_holders.index(
        "for_teardown_=false;")
    failed = save_holders[save_holders.index("if(step==TeardownStep::kFailed){"):]
    assert failed.index("REXGPU_ERROR(") < failed.index("all=false;")
    assert save_holders.count("all=false;") == 1
    # No GPU work in SaveHolders itself: the write-back and the copy are the Teardown's steps.
    assert "CmdVkCopyImage(" not in save_holders and "WriteBackHolder(" not in save_holders
    assert ("returnall?shared.IsRangeAllGpuWritten(start,length):shared.IsRangeGpuWritten(start,length);"
            in body(lease, "staticboolSharedMemoryGpuWritten("))
    # The order: nothing unless the write-back is allowed and some page still holds the GPU's
    # bytes; the write-back first; the copy only when it failed; kFailed only when both did.
    teardown = body(header, "TeardownStepTeardown(intrange,constTextureFacts&t,GpuWrittengpu_written,void*context)")
    assert teardown == (
        "{constRange&r=ranges_[size_t(range)];if(!WriteBackAllowed(range))returnTeardownStep::kNone;"
        "if(gpu_written&&!gpu_written(context,r.extent_start,r.extent_length,false))"
        "returnTeardownStep::kNone;if(WriteBackHolder(range,r.holder)){WrittenBackForTeardown(range,t);"
        "returnTeardownStep::kWrittenBack;}if(CopyHolder(range)){SavedCopy(range,t);"
        "returnTeardownStep::kCopied;}returnTeardownStep::kFailed;}")
    # The copy is CopyHolder's (a copy that fails says so and is false), the write-back's test
    # failure is WriteBackHolder's.
    copy = body(lease, "boolFh1ShadowLease::CopyHolder(intrange)")
    assert copy.count("commands.CmdVkCopyImage(") == 1 and copy.count("returnfalse;") == 3
    assert copy.index("if(save_fail_){") < copy.index("CreateDedicatedAllocationImage(")
    assert "SavedCopy(" not in copy  # Teardown records it
    holder = body(lease, "boolFh1ShadowLease::WriteBackHolder(")
    assert holder.index("if(for_teardown_&&write_back_fail_){") < holder.index("WriteBackPipeline()")
    # The CPU's write-back resolve ends the staleness only through its StockWrote (its own extent).
    assert "EndStale(" not in body(header, "voidWrittenBack(intrange,boolwritten)")
    assert "returnr.stale&&r.whole&&r.holder&&!r.retired;" in body(header, "boolWriteBackAllowed(intrange)const")
    written = body(header, "voidWrittenBackForTeardown(intrange,constTextureFacts&t)")
    assert "EndStale(r);MarkWrittenBack(r,&t);r.holder=nullptr;" in written
    # The teardown's gate skips retired ranges and leases that did not write all of the texture
    # (neither can be written back, their copy is never served); the eviction keep does not
    # (between a retire and the next resolve the holder has the only right texels).
    assert "if(r.stale&&r.holder&&!r.retired&&r.whole)returntrue;" in body(header, "boolHasStaleHolders()const")
    assert "if(r.stale&&r.holder==texture)returntrue;" in body(header, "boolPinned(constvoid*texture)const")


def test_one_holder_per_range():
    before = body(code(LEASE), "boolFh1ShadowLease::Before(")
    refuse = ":leasable.size()>1?sl::Refusal::kManyTextures"
    assert refuse in before
    # Refused before any texture is made up to date or written.
    assert before.index(refuse) < before.index("texture_cache.Fh1MakeUpToDate(*texture)")
    assert before.index(refuse) < before.index("lease.WriteTextures(rtc,texture_cache,leasable)")


def test_the_write_back_after_a_cpu_write():
    header = code(HEADER)
    loading = body(header, "voidTextureLoading(")
    # Only for the holder, from a whole lease, when the CPU wrote part (not all, not none) of it.
    # Never for a retired range: its pages may hold another writer's bytes.
    wb = ("if(holder&&r.whole&&!r.retired&&!gpu_written(context,r.extent_start,r.extent_length,true)&&"
          "WriteBackHolder(int(i),texture)){EndStale(r);MarkWrittenBack(r,facts);++holder_write_backs_;continue;}")
    assert wb in loading
    assert loading.index("if(!gpu_written(context,r.extent_start,r.extent_length,false)){") < loading.index(wb)
    assert loading.index(wb) < loading.index("Hit(r,holder?stale_reloads_:trip_loads_);")
    text = read(LEASE)
    shader = raw(text, "kWriteBackShader")
    # texture_util::GetTiledOffset2D for 4-byte texels, as the copy places a word.
    assert "uintmacro=((x>>5u)+(y>>5u)*(pitch>>5u))<<9u;" in shader
    assert "uintmicro=((x&7u)+((y&0xEu)<<2u))<<2u;" in shader
    assert "uintoffset=macro+((micro&~0xFu)<<1u)+(micro&0xFu)+((y&1u)<<4u);" in shader
    assert ("return((offset&~0x1FFu)<<3u)+((y&16u)<<7u)+((offset&0x1C0u)<<2u)+"
            "(((((y&8u)>>2u)+(x>>3u))&3u)<<6u)+(offset&0x3Fu);") in shader
    # The load's float(d + (d >> 23)) * 2^-24 inverted exactly, into bits 8...31, swapped.
    assert "uintv=uint(texelFetch(xe_texture,ivec3(ivec2(p),0),0).x*16777216.0);" in shader
    assert "uintd=v<0x800000u?v:v-1u;" in shader
    assert "words[pc.range.x+(offset>>2u)]=Swap(d<<8u,pc.texture.w);" in shader
    # Only the bytes of the pages still holding what the GPU wrote.
    assert "if(offset<pc.range.y||offset>=pc.range.z){return;}" in shader
    lease = code(LEASE)
    holder = body(lease, "boolFh1ShadowLease::WriteBackHolder(")
    assert "if(!r.stale||r.retired||base!=r.extent_start||" in holder
    # The host page walk from the page holding the base, each step inside one host page.
    assert "sl::PageSteps(base,r.extent_length,page,[&](uint32_tstart,uint32_tlength){" in holder
    assert "if(!shared_memory.IsRangeAllGpuWritten(start,length))return;" in holder
    steps = body(header, "uint32_tPageSteps(uint32_tstart,uint32_tlength,uint32_tpage,F&&f)")
    assert "for(uint64_tp=uint64_t(start)&~uint64_t(page-1);p<end;p+=page){" in steps
    # The texture's key reaches the state at every load (a load by another key over written-back
    # memory is a hit).
    prepare = body(code(TEXTURES), "boolTextureCache::PrepareTextureLoad(")
    assert "gpu_written,&shared_memory(),&facts);" in prepare
    # A hit always gets its TRIPWIRE line; the reloads that are no hit have their own budget.
    frame_end = body(lease, "voidFh1ShadowLease::FrameEnd()")
    assert "if(hits||(reloads&&reload_lines_<10)){" in frame_end
    assert "shared_memory.Use(VulkanSharedMemory::Usage::kComputeWrite,{base,r.extent_length});" in holder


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
    skip = "if(!written_back&&fh1_shadow_lease_&&render_target_cache_->Fh1ShadowLeaseTaken(address))[[unlikely]]{returntrue;}"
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
