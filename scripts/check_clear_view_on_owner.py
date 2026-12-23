#!/usr/bin/env python3
"""Direct3D's clear view drawn on its 1x owner (ReIGlue 1510, FH1 #1221) against the stock 4x
view, bit for bit, on any Vulkan device (lavapipe will do).

The console's Direct3D clears a 1x depth buffer through a half-pitch 4x view of the same EDRAM
tiles. Stock, the render target cache draws that view on a 4x render target of its own and the
next 1x draw takes the tiles back: the 4x -> 1x transfer gives 1x pixel (2x + i, 2y + j) the
depth and stencil of sample i + 2j of 4x pixel (x, y) (VulkanRenderTargetCache::GetTransferShader,
"Same BPP, 4x -> 1x"), as a copy (same format: the depth value itself, the stencil exported).
1510 draws the view on the 1x owner at twice its coordinates instead. This test draws both ways
with the plugin's arithmetic and compares the 1x result:

  stock:    a 4x D/S image of the view's size (520x1264, the sun shadow map's), the rectangles as
            the plugin draws them (GetHostViewportInfo for a draw without clipping, at the
            device's maxViewportDimensions and at the Vulkan minimum 4096: ndc_scale 2 / E,
            ndc_offset (-E / 2 + offset) * 2 / E with E = min(8192, bound) and offset 0.5 for
            Direct3D pixel centres, an E x E host viewport, x * ndc_scale + ndc_offset * w with no
            contraction, the rectangle list as the plugin expands it: a strip mirrored across the
            longest edge), the guest scissor; then every sample put at its 1x pixel as above;
  owner:    a 1x image twice the size, the same vertices with the viewport of render scale 2 and
            the bound shifted by fh1_clear_view.h's kBoundsShift (E = min(8192, bound / 2), a
            2E x 2E host viewport) and the scissor doubled by its DoubleScissor; the classifier is
            given its Reach less the half-pixel offset;

both images first cleared to the same background (depth 0.25, stencil 0x5A), so every pixel and
every bit is compared: the covered ones (the clear's depth), the uncovered ones and the stencil
the clear leaves alone. Host formats D24_UNORM_S8_UINT (Intel, NVIDIA) and D32_SFLOAT_S8_UINT
(AMD, and D24S8 where D24 is missing), pixel centres Direct3D and OpenGL, the whole surface and an
inner scissor.

The shapes are the clears the traces show (the whole 4x view of the 1040x2528 target, a 1024x1024
and a 520x520 cascade at 1x, a quadrant, D3D's -0.5 corners) and edges a classifier could meet
(odd 1x edges, a one-column rectangle, two rectangles, corners in other orders), and shapes that
must not be exact: a quarter- and an eighth-pixel edge, a slanted rectangle, a sloped depth. Each
is given to the SDK's classifier (fh1_clear_view.h's CheckVertices, compiled here from --sdk).
The run passes when every shape the classifier takes is exact in every state, and the comparison
sees the difference in at least one shape it refuses (otherwise it could not see one at all).

A hand-run model check: only CheckVertices, Reach, kBoundsShift and DoubleScissor come from the
SDK. The vertex transform, the rectangle expansion, the viewport without clipping and the 4x -> 1x
transfer's sample order are Python copies of the plugin's code (VulkanRenderTargetCache's transfer
shader, PipelineGeometryShader::kRectangleList, GetHostViewportInfo); a change there is not seen
here. The game run's before/after resolves of the shadow map check the real transfers end to end.

--control samples (the 1x pixel taken from sample j + 2i, a transposed transfer) must make it fail
on the shapes with odd 1x edges: it prints "CONTROL SEEN" and exits 0 when it does, 1 when not.

  VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json \\
      python3 scripts/check_clear_view_on_owner.py [--sdk <ReIGlue checkout>] [--control samples]

Needs the Python vulkan and numpy packages, glslc and a C++17 compiler. Exits 0 on a pass.
"""

from pathlib import Path
import argparse
import os
import struct
import subprocess
import sys
import tempfile

import numpy as np
import vulkan as v

parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument("--sdk", type=Path, default=Path(__file__).resolve().parent.parent, help="ReIGlue checkout (default: this one)")
parser.add_argument("--control", choices=["samples"])
parser.add_argument("--glslc", default="glslc")
parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
parser.add_argument("--quick", action="store_true", help="the D32 format and Direct3D centres only")
args = parser.parse_args()
temporary = tempfile.TemporaryDirectory()
temp = Path(temporary.name)
commit = subprocess.run(["git", "-C", str(args.sdk), "describe", "--always", "--abbrev=12", "--dirty"], capture_output=True, text=True)
print("sdk %s: %s" % (args.sdk, commit.stdout.strip() or "not a git checkout"), flush=True)

