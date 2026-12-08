// FH1 host packets (patch 0610; ops 0x40-0x41: 0691): a type-3 NOP whose first payload word is kMagic ("FH1N"),
// written into the guest's command buffer by a game hook. The command processor hands it to
// CommandProcessor::Fh1HostPacket in stream order (on the recorder when the command processor is
// split), so what it carries is seen with the register file exactly as the guest's packets
// before it left it. Any other NOP is skipped as before.
//
// The FH1 native renderer's milestone M2 ("shadow mode", FH1 docs/native-renderer.md) uses them
// to send the command processor the draw records its host device layer builds from the D3D
// device's shadow state at the D3D flush points, for one group of passes at a time; the command
// processor compares every record with its own register file (fh1_native_shadow.cpp). M3
// ("hybrid", patch 0630) draws some of them natively: a record flagged kRecordNative stands for a
// D3D call the game did not make, and the Vulkan backend draws it from the record
// (fh1_native_shadow_compare.cpp). Header-only, shared with the game.
#pragma once

#include <cstdint>

namespace rex::graphics::fh1_host {

constexpr uint32_t kMagic = 0x4648314Eu;  // "FH1N"
// The payload words one host packet may carry (the magic included).
constexpr uint32_t kMaxWords = 4096;

enum Op : uint32_t {
  // [2] island id, [3] the island's kind (kIslandShadowMask), [4] flags (kIslandCompareContents,
  // kIslandNative), [5] (0630, optional) the guest (virtual) address of the game's status word,
  // where the backend writes kStatus* bits: what it can draw natively with the current settings.
  kOpIslandBegin = 0x10,
  // A draw record (below).
  kOpRecord = 0x11,
  // [2] island id, [3] records written, [4] records not written (no room in the command
  // buffer), [5 + kind] flush-point calls of each Kind made in the island.
  kOpIslandEnd = 0x12,
  // ALU constants for the next record: [2] island id, [3] flags (kConstantsSeed: a seed starts
  // here, all 128 chunks follow in this and the next packets), [4] chunk count (at most
  // kChunksPerPacket), then per chunk its index (0-63 vertex, 64-127 pixel) and 16 words.
  kOpConstants = 0x13,
  // Host packets kept in guest memory, for the ones too large for the room the D3D device
  // guarantees in its command buffer (a few dozen words past its soft limit): [2] the guest
  // (virtual) address of a message, [3] its words, [4] its sequence number. The message: its
  // sequence number, its words (both included), then packets, each its word count and its
  // payload words (the magic first), in guest byte order.
  kOpRef = 0x14,
  // ALU constants a draw's shaders load from memory (their literal constants: D3D's
  // LOAD_ALU_CONSTANT of the shader object at the draw, which the device shadow does not hold),
  // for the next record: [2] island id, [3] the first word (from register 0x4000), [4] words,
  // then the words.
  kOpLiterals = 0x15,
  // 0650: the native renderer's model lists (FH1 M4, "third step"; fh1_native_list.cpp). Unlike
  // the ops above they are handled on the decoder, when the command processor reads them, so a
  // list is registered before the indirect buffer that runs it is decoded.
  // A template (FH1 src/platform/native_list.h): [2] its id, [3] the guest (virtual) address
  // of its words (guest byte order), [4] its words, [5] a sequence number, [6] the first word
  // of the 128-bit hash of its words (host order), [7] the guest (virtual) address of the
  // game's 64-byte-aligned acknowledgement word: the command processor release-stores the
  // big-endian sequence after reading the template, and the game acquires it before reuse.
  // A replayed sequence or an already registered id does not cause another payload read.
  kOpListDefine = 0x20,
  // A list at a physical address: [2] the address, [3] its dwords, [4] its template's id, or
  // kListRefused when the game's converter refused it, [5] the refusal's code then, [6] the
  // guest (virtual) address of its state word (big endian: the generation, which the game
  // makes odd while a fixup writes the list and even again after it), [7] the command buffer
  // (guest virtual: its header), [8] its patch table (guest virtual), [9] the patch table's
  // words, [10] the pass group (pass * 3 + layer, kListGroupNone if not known), [11] flags
  // (kListRetiled).
  kOpListBind = 0x21,
  // The list at a physical address is unloaded: [2] the address, [3] its dwords.
  kOpListDrop = 0x22,
  // 0670: the pass ledger's marks (fh1_pass_ledger.h; FH1 docs/rendering.md "Pass ledger").
  // Handled on the decoder when it reads them and again on the recorder in stream order, so each
  // thread's time and draws go to the pass and draw class the game was in when it wrote the
  // commands. The game sends them at its D3D flush points only while the ledger is on.
  // The draw class changes: [2] the mark's sequence number, [3] the new class (kPassClass*,
  // with the layer << 4 for the model lists), [4] the class that ends, then the game's numbers
  // for that class's flush calls since the previous mark (render thread): [5] ns in the D3D
  // flush points, [6] their calls, [7] the draws submitted, [8] the command lists run.
  // 0680: with the game's FORZA_TEST_SKIP_PASS (the deletion switch) a tenth word, [9] the pass
  // id so far (the label the game expects the segment to end with), and a class mark whenever it
  // changes.
  kOpPassClass = 0x30,
  // A segment of the frame ends (after a resolve, and before the swap): [2] sequence, [3] its
  // label (PassLabel), [4] the render thread's CPU time since the previous segment end (ns, 0
  // if unknown), [5] the class that ends, [6..9] as kOpPassClass's [5..8], [10] the flush calls
  // made on another D3D device in the segment (not counted as submitted).
  kOpPassEnd = 0x31,
  // 0691: the scene marks of the FH1 native renderer's R1 (the world scene on one host image with
  // N samples; rex/graphics/fh1_scene_pass.h has the contract). Handled on the decoder when it
  // reads them (the pipeline lookahead walks them too) and on the recorder in stream order. The
  // game sends one pair for every world scene, whether or not it lowered the scene for R1. Sent
  // as their own NOP packets only: inside a kOpRef message they are not routed (they would be
  // logged as an unknown op).
  // The scene begins (before D3D's surface set and its clear): [2] serial, [3] kind
  // (kScenePassKindScene), [4] flags (kScenePassSurface: the game drew this scene one-pass for the
  // image; kScenePassProbe otherwise), [5] the scenario the settings layer asked for, [6] the
  // scenario drawn, [7] the samples wanted (2 or 4; 0 with kScenePassProbe), [8] width, [9]
  // height, [10] the guest (virtual) address of the feedback word (0: none).
  kOpScenePassBegin = 0x40,
  // The scene ends (after its resolves): [2] serial.
  kOpScenePassEnd = 0x41,
};
constexpr uint32_t kScenePassBeginWords = 11, kScenePassEndWords = 3;
constexpr uint32_t kScenePassKindScene = 1;
constexpr uint32_t kScenePassSurface = 1, kScenePassProbe = 2;
// 0691: the feedback word (big endian, 4-byte aligned guest memory), release-stored by the
// backend at each kOpScenePassBegin it handles and whenever its bits change; the game reads it at
// each world latch and lowers a scene only while kFeedbackCapable is set. A backend that does not
// know the op (D3D12, ReGPU, an older plugin) never writes it, so it stays 0.
// [0] capable now, [1] a hold is active (or the session is stuck), [7:2] the last refusal's
// reason (fh1_scene_pass::Reason), [31:8] the low 24 bits of the last serial consumed.
constexpr uint32_t kFeedbackCapable = 1, kFeedbackHold = 2;
constexpr uint32_t kFeedbackReasonShift = 2, kFeedbackReasonMask = 0x3F;
constexpr uint32_t kFeedbackSerialShift = 8, kFeedbackSerialMask = 0xFFFFFF;
constexpr uint32_t kPassClassWords = 9, kPassEndWords = 11;
constexpr uint32_t kPassClassWordsWithPass = 10;  // 0680
// The draw classes of the pass ledger: who made the draws (FH1's D3D flush points).
enum PassClass : uint32_t {
  kPassClassD3D = 0,         // DrawVertices, DrawIndexedVertices
  kPassClassUp = 1,          // DrawVerticesUP, DrawIndexedVerticesUP (vertices copied in)
  kPassClassClear = 2,       // the clear's rectangle draw
  kPassClassTrack = 3,       // RunCommandBuffer of the track's model lists
  kPassClassProcedural = 4,  // RunCommandBuffer of the procedural models' lists
  kPassClassCar = 5,         // RunCommandBuffer of a car's models (the clones)
  kPassClassOtherList = 6,   // any other RunCommandBuffer
  kPassClassNone = 7,        // nothing marked yet (the command processor's own start)
  kPassClassCount = 8,
};
// A label: [31:24] kind, [23:16] the game's presentation pass, [15:8] its occurrence in the
// frame, [7:0] segments since the named one (0: the named segment itself).
enum PassKind : uint32_t {
  kPassKindStart = 1,         // before the frame's first named segment
  kPassKindPresentation = 2,  // a segment with the track, procedural or car draws of a pass
  kPassKindShadowMask = 3,    // a segment of the sun's shadow mask (its function to its resolve)
  kPassKindTail = 4,          // command processor only: after the last segment end
  kPassKindCars = 5,          // a segment with only cars' draws (their own pass numbers)
  kPassKindSwap = 6,          // command processor only: the swap's own work (after its call)
};
constexpr uint32_t PassLabel(uint32_t kind, uint32_t pass, uint32_t occurrence, uint32_t after) {
  return (kind & 0xFF) << 24 | (pass & 0xFF) << 16 | (occurrence & 0xFF) << 8 | (after & 0xFF);
}
constexpr uint32_t kListDefineWords = 8, kListBindWords = 12, kListDropWords = 4;
constexpr uint32_t kListRefused = 0xFFFFFFFFu;
constexpr uint32_t kListGroupNone = 0xFF;
// The game converted the list from a copy with its tile-bound packets put back (it was untiled
// when it first ran).
constexpr uint32_t kListRetiled = 1;
constexpr uint32_t kLiteralsHeaderWords = 5;
constexpr uint32_t kRefMaxWords = 16384;
constexpr uint32_t kConstantsSeed = 1;
constexpr uint32_t kConstantsHeaderWords = 5;
constexpr uint32_t kChunksPerPacket = 32;

enum Island : uint32_t {
  // The sun's shadow mask: its clear, the cascade passes, their resolve, the blur and its
  // resolves, up to the world pass's resolve of the mask.
  kIslandShadowMask = 1,
};
constexpr uint32_t kIslandCompareContents = 1;  // compare the group's result with a native one
// 0630: the game may skip some of the island's D3D calls (their records carry kRecordNative).
constexpr uint32_t kIslandNative = 2;
// 0630: the status word (big endian, in guest memory) the backend writes at each island begin.
// The game draws a group natively only while its bit is set, so the decision to skip guest calls
// is made before any is skipped; a backend that does not know the op (D3D12, ReGPU, an older
// plugin) never sets it.
constexpr uint32_t kStatusShadowMaskBlur = 1;  // the shadow mask's blurs and their resolves

// The D3D flush point a record was made at.
enum Kind : uint32_t {
  kKindNone = 0,
  kKindDrawVertices = 1,      // DrawVertices (DRAW_INDX, auto index)
  kKindDrawIndexed = 2,       // DrawIndexedVertices (an index buffer)
  kKindBeginVertices = 3,     // BeginVertices: a Draw*UP whose vertices the caller copies
  kKindDrawVerticesUp = 4,    // DrawVerticesUP (BeginVertices and the copy)
  kKindResolve = 5,           // Resolve
  kKindClear = 6,             // the clear's rectangle draw (immediate shaders)
  kKindRunCommandBuffer = 7,  // RunCommandBuffer
  kKindDrawIndexedUp = 8,     // DrawIndexedVerticesUP (indices and vertices copied in)
  kKindCount = 9,
};

// A record's words: kRecordHeaderWords, then the register shadow, then the fetch constants, then
// (kRecordVertexData) the first kVertexDataWords of an UP draw's vertex data. Its ALU constants
// come just before it in kOpConstants packets: all of them in an island's first record (the
// seed), otherwise the chunks that were dirty at the call, as a native renderer uploads them.
// Shadow sections are copied from guest memory as they are (guest byte order, like every PM4
// word); everything else is a plain value.
enum RecordWord : uint32_t {
  kRecMagic = 0,
  kRecOp = 1,
  kRecIsland = 2,
  kRecIndex = 3,  // the record's number in its island
  kRecKind = 4,
  kRecPrimitive = 5,     // the call's primitive type (xenos::PrimitiveType), when it has one
  kRecCount = 6,         // the call's vertex or index count, when it has one
  kRecIndexAddress = 7,  // indexed draws: the physical address of their first index
  kRecVertexShader = 8,  // the device's vertex shader object (guest address)
  kRecPixelShader = 9,   // the device's pixel shader object (guest address)
  kRecFlags = 10,
  kRecVertexDirtyHigh = 11,  // the vertex ALU constants' dirty mask at the call (device +0)
  kRecVertexDirtyLow = 12,
  kRecPixelDirtyHigh = 13,  // the pixel ALU constants' dirty mask at the call (device +8)
  kRecPixelDirtyLow = 14,
  kRecConstantPackets = 15,  // the kOpConstants and kOpLiterals packets sent for this record
  kRecordHeaderWords = 16,
};
constexpr uint32_t kRecordSeed = 1;        // its constants packets held all 512 constants
constexpr uint32_t kRecordVertexData = 2;  // the UP draw's vertex data follows
// 0630: the game did not make this D3D call; the backend draws it from the record.
constexpr uint32_t kRecordNative = 4;
// 0630: the call is the shadow mask's blur draw, of kind (flags >> kRecordBlurKindShift) & 15
// (the game's blur kinds: 0 the 2x2 box, 1/2 the 4-tap horizontal/vertical pair, 3/4 the 6-tap
// pair), or one of the mask's resolves after the island's first blur.
constexpr uint32_t kRecordBlur = 8;
constexpr uint32_t kRecordMaskResolve = 16;
constexpr uint32_t kRecordBlurKindShift = 8;
enum BlurKind : uint32_t {
  kBlurBox = 0,
  kBlurHorizontal4 = 1,
  kBlurVertical4 = 2,
  kBlurHorizontal6 = 3,
  kBlurVertical6 = 4,
  kBlurKindCount = 5,
};

// The D3D device's shadow of the registers it flushes with its register-block writer: device
// +10112 .. +10864, kRegisterShadowWords words. Each block is `count` consecutive registers
// from `first_register`, at word `shadow_word` of that range (the flush calls of
// DrawIndexedVertices, TU4 sub_82446330).
constexpr uint32_t kRegisterShadowOffset = 10112;
constexpr uint32_t kRegisterShadowWords = 188;
struct RegisterBlock {
  uint32_t first_register, shadow_word, count;
};
constexpr RegisterBlock kRegisterBlocks[] = {
    {0x4900, 0, 40},    // bool and loop constants
    {0x2000, 64, 16},   // RB_SURFACE_INFO .. PA_SC_SCREEN_SCISSOR_BR
    {0x2100, 83, 21},   // VGT_MAX_VTX_INDX .. PA_CL_VPORT_ZOFFSET
    {0x2180, 104, 5},   // SQ_PROGRAM_CNTL .. SQ_WRAPPING_1
    {0x2200, 109, 12},  // RB_DEPTHCONTROL .. RB_BLENDCONTROL3
    {0x2280, 121, 21},  // PA_SU_POINT_SIZE .. VGT_ENHANCE
    {0x2300, 142, 38},  // PA_SC_LINE_CNTL .. RB_COLOR_DEST_MASK (the copy registers among them)
    {0x2380, 180, 8},   // PA_SU_POLY_OFFSET_FRONT_SCALE .. PA_CL_POINT_CULL_RAD
};
// The fetch constants: device + 1152 + 24 n, 6 words each, registers 0x4800 + 6 n.
constexpr uint32_t kFetchOffset = 1152;
constexpr uint32_t kFetchWords = 32 * 6;
constexpr uint32_t kFetchFirstRegister = 0x4800;
// The ALU constants: vertex at device +1920, pixel at +6016, 256 float4 each, registers 0x4000
// (vertex) and 0x4400 (pixel). One dirty-mask bit covers a chunk of 4 constants (16 words): bit
// 63 the first.
constexpr uint32_t kAluOffset = 1920;
constexpr uint32_t kAluWords = 2048;
constexpr uint32_t kAluFirstRegister = 0x4000;
constexpr uint32_t kChunkWords = 16;
constexpr uint32_t kVertexDataWords = 20;

}  // namespace rex::graphics::fh1_host