W4, H4 = 520, 1264  # the sun shadow map's clear view (pitch 520 at 4x; 1040x2528 at 1x)
BACKGROUND_DEPTH, BACKGROUND_STENCIL = 0.25, 0x5A

# --- the SDK's classifier ------------------------------------------------------------------------
HARNESS = r"""
#include <rex/graphics/fh1_clear_view.h>
#include <cstdio>
namespace cv = rex::graphics::fh1_clear_view;
int main() {
  char kind;
  while (std::scanf(" %c", &kind) == 1) {
    if (kind == 'S') {
      unsigned id, n, reach_bits;
      std::scanf("%u %u %x", &id, &n, &reach_bits);
      float reach;
      std::memcpy(&reach, &reach_bits, 4);
      cv::Vertex vs[64];
      for (unsigned i = 0; i < n && i < 64; ++i) {
        unsigned x, y, z;
        std::scanf("%x %x %x", &x, &y, &z);
        std::memcpy(&vs[i].x, &x, 4);
        std::memcpy(&vs[i].y, &y, 4);
        std::memcpy(&vs[i].z, &z, 4);
        vs[i].w = 1.0f;
        vs[i].has_xy = vs[i].has_z = vs[i].has_w = true;
      }
      std::printf("%u %s\n", id, cv::VerdictName(cv::CheckVertices(vs, n, reach, reach)));
    } else if (kind == 'B') {
      unsigned bound;
      std::scanf("%u", &bound);
      std::printf("%u %u %.1f\n", cv::kBoundsShift, cv::kScaleShift, cv::Reach(bound));
    } else if (kind == 'C') {
      unsigned offset, extent;
      std::scanf("%u %u", &offset, &extent);
      cv::DoubleScissor(offset, extent);
      std::printf("%u %u\n", offset, extent);
    }
  }
  return 0;
}
"""
(temp / "harness.cpp").write_text(HARNESS)
subprocess.run([args.cxx, "-std=c++17", "-I", str(args.sdk / "include"), str(temp / "harness.cpp"), "-o", str(temp / "harness")], check=True)


def harness(lines):
    out = subprocess.run([str(temp / "harness")], input="\n".join(lines) + "\n", capture_output=True, text=True, check=True).stdout
    return out.split("\n")


def f32bits(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def rect(x0, y0, x1, y1, z):
    return [(x0, y0, z), (x1, y0, z), (x0, y1, z)]


# (name, vertices, inexact expected): guest window coordinates in 4x pixels, before the offsets.
SHAPES = [
    ("whole view", rect(0, 0, 520, 1264, 1.0), False),
    ("whole view, D3D -0.5 corners", rect(-0.5, -0.5, 519.5, 1263.5, 1.0), False),
    ("1024x1024 cascade", rect(0, 0, 512, 512, 1.0), False),
    ("520x520 at 1x", rect(0, 0, 260, 260, 0.5), False),
    ("quadrant 512-1024 at 1x", rect(256, 256, 512, 512, 0.0), False),
    ("odd 1x edges", rect(0.5, 0.5, 260.5, 300.5, 0.75), False),
    ("odd and even edges, z 1/3", rect(3.5, 7, 301, 400.5, 1.0 / 3.0), False),
    ("one 1x column", rect(10, 10, 10.5, 400, 0.6), False),
    ("one 1x row near the bottom", rect(0, 1262.5, 520, 1263, 0.9), False),
    ("rows 1000-1264 (past 1024, a 4096 bound's old reach)", rect(0, 1000, 520, 1264, 0.4), False),
    ("two rectangles", rect(0, 0, 100, 50, 1.0) + rect(100, 0, 200, 50.5, 1.0), False),
    ("corners in another order", [(300.5, 9.0, 0.8), (17.0, 9.0, 0.8), (300.5, 1000.5, 0.8)], False),
    ("corners, right angle last", [(17.0, 9.0, 0.8), (300.5, 1000.5, 0.8), (300.5, 9.0, 0.8)], False),
    ("past the surface", rect(-50, -50, 600, 1300, 1.0), False),
    ("quarter-pixel edge", rect(0.25, 0, 100.25, 100, 1.0), True),
    ("eighth-pixel edges", rect(0.125, 0.375, 100, 100.625, 1.0), True),
    ("slanted", [(0.0, 0.0, 1.0), (100.0, 10.0, 1.0), (-10.0, 100.0, 1.0)], True),
    ("sloped depth", [(0.0, 0.0, 0.2), (100.0, 0.0, 0.4), (0.0, 100.0, 0.6)], True),
]
def verdicts_for(reach):
    lines = []
    for i, (name, verts, _) in enumerate(SHAPES):
        lines.append("S %d %d %08x %s" % (i, len(verts), f32bits(reach), " ".join("%08x %08x %08x" % (f32bits(x), f32bits(y), f32bits(z)) for x, y, z in verts)))
    verdicts = {}
    for line in harness(lines):
        if line.strip():
            i, verdict = line.split(" ", 1)
            verdicts[int(i)] = verdict
    return verdicts

SCISSORS = [("full", (0, 0, W4, H4)), ("inner", (13, 21, 387, 979))]  # x, y, width, height (4x pixels)
doubled = {}
for name, (x, y, w, h) in SCISSORS:
    out = harness(["C %d %d" % (x, w), "C %d %d" % (y, h)])
    (dx, dw), (dy, dh) = [tuple(map(int, out[k].split())) for k in (0, 1)]
    doubled[name] = (dx, dy, dw, dh)

# --- device --------------------------------------------------------------------------------------
inst = v.vkCreateInstance(v.VkInstanceCreateInfo(pApplicationInfo=v.VkApplicationInfo(apiVersion=v.VK_MAKE_VERSION(1, 2, 0))), None)
phy = v.vkEnumeratePhysicalDevices(inst)[0]
props = v.vkGetPhysicalDeviceProperties(phy)
print("device:", props.deviceName, "standardSampleLocations", props.limits.standardSampleLocations, "subPixelPrecisionBits", props.limits.subPixelPrecisionBits, flush=True)
if not props.limits.standardSampleLocations:
    sys.exit("the device has no standard sample locations: the plugin keeps the stock view there")
family = next(i for i, p in enumerate(v.vkGetPhysicalDeviceQueueFamilyProperties(phy)) if p.queueFlags & v.VK_QUEUE_GRAPHICS_BIT)
dev = v.vkCreateDevice(phy, v.VkDeviceCreateInfo(queueCreateInfoCount=1, pQueueCreateInfos=[v.VkDeviceQueueCreateInfo(queueFamilyIndex=family, queueCount=1, pQueuePriorities=[1.0])]), None)
q = v.vkGetDeviceQueue(dev, family, 0)
mem_props = v.vkGetPhysicalDeviceMemoryProperties(phy)
MAX_VIEWPORT = min(props.limits.maxViewportDimensions[0], props.limits.maxViewportDimensions[1])
# The device's bound and the Vulkan minimum (4096): the redirect's host viewport must still reach
# every row of the view at the smallest bound a device may have.
BOUNDS = sorted({MAX_VIEWPORT, 4096}, reverse=True)
BOUNDS_SHIFT, SCALE_SHIFT, _ = harness(["B 4096"])[0].split()
BOUNDS_SHIFT, SCALE_SHIFT = int(BOUNDS_SHIFT), int(SCALE_SHIFT)
REACH = {b: float(harness(["B %d" % b])[0].split()[2]) for b in BOUNDS}
print("bounds:", ", ".join("%d (reach %.0f)" % (b, REACH[b]) for b in BOUNDS), "bounds shift", BOUNDS_SHIFT, flush=True)


def memory_type(bits, flags):
    for i in range(mem_props.memoryTypeCount):
        if bits & (1 << i) and mem_props.memoryTypes[i].propertyFlags & flags == flags:
            return i
    raise RuntimeError("no memory type")


def make_buffer(size, usage):
    b = v.vkCreateBuffer(dev, v.VkBufferCreateInfo(size=size, usage=usage, sharingMode=v.VK_SHARING_MODE_EXCLUSIVE), None)
    req = v.vkGetBufferMemoryRequirements(dev, b)
    m = v.vkAllocateMemory(dev, v.VkMemoryAllocateInfo(allocationSize=req.size, memoryTypeIndex=memory_type(req.memoryTypeBits, v.VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | v.VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)), None)
    v.vkBindBufferMemory(dev, b, m, 0)
    return b, m, v.vkMapMemory(dev, m, 0, size, 0)


def format_supported(fmt):
    p = v.vkGetPhysicalDeviceFormatProperties(phy, fmt)
    need = v.VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | v.VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT
    return p.optimalTilingFeatures & need == need


FORMATS = [(name, fmt) for name, fmt in (("D24_UNORM_S8_UINT", v.VK_FORMAT_D24_UNORM_S8_UINT), ("D32_SFLOAT_S8_UINT", v.VK_FORMAT_D32_SFLOAT_S8_UINT)) if format_supported(fmt)]
if args.quick:
    FORMATS = [f for f in FORMATS if f[0].startswith("D32")]
print("host depth formats:", ", ".join(n for n, _ in FORMATS), flush=True)
if not any(n.startswith("D24") for n, _ in FORMATS) and not args.quick:
    print("note: no D24_UNORM_S8_UINT on this device, that format is not checked", flush=True)

pool = v.vkCreateCommandPool(dev, v.VkCommandPoolCreateInfo(queueFamilyIndex=family, flags=v.VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT), None)
cmd = v.vkAllocateCommandBuffers(dev, v.VkCommandBufferAllocateInfo(commandPool=pool, level=v.VK_COMMAND_BUFFER_LEVEL_PRIMARY, commandBufferCount=1))[0]
descriptor_pool = v.vkCreateDescriptorPool(dev, v.VkDescriptorPoolCreateInfo(flags=v.VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT, maxSets=16, poolSizeCount=2, pPoolSizes=[
    v.VkDescriptorPoolSize(type=v.VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, descriptorCount=16), v.VkDescriptorPoolSize(type=v.VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, descriptorCount=32)]), None)
WHOLE_SIZE = (1 << 64) - 1


def submit(record):
    v.vkResetCommandBuffer(cmd, 0)
    v.vkBeginCommandBuffer(cmd, v.VkCommandBufferBeginInfo())
    record()
    v.vkEndCommandBuffer(cmd)
    v.vkQueueSubmit(q, 1, [v.VkSubmitInfo(commandBufferCount=1, pCommandBuffers=[cmd])], None)
    v.vkQueueWaitIdle(q)


# The entry point's name, kept alive: a nested stage structure keeps only the pointer to it.
MAIN = v.ffi.new("char[]", b"main")


def stage_info(stage, shader_module):
    info = v.VkPipelineShaderStageCreateInfo(stage=stage, module=shader_module, pName="main")
    info.pName = MAIN
    return info


def module(path):
    code = path.read_bytes()
    return v.vkCreateShaderModule(dev, v.VkShaderModuleCreateInfo(codeSize=len(code), pCode=code), None)


# The plugin's vertex transform (SpirvShaderTranslator: position * ndc_scale + ndc_offset * w, no
# contraction), the readback of every sample's depth bits and stencil.
VERT = r"""
#version 450
layout(location = 0) in vec4 position;
layout(push_constant) uniform Push { vec4 ndc_scale; vec4 ndc_offset; } pc;
void main() {
  precise vec3 scaled = position.xyz * pc.ndc_scale.xyz;
  precise vec3 offset = pc.ndc_offset.xyz * position.w;
  precise vec3 xyz = scaled + offset;
  gl_Position = vec4(xyz, position.w);
}
"""
READ = r"""
#version 450
#extension GL_EXT_samplerless_texture_functions : require
layout(local_size_x = 8, local_size_y = 8) in;
layout(push_constant) uniform Push { uint width; uint height; } pc;
layout(set = 0, binding = 0) uniform %(sampler)s depth_texture;
layout(set = 0, binding = 1) uniform u%(sampler)s stencil_texture;
layout(set = 0, binding = 2, std430) writeonly buffer Out { uvec2 data[]; };
void main() {
  uvec2 p = gl_GlobalInvocationID.xy;
  if (p.x >= pc.width || p.y >= pc.height) return;
  for (int s = 0; s < %(samples)d; ++s) {
    float d = texelFetch(depth_texture, ivec2(p), %(lod_or_sample)s).r;
    uint st = texelFetch(stencil_texture, ivec2(p), %(lod_or_sample)s).r;
    data[(p.y * pc.width + p.x) * %(samples)du + uint(s)] = uvec2(floatBitsToUint(d), st);
  }
}
"""
(temp / "draw.vert").write_text(VERT)
for samples in (1, 4):
    sub = {"sampler": "texture2DMS" if samples > 1 else "texture2D", "samples": samples, "lod_or_sample": "s" if samples > 1 else "0"}
    (temp / ("read%d.comp" % samples)).write_text(READ % sub)
for name in ("draw.vert", "read1.comp", "read4.comp"):
    subprocess.run([args.glslc, "-o", str(temp / (name + ".spv")), str(temp / name)], check=True)

SI, SB = v.VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, v.VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
read_set_layout = v.vkCreateDescriptorSetLayout(dev, v.VkDescriptorSetLayoutCreateInfo(bindingCount=3, pBindings=[
    v.VkDescriptorSetLayoutBinding(binding=i, descriptorType=t, descriptorCount=1, stageFlags=v.VK_SHADER_STAGE_COMPUTE_BIT) for i, t in enumerate((SI, SI, SB))]), None)
read_layout = v.vkCreatePipelineLayout(dev, v.VkPipelineLayoutCreateInfo(setLayoutCount=1, pSetLayouts=[read_set_layout], pushConstantRangeCount=1, pPushConstantRanges=[
    v.VkPushConstantRange(stageFlags=v.VK_SHADER_STAGE_COMPUTE_BIT, offset=0, size=8)]), None)
read_pipelines = {}
for s in (1, 4):
    info = v.VkComputePipelineCreateInfo(stage=stage_info(v.VK_SHADER_STAGE_COMPUTE_BIT, module(temp / ("read%d.comp.spv" % s))), layout=read_layout, basePipelineIndex=-1)
    info.stage.pName = MAIN
    read_pipelines[s] = v.vkCreateComputePipelines(dev, None, 1, [info], None)[0]
draw_layout = v.vkCreatePipelineLayout(dev, v.VkPipelineLayoutCreateInfo(pushConstantRangeCount=1, pPushConstantRanges=[
    v.VkPushConstantRange(stageFlags=v.VK_SHADER_STAGE_VERTEX_BIT, offset=0, size=32)]), None)
vert_module = module(temp / "draw.vert.spv")
draw_pipelines = {}


def draw_pipeline(fmt, samples):
    key = (fmt, samples)
    if key not in draw_pipelines:
        attachment = v.VkAttachmentDescription(format=fmt, samples=samples, loadOp=v.VK_ATTACHMENT_LOAD_OP_CLEAR, storeOp=v.VK_ATTACHMENT_STORE_OP_STORE,
                                               stencilLoadOp=v.VK_ATTACHMENT_LOAD_OP_CLEAR, stencilStoreOp=v.VK_ATTACHMENT_STORE_OP_STORE,
                                               initialLayout=v.VK_IMAGE_LAYOUT_UNDEFINED, finalLayout=v.VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        subpass = v.VkSubpassDescription(pipelineBindPoint=v.VK_PIPELINE_BIND_POINT_GRAPHICS, pDepthStencilAttachment=[v.VkAttachmentReference(attachment=0, layout=v.VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL)])
        dependency = v.VkSubpassDependency(srcSubpass=0, dstSubpass=v.VK_SUBPASS_EXTERNAL, srcStageMask=v.VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, dstStageMask=v.VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                           srcAccessMask=v.VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, dstAccessMask=v.VK_ACCESS_SHADER_READ_BIT)
        render_pass = v.vkCreateRenderPass(dev, v.VkRenderPassCreateInfo(attachmentCount=1, pAttachments=[attachment], subpassCount=1, pSubpasses=[subpass], dependencyCount=1, pDependencies=[dependency]), None)
        pipeline = v.vkCreateGraphicsPipelines(dev, None, 1, [v.VkGraphicsPipelineCreateInfo(
            stageCount=1, pStages=[stage_info(v.VK_SHADER_STAGE_VERTEX_BIT, vert_module)],
            pVertexInputState=v.VkPipelineVertexInputStateCreateInfo(vertexBindingDescriptionCount=1, pVertexBindingDescriptions=[v.VkVertexInputBindingDescription(binding=0, stride=16, inputRate=v.VK_VERTEX_INPUT_RATE_VERTEX)],
                                                                     vertexAttributeDescriptionCount=1, pVertexAttributeDescriptions=[v.VkVertexInputAttributeDescription(location=0, binding=0, format=v.VK_FORMAT_R32G32B32A32_SFLOAT, offset=0)]),
            pInputAssemblyState=v.VkPipelineInputAssemblyStateCreateInfo(topology=v.VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP),
            pViewportState=v.VkPipelineViewportStateCreateInfo(viewportCount=1, scissorCount=1),
            pRasterizationState=v.VkPipelineRasterizationStateCreateInfo(polygonMode=v.VK_POLYGON_MODE_FILL, cullMode=v.VK_CULL_MODE_NONE, lineWidth=1.0),
            pMultisampleState=v.VkPipelineMultisampleStateCreateInfo(rasterizationSamples=samples),
            pDepthStencilState=v.VkPipelineDepthStencilStateCreateInfo(depthTestEnable=v.VK_TRUE, depthWriteEnable=v.VK_TRUE, depthCompareOp=v.VK_COMPARE_OP_ALWAYS, stencilTestEnable=v.VK_FALSE),
            pDynamicState=v.VkPipelineDynamicStateCreateInfo(dynamicStateCount=2, pDynamicStates=[v.VK_DYNAMIC_STATE_VIEWPORT, v.VK_DYNAMIC_STATE_SCISSOR]),
            layout=draw_layout, renderPass=render_pass, subpass=0, basePipelineIndex=-1)], None)[0]
        draw_pipelines[key] = (render_pass, pipeline)
    return draw_pipelines[key]


def strip(verts):
    """The plugin's rectangle expansion (PipelineGeometryShader::kRectangleList): the strip starts
    at the vertex opposite the longest edge, the fourth vertex mirrored across it."""
    out = []
    for r in range(0, len(verts), 3):
        t = [np.array(p[:2], dtype=np.float32) for p in verts[r : r + 3]]
        z = [p[2] for p in verts[r : r + 3]]
        lengths = []
        for i in range(3):
            e = t[(2 + i) % 3] - t[(1 + i) % 3]
            lengths.append(np.float32(e[0] * e[0] + e[1] * e[1]))
        first = 0 if (lengths[0] > lengths[1] and lengths[0] > lengths[2]) else (1 if lengths[1] > lengths[2] else 2)
        idx = [first, (first + 1) % 3, (first + 2) % 3]
        corners = [(t[i][0], t[i][1], np.float32(z[i])) for i in idx]
        m = t[idx[1]] + t[idx[2]] - t[idx[0]]
        zs = [np.float32(x) for x in z]
        corners.append((m[0], m[1], zs[idx[1]] + zs[idx[2]] - zs[idx[0]]))
        out.append(corners)
    return out


def render(fmt, samples, verts, pixel_centre, scissor, scale, bound):
    """One clear drawn on a fresh image of `samples` (1: twice the view's size): every sample's
    depth bits and stencil, (height, width, samples, 2) uint32."""
    width, height = W4 * (2 if samples == 1 else 1), H4 * (2 if samples == 1 else 1)
    image = v.vkCreateImage(dev, v.VkImageCreateInfo(imageType=v.VK_IMAGE_TYPE_2D, format=fmt, extent=v.VkExtent3D(width, height, 1), mipLevels=1, arrayLayers=1, samples=samples,
                                                     tiling=v.VK_IMAGE_TILING_OPTIMAL, usage=v.VK_IMAGE_USAGE_SAMPLED_BIT | v.VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                                     sharingMode=v.VK_SHARING_MODE_EXCLUSIVE, initialLayout=v.VK_IMAGE_LAYOUT_UNDEFINED), None)
    req = v.vkGetImageMemoryRequirements(dev, image)
    memory = v.vkAllocateMemory(dev, v.VkMemoryAllocateInfo(allocationSize=req.size, memoryTypeIndex=memory_type(req.memoryTypeBits, 0)), None)
    v.vkBindImageMemory(dev, image, memory, 0)

    def view(aspect):
        return v.vkCreateImageView(dev, v.VkImageViewCreateInfo(image=image, viewType=v.VK_IMAGE_VIEW_TYPE_2D, format=fmt, subresourceRange=v.VkImageSubresourceRange(aspectMask=aspect, levelCount=1, layerCount=1)), None)

    views = [view(v.VK_IMAGE_ASPECT_DEPTH_BIT | v.VK_IMAGE_ASPECT_STENCIL_BIT), view(v.VK_IMAGE_ASPECT_DEPTH_BIT), view(v.VK_IMAGE_ASPECT_STENCIL_BIT)]
    render_pass, pipeline = draw_pipeline(fmt, samples)
    framebuffer = v.vkCreateFramebuffer(dev, v.VkFramebufferCreateInfo(renderPass=render_pass, attachmentCount=1, pAttachments=[views[0]], width=width, height=height, layers=1), None)
    # GetHostViewportInfo without clipping, at render scale `scale` with the bounds divided by it.
    x_max = bound >> (BOUNDS_SHIFT if scale > 1 else 0)
    extent_unscaled = min(8192, x_max // scale)
    offset_add = 0.5 if pixel_centre == "d3d" else 0.0
    ndc_scale = np.float32(2.0) / np.float32(extent_unscaled)
    ndc_offset = (np.float32(-extent_unscaled * 0.5) + np.float32(offset_add)) * (np.float32(2.0) / np.float32(extent_unscaled))
    host_extent = extent_unscaled * scale
    strips = strip(verts)
    vertex_data = np.array([c + (1.0,) for s in strips for c in s], dtype=np.float32)
    vb = make_buffer(max(16, vertex_data.nbytes), v.VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)
    if vertex_data.nbytes:
        vb[2][:] = vertex_data.tobytes()
    out = make_buffer(width * height * samples * 8, v.VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)
    dset = v.vkAllocateDescriptorSets(dev, v.VkDescriptorSetAllocateInfo(descriptorPool=descriptor_pool, descriptorSetCount=1, pSetLayouts=[read_set_layout]))[0]
    v.vkUpdateDescriptorSets(dev, 3, [
        v.VkWriteDescriptorSet(dstSet=dset, dstBinding=0, descriptorCount=1, descriptorType=SI, pImageInfo=[v.VkDescriptorImageInfo(imageView=views[1], imageLayout=v.VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)]),
        v.VkWriteDescriptorSet(dstSet=dset, dstBinding=1, descriptorCount=1, descriptorType=SI, pImageInfo=[v.VkDescriptorImageInfo(imageView=views[2], imageLayout=v.VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)]),
        v.VkWriteDescriptorSet(dstSet=dset, dstBinding=2, descriptorCount=1, descriptorType=SB, pBufferInfo=[v.VkDescriptorBufferInfo(buffer=out[0], offset=0, range=WHOLE_SIZE)]),
    ], 0, None)
    sx, sy, sw, sh = scissor

    def record():
        clear = v.VkClearValue(depthStencil=v.VkClearDepthStencilValue(depth=BACKGROUND_DEPTH, stencil=BACKGROUND_STENCIL))
        v.vkCmdBeginRenderPass(cmd, v.VkRenderPassBeginInfo(renderPass=render_pass, framebuffer=framebuffer, renderArea=v.VkRect2D(extent=v.VkExtent2D(width, height)), clearValueCount=1, pClearValues=[clear]), v.VK_SUBPASS_CONTENTS_INLINE)
        v.vkCmdBindPipeline(cmd, v.VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline)
        v.vkCmdSetViewport(cmd, 0, 1, [v.VkViewport(0.0, 0.0, float(host_extent), float(host_extent), 0.0, 1.0)])
        x0, y0 = min(sx, width), min(sy, height)
        v.vkCmdSetScissor(cmd, 0, 1, [v.VkRect2D(offset=v.VkOffset2D(x0, y0), extent=v.VkExtent2D(max(0, min(sw, width - x0)), max(0, min(sh, height - y0))))])
        v.vkCmdPushConstants(cmd, draw_layout, v.VK_SHADER_STAGE_VERTEX_BIT, 0, 32, v.ffi.new("float[]", [float(ndc_scale)] * 2 + [1.0, 0.0] + [float(ndc_offset)] * 2 + [0.0, 0.0]))
        v.vkCmdBindVertexBuffers(cmd, 0, 1, [vb[0]], [0])
        for i in range(len(strips)):
            v.vkCmdDraw(cmd, 4, 1, 4 * i, 0)
        v.vkCmdEndRenderPass(cmd)
        v.vkCmdBindPipeline(cmd, v.VK_PIPELINE_BIND_POINT_COMPUTE, read_pipelines[samples])
        v.vkCmdBindDescriptorSets(cmd, v.VK_PIPELINE_BIND_POINT_COMPUTE, read_layout, 0, 1, [dset], 0, None)
        v.vkCmdPushConstants(cmd, read_layout, v.VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, v.ffi.new("uint32_t[]", [width, height]))
        v.vkCmdDispatch(cmd, (width + 7) // 8, (height + 7) // 8, 1)
        v.vkCmdPipelineBarrier(cmd, v.VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, v.VK_PIPELINE_STAGE_HOST_BIT, 0, 1, [v.VkMemoryBarrier(srcAccessMask=v.VK_ACCESS_SHADER_WRITE_BIT, dstAccessMask=v.VK_ACCESS_HOST_READ_BIT)], 0, None, 0, None)

    submit(record)
    data = np.frombuffer(bytes(out[2][:]), dtype=np.uint32).reshape(height, width, samples, 2).copy()
    v.vkFreeDescriptorSets(dev, descriptor_pool, 1, [dset])
    v.vkDestroyFramebuffer(dev, framebuffer, None)
    for x in views:
        v.vkDestroyImageView(dev, x, None)
    v.vkDestroyImage(dev, image, None)
    v.vkFreeMemory(dev, memory, None)
    for b in (vb, out):
        v.vkUnmapMemory(dev, b[1])
        v.vkDestroyBuffer(dev, b[0], None)
        v.vkFreeMemory(dev, b[1], None)
    return data


def stock_to_1x(s4):
    """The 4x -> 1x transfer: 1x pixel (2x + i, 2y + j) from sample i + 2j of 4x pixel (x, y)
    (--control samples: from sample j + 2i)."""
    h, w = s4.shape[:2]
    samples = s4.reshape(h, w, 2, 2, 2)  # [y, x, j, i, channel] for sample i + 2j
    if args.control == "samples":
        samples = samples.transpose(0, 1, 3, 2, 4)
    return samples.transpose(0, 2, 1, 3, 4).reshape(2 * h, 2 * w, 2)


centres = ["d3d"] if args.quick else ["d3d", "opengl"]
failures, refused_inexact, accepted, results = [], 0, 0, []
for fmt_name, fmt in FORMATS:
    empty = render(fmt, 1, [], "d3d", (0, 0, 2 * W4, 2 * H4), 2, MAX_VIEWPORT)
    background = (int(empty[0, 0, 0, 0]), int(empty[0, 0, 0, 1]))
    assert np.all(empty[:, :, 0, 0] == background[0]) and background[1] == BACKGROUND_STENCIL
    for bound, centre in [(b, c) for b in BOUNDS for c in centres]:
        verdicts = verdicts_for(REACH[bound] - (0.5 if centre == "d3d" else 0.0))
        for scissor_name, scissor in SCISSORS:
            for i, (name, verts, expect_inexact) in enumerate(SHAPES):
                stock = stock_to_1x(render(fmt, 4, verts, centre, scissor, 1, bound))
                owner = render(fmt, 1, verts, centre, doubled[scissor_name], 2, bound)[:, :, 0, :]
                differ = int(np.count_nonzero(np.any(stock != owner, axis=2)))
                covered = int(np.count_nonzero(owner[:, :, 0] != np.uint32(background[0])))
                stencil_kept = bool(np.all(owner[:, :, 1] == BACKGROUND_STENCIL) and np.all(stock[:, :, 1] == BACKGROUND_STENCIL))
                takes = verdicts[i] == "on owner"
                exact = differ == 0 and stencil_kept
                line = "%-19s %5d %-6s %-5s %-34s classifier %-9s %s (%d of %d 1x pixels differ, %d covered%s)" % (
                    fmt_name, bound, centre, scissor_name, name, verdicts[i], "exact" if exact else "NOT EXACT", differ, stock.shape[0] * stock.shape[1], covered,
                    "" if stencil_kept else ", stencil changed")
                print(line, flush=True)
                if takes:
                    accepted += 1
                    if not exact:
                        failures.append(line)
                    elif not covered and scissor_name == "full":
                        failures.append(line + ": covers nothing, the check sees nothing")
                elif not exact:
                    refused_inexact += 1
                if expect_inexact and takes:
                    failures.append(line + ": the classifier takes a shape that is not exact by design")

print("classifier took %d shape-states; %d refused shape-states differ" % (accepted, refused_inexact), flush=True)
if refused_inexact == 0:
    failures.append("no refused shape differs: the comparison cannot see a difference")
if args.control:
    if failures:
        print("CONTROL SEEN (%s): %d failing lines" % (args.control, len(failures)))
        sys.exit(0)
    print("CONTROL NOT SEEN (%s): the run passed with a transposed transfer" % args.control)
    sys.exit(1)
if failures:
    print("FAIL:\n  " + "\n  ".join(failures))
    sys.exit(1)
print("PASS: every clear view the classifier takes is bit-exact on its 1x owner")
