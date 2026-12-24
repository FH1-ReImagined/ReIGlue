#!/usr/bin/env python3
"""The shadow lease (ReIGlue 1580, FH1 #1233) against the stock round trip, bit for bit, on any
Vulkan device (lavapipe will do).

Stock, a sun shadow map resolve dumps the 1x D24S8 host depth into the EDRAM buffer
(VulkanRenderTargetCache::GetDumpPipeline, kD24S8: an unsigned conversion of
RoundEven(depth * 16777215) in bits 8...31, the stencil below), the resolve copy moves each 32-bit
word into the tiled destination with the copy's endian swap (k8in32), and the shadow mask's
texture loads it with texture_load_depth_unorm (the texture's endian swap, >> 8,
float(d + (d >> 23)) * 2^-24) into R32_SFLOAT. The lease writes the texture from the host depth
directly. This test draws depth images in both host formats, D24_UNORM_S8_UINT (Intel, NVIDIA) and
D32_SFLOAT_S8_UINT (AMD), with a fragment shader that writes chosen depths (every 24-bit code near
the 0.5 carry and the top, ties of the rounding, random values, 0 and 1), runs

  stock:  the dump's arithmetic (a GLSL copy of the SPIR-V GetDumpPipeline builds), the copy as a
          Python model (the word byte-swapped, placed at texture_util::GetTiledOffset2D), then the
          SDK's own texture_load_depth_unorm shader (its SPIR-V from
          src/graphics/shaders/vulkan_spirv/texture_load_depth_unorm_cs.h) with the constants
          VulkanTextureCache gives it;
  lease:  the SDK's own lease shaders (src/graphics/vulkan/fh1_shadow_lease.cpp, kLeaseHead and
          kLeaseBody around kLeaseToBuffer or kLeaseToImage): into a buffer
          (vulkan_shadow_lease_write=copy, which the texture cache's copy then puts in the image)
          and into an R32_SFLOAT storage image (=storage), read back with a copy;

and compares every texel's 32 bits, for the rectangles the game resolves: the whole 1024x1024 (the
car cascade), a 512x512 quadrant at (512, 512) (the atlas) and a 520x520 at (0, 0) (the near
cascades), from a render target origin that is not (0, 0).

For the whole map it also checks the write-back after a CPU write (kWriteBackShader): the CPU has
written part of the memory (a 512 KB texture at +0x58000, as the map screen does), the rest holds
the lease's stale bytes (zeros, as with the poison test aid); the write-back writes the lease's
texels into the pages the CPU did not write, and the SDK's texture_load_depth_unorm of that memory
must give every texel's 32 bits as its load of the stock memory with the same CPU write, and the
CPU's bytes must be left as they were.

A hand-run model check: the dump's arithmetic and the copy are copies of the plugin's; the load and
the lease are the SDK's. The game's verify mode compares the real thing on the GPU.

--control depth+2 runs the lease with its depth+2 test perturbation: every compare must then see
differences ("CONTROL SEEN", exit 0), else exit 1.

  VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json \\
      python3 scripts/check_shadow_lease.py [--sdk <ReIGlue checkout>] [--control depth+2]

Needs the Python vulkan and numpy packages and glslc. Exits 0 on a pass.
"""

from pathlib import Path
import argparse
import re
import subprocess
import sys
import tempfile

import numpy as np
import vulkan as v

parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument("--sdk", type=Path, default=Path(__file__).resolve().parent.parent, help="ReIGlue checkout (default: this one)")
parser.add_argument("--control", choices=["depth+2"])
parser.add_argument("--glslc", default="glslc")
args = parser.parse_args()
temporary = tempfile.TemporaryDirectory()
temp = Path(temporary.name)
commit = subprocess.run(["git", "-C", str(args.sdk), "describe", "--always", "--abbrev=12", "--dirty"], capture_output=True, text=True)
print("sdk %s: %s" % (args.sdk, commit.stdout.strip() or "not a git checkout"), flush=True)

SIZE = 1024
RT_W, RT_H = 1040, 1088          # the render target (pitch 13 tiles); the rectangle starts at RT_ORIGIN
RT_ORIGIN = (16, 48)
STENCIL = 0x5A

# --- the SDK's shaders ----------------------------------------------------------------------------
lease_cpp = (args.sdk / "src/graphics/vulkan/fh1_shadow_lease.cpp").read_text()


def raw(name):
    source = re.search(name + r'\[\]\s*=\s*R"glsl\((.*?)\)glsl"', lease_cpp, re.S)
    if not source:
        sys.exit(name + " not found in fh1_shadow_lease.cpp")
    return source.group(1)


# The two writes as the SDK builds them: kLeaseHead + the write + kLeaseBody.
(temp / "lease.comp").write_text(raw("kLeaseHead") + raw("kLeaseToBuffer") + raw("kLeaseBody"))
(temp / "storage.comp").write_text(raw("kLeaseHead") + raw("kLeaseToImage") + raw("kLeaseBody"))
(temp / "writeback.comp").write_text(raw("kWriteBackShader"))
header = (args.sdk / "src/graphics/shaders/vulkan_spirv/texture_load_depth_unorm_cs.h").read_text()
body = header[header.index("#endif"):]
words = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{8})", body[body.index("{"):body.index("}")])]
if not words or words[0] != 0x07230203:
    sys.exit("texture_load_depth_unorm_cs.h: no SPIR-V array")
(temp / "load.spv").write_bytes(np.array(words, dtype=np.uint32).tobytes())

# The dump's kD24S8 arithmetic (GetDumpPipeline: an image fetch of the depth and of the stencil,
# OpConvertFToU(RoundEven(depth * float(0xFFFFFF))), OpBitFieldInsert(stencil, that, 8, 24)), for the
# rectangle, into a linear buffer of words.
DUMP = r"""#version 450
#extension GL_EXT_samplerless_texture_functions : require
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform texture2D depth_texture;
layout(set = 0, binding = 1) uniform utexture2D stencil_texture;
layout(set = 0, binding = 2) buffer Words { uint words[]; };
layout(push_constant) uniform Params { ivec4 rect; } pc;
void main() {
  uvec2 p = gl_GlobalInvocationID.xy;
  if (p.x >= uint(pc.rect.z) || p.y >= uint(pc.rect.w)) return;
  ivec2 s = pc.rect.xy + ivec2(p);
  float depth = texelFetch(depth_texture, s, 0).x;
  uint stencil = texelFetch(stencil_texture, s, 0).x;
  words[p.y * uint(pc.rect.z) + p.x] = bitfieldInsert(stencil, uint(roundEven(depth * 16777215.0)), 8, 24);
}
"""
# The depth image's contents: a full-screen triangle whose fragments write the chosen depth.
VERT = r"""#version 450
void main() { gl_Position = vec4(vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2) * 2.0 - 1.0, 0.0, 1.0); }
"""
FRAG = r"""#version 450
layout(set = 0, binding = 0) readonly buffer Depths { uint depths[]; };
layout(push_constant) uniform Params { uint width; } pc;
void main() {
  ivec2 p = ivec2(gl_FragCoord.xy);
  gl_FragDepth = uintBitsToFloat(depths[p.y * pc.width + p.x]);
}
"""
for name, text in (("dump.comp", DUMP), ("draw.vert", VERT), ("draw.frag", FRAG)):
    (temp / name).write_text(text)
for name in ("lease.comp", "storage.comp", "writeback.comp", "dump.comp", "draw.vert", "draw.frag"):
    subprocess.run([args.glslc, "--target-env=vulkan1.0", "-o", str(temp / (name + ".spv")), str(temp / name)], check=True)

# --- the device -----------------------------------------------------------------------------------
instance = v.vkCreateInstance(v.VkInstanceCreateInfo(pApplicationInfo=v.VkApplicationInfo(apiVersion=v.VK_MAKE_VERSION(1, 1, 0))), None)
phy = v.vkEnumeratePhysicalDevices(instance)[0]
props = v.vkGetPhysicalDeviceProperties(phy)
print("device:", props.deviceName, flush=True)
family = next(i for i, p in enumerate(v.vkGetPhysicalDeviceQueueFamilyProperties(phy)) if p.queueFlags & v.VK_QUEUE_GRAPHICS_BIT)
dev = v.vkCreateDevice(phy, v.VkDeviceCreateInfo(queueCreateInfoCount=1, pQueueCreateInfos=[v.VkDeviceQueueCreateInfo(queueFamilyIndex=family, queueCount=1, pQueuePriorities=[1.0])]), None)
q = v.vkGetDeviceQueue(dev, family, 0)
mem_props = v.vkGetPhysicalDeviceMemoryProperties(phy)
WHOLE_SIZE = (1 << 64) - 1
MAIN = v.ffi.new("char[]", b"main")
SI, SB = v.VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, v.VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
CS = v.VK_SHADER_STAGE_COMPUTE_BIT


def memory_type(bits, flags):
    for i in range(mem_props.memoryTypeCount):
        if bits & (1 << i) and mem_props.memoryTypes[i].propertyFlags & flags == flags:
            return i
    raise RuntimeError("no memory type")


def make_buffer(size):
    b = v.vkCreateBuffer(dev, v.VkBufferCreateInfo(size=size, usage=v.VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, sharingMode=v.VK_SHARING_MODE_EXCLUSIVE), None)
    req = v.vkGetBufferMemoryRequirements(dev, b)
    m = v.vkAllocateMemory(dev, v.VkMemoryAllocateInfo(allocationSize=req.size, memoryTypeIndex=memory_type(req.memoryTypeBits, v.VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | v.VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)), None)
    v.vkBindBufferMemory(dev, b, m, 0)
    return b, m, v.vkMapMemory(dev, m, 0, size, 0)


def format_supported(fmt):
    p = v.vkGetPhysicalDeviceFormatProperties(phy, fmt)
    need = v.VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | v.VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT
    return p.optimalTilingFeatures & need == need


FORMATS = [(name, fmt) for name, fmt in (("D24_UNORM_S8_UINT", v.VK_FORMAT_D24_UNORM_S8_UINT), ("D32_SFLOAT_S8_UINT", v.VK_FORMAT_D32_SFLOAT_S8_UINT)) if format_supported(fmt)]
print("host depth formats:", ", ".join(n for n, _ in FORMATS), flush=True)
if not any(n.startswith("D24") for n, _ in FORMATS):
    print("note: no D24_UNORM_S8_UINT on this device, that format is not checked", flush=True)

pool = v.vkCreateCommandPool(dev, v.VkCommandPoolCreateInfo(queueFamilyIndex=family, flags=v.VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT), None)
cmd = v.vkAllocateCommandBuffers(dev, v.VkCommandBufferAllocateInfo(commandPool=pool, level=v.VK_COMMAND_BUFFER_LEVEL_PRIMARY, commandBufferCount=1))[0]
descriptor_pool = v.vkCreateDescriptorPool(dev, v.VkDescriptorPoolCreateInfo(flags=v.VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT, maxSets=16, poolSizeCount=2, pPoolSizes=[
    v.VkDescriptorPoolSize(type=SB, descriptorCount=32), v.VkDescriptorPoolSize(type=SI, descriptorCount=32)]), None)


def submit(record):
    v.vkResetCommandBuffer(cmd, 0)
    v.vkBeginCommandBuffer(cmd, v.VkCommandBufferBeginInfo())
    record()
    v.vkCmdPipelineBarrier(cmd, v.VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, v.VK_PIPELINE_STAGE_HOST_BIT, 0, 1, [v.VkMemoryBarrier(srcAccessMask=v.VK_ACCESS_SHADER_WRITE_BIT, dstAccessMask=v.VK_ACCESS_HOST_READ_BIT)], 0, None, 0, None)
    v.vkEndCommandBuffer(cmd)
    v.vkQueueSubmit(q, 1, [v.VkSubmitInfo(commandBufferCount=1, pCommandBuffers=[cmd])], None)
    v.vkQueueWaitIdle(q)


def module(path):
    code = path.read_bytes()
    return v.vkCreateShaderModule(dev, v.VkShaderModuleCreateInfo(codeSize=len(code), pCode=code), None)


def stage_info(stage, shader_module):
    info = v.VkPipelineShaderStageCreateInfo(stage=stage, module=shader_module, pName="main")
    info.pName = MAIN
    return info


def set_layout(types, stages=CS):
    return v.vkCreateDescriptorSetLayout(dev, v.VkDescriptorSetLayoutCreateInfo(bindingCount=len(types), pBindings=[
        v.VkDescriptorSetLayoutBinding(binding=i, descriptorType=t, descriptorCount=1, stageFlags=stages) for i, t in enumerate(types)]), None)


def compute_pipeline(spv, set_layouts, push_size):
    layout = v.vkCreatePipelineLayout(dev, v.VkPipelineLayoutCreateInfo(setLayoutCount=len(set_layouts), pSetLayouts=set_layouts, pushConstantRangeCount=1, pPushConstantRanges=[
        v.VkPushConstantRange(stageFlags=CS, offset=0, size=push_size)]), None)
    info = v.VkComputePipelineCreateInfo(stage=stage_info(CS, module(spv)), layout=layout, basePipelineIndex=-1)
    info.stage.pName = MAIN
    return layout, v.vkCreateComputePipelines(dev, None, 1, [info], None)[0]


def allocate(layout):
    return v.vkAllocateDescriptorSets(dev, v.VkDescriptorSetAllocateInfo(descriptorPool=descriptor_pool, descriptorSetCount=1, pSetLayouts=[layout]))[0]


def write_buffer(dset, binding, buffer):
    return v.VkWriteDescriptorSet(dstSet=dset, dstBinding=binding, descriptorCount=1, descriptorType=SB, pBufferInfo=[v.VkDescriptorBufferInfo(buffer=buffer, offset=0, range=WHOLE_SIZE)])


def write_image(dset, binding, view):
    return v.VkWriteDescriptorSet(dstSet=dset, dstBinding=binding, descriptorCount=1, descriptorType=SI, pImageInfo=[v.VkDescriptorImageInfo(imageView=view, imageLayout=v.VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)])


# The lease: set 0 the render target's depth (and stencil, as VulkanRenderTarget's transfer source
# set), set 1 the texels; 32 bytes of push constants (fh1_shadow_lease.cpp's PushConstants).
lease_depth_layout = set_layout([SI, SI])
buffer_layout = set_layout([SB])
lease_layout, lease_pipeline = compute_pipeline(temp / "lease.comp.spv", [lease_depth_layout, buffer_layout], 32)
storage_image_layout = set_layout([v.VK_DESCRIPTOR_TYPE_STORAGE_IMAGE])
storage_layout, storage_pipeline = compute_pipeline(temp / "storage.comp.spv", [lease_depth_layout, storage_image_layout], 32)
# The write-back: one set (the texture, sampled; the guest memory), 32 bytes of push constants.
write_back_set_layout = set_layout([SI, SB])
write_back_layout, write_back_pipeline = compute_pipeline(temp / "writeback.comp.spv", [write_back_set_layout], 32)
dump_set_layout = set_layout([SI, SI, SB])
dump_layout, dump_pipeline = compute_pipeline(temp / "dump.comp.spv", [dump_set_layout], 16)
# texture_load_depth_unorm: set 0 the host buffer, set 1 the guest memory, LoadConstants (40 bytes).
load_layout, load_pipeline = compute_pipeline(temp / "load.spv", [buffer_layout, buffer_layout], 40)
draw_set_layout = set_layout([SB], v.VK_SHADER_STAGE_FRAGMENT_BIT)
draw_layout = v.vkCreatePipelineLayout(dev, v.VkPipelineLayoutCreateInfo(setLayoutCount=1, pSetLayouts=[draw_set_layout], pushConstantRangeCount=1, pPushConstantRanges=[
    v.VkPushConstantRange(stageFlags=v.VK_SHADER_STAGE_FRAGMENT_BIT, offset=0, size=4)]), None)


def tiled_offset_2d(x, y, pitch, bpb_log2):
    """texture_util::GetTiledOffset2D, element-wise on numpy arrays."""
    pitch = (pitch + 31) & ~31
    macro = ((x >> 5) + (y >> 5) * (pitch >> 5)) << (bpb_log2 + 7)
    micro = ((x & 7) + ((y & 0xE) << 2)) << bpb_log2
    offset = macro + ((micro & ~0xF) << 1) + (micro & 0xF) + ((y & 1) << 4)
    return ((offset & ~0x1FF) << 3) + ((y & 16) << 7) + ((offset & 0x1C0) << 2) + (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (offset & 0x3F)


def depth_values():
    """The depths drawn, RT_H x RT_W floats: every 24-bit code around the 0.5 carry (d >> 23 goes
    to 1) and at the top, exact rounding ties (k + 0.5) / 16777215, the codes themselves, random
    values, 0, 1 and the floats next to them."""
    rng = np.random.default_rng(1580)
    n = RT_W * RT_H
    out = rng.random(n, dtype=np.float32)
    codes = np.concatenate([np.arange(0x7FF000, 0x801000), np.arange(0xFFE000, 0x1000000), np.arange(0, 0x2000)]).astype(np.float64)
    pos = 0
    for values in (codes / 16777215.0, (codes + 0.5) / 16777215.0, (codes - 0.5).clip(0) / 16777215.0):
        values = values.clip(0, 1).astype(np.float32)
        out[pos:pos + values.size] = values
        pos += values.size
    special = np.array([0.0, 1.0, np.nextafter(np.float32(1), np.float32(0)), np.float32(0.5), np.nextafter(np.float32(0.5), np.float32(0)),
                        np.nextafter(np.float32(0.5), np.float32(1)), np.float32(2 ** -24), np.float32(1e-30)], dtype=np.float32)
    out[pos:pos + special.size] = special
    pos += special.size
    # Spread the special rows over the image (rows of the rectangles and the outside).
    return rng.permutation(out).reshape(RT_H, RT_W)


def draw_depth(fmt, depths):
    image = v.vkCreateImage(dev, v.VkImageCreateInfo(imageType=v.VK_IMAGE_TYPE_2D, format=fmt, extent=v.VkExtent3D(RT_W, RT_H, 1), mipLevels=1, arrayLayers=1, samples=v.VK_SAMPLE_COUNT_1_BIT,
                                                     tiling=v.VK_IMAGE_TILING_OPTIMAL, usage=v.VK_IMAGE_USAGE_SAMPLED_BIT | v.VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                                     sharingMode=v.VK_SHARING_MODE_EXCLUSIVE, initialLayout=v.VK_IMAGE_LAYOUT_UNDEFINED), None)
    req = v.vkGetImageMemoryRequirements(dev, image)
    memory = v.vkAllocateMemory(dev, v.VkMemoryAllocateInfo(allocationSize=req.size, memoryTypeIndex=memory_type(req.memoryTypeBits, 0)), None)
    v.vkBindImageMemory(dev, image, memory, 0)

    def view(aspect):
        return v.vkCreateImageView(dev, v.VkImageViewCreateInfo(image=image, viewType=v.VK_IMAGE_VIEW_TYPE_2D, format=fmt, subresourceRange=v.VkImageSubresourceRange(aspectMask=aspect, levelCount=1, layerCount=1)), None)

    views = [view(v.VK_IMAGE_ASPECT_DEPTH_BIT | v.VK_IMAGE_ASPECT_STENCIL_BIT), view(v.VK_IMAGE_ASPECT_DEPTH_BIT), view(v.VK_IMAGE_ASPECT_STENCIL_BIT)]
    attachment = v.VkAttachmentDescription(format=fmt, samples=v.VK_SAMPLE_COUNT_1_BIT, loadOp=v.VK_ATTACHMENT_LOAD_OP_CLEAR, storeOp=v.VK_ATTACHMENT_STORE_OP_STORE,
                                           stencilLoadOp=v.VK_ATTACHMENT_LOAD_OP_CLEAR, stencilStoreOp=v.VK_ATTACHMENT_STORE_OP_STORE,
                                           initialLayout=v.VK_IMAGE_LAYOUT_UNDEFINED, finalLayout=v.VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
    subpass = v.VkSubpassDescription(pipelineBindPoint=v.VK_PIPELINE_BIND_POINT_GRAPHICS, pDepthStencilAttachment=[v.VkAttachmentReference(attachment=0, layout=v.VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL)])
    dependency = v.VkSubpassDependency(srcSubpass=0, dstSubpass=v.VK_SUBPASS_EXTERNAL, srcStageMask=v.VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, dstStageMask=v.VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                       srcAccessMask=v.VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, dstAccessMask=v.VK_ACCESS_SHADER_READ_BIT)
    render_pass = v.vkCreateRenderPass(dev, v.VkRenderPassCreateInfo(attachmentCount=1, pAttachments=[attachment], subpassCount=1, pSubpasses=[subpass], dependencyCount=1, pDependencies=[dependency]), None)
    pipeline = v.vkCreateGraphicsPipelines(dev, None, 1, [v.VkGraphicsPipelineCreateInfo(
        stageCount=2, pStages=[stage_info(v.VK_SHADER_STAGE_VERTEX_BIT, module(temp / "draw.vert.spv")), stage_info(v.VK_SHADER_STAGE_FRAGMENT_BIT, module(temp / "draw.frag.spv"))],
        pVertexInputState=v.VkPipelineVertexInputStateCreateInfo(),
        pInputAssemblyState=v.VkPipelineInputAssemblyStateCreateInfo(topology=v.VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST),
        pViewportState=v.VkPipelineViewportStateCreateInfo(viewportCount=1, pViewports=[v.VkViewport(0.0, 0.0, float(RT_W), float(RT_H), 0.0, 1.0)], scissorCount=1,
                                                           pScissors=[v.VkRect2D(extent=v.VkExtent2D(RT_W, RT_H))]),
        pRasterizationState=v.VkPipelineRasterizationStateCreateInfo(polygonMode=v.VK_POLYGON_MODE_FILL, cullMode=v.VK_CULL_MODE_NONE, lineWidth=1.0),
        pMultisampleState=v.VkPipelineMultisampleStateCreateInfo(rasterizationSamples=v.VK_SAMPLE_COUNT_1_BIT),
        pDepthStencilState=v.VkPipelineDepthStencilStateCreateInfo(depthTestEnable=v.VK_TRUE, depthWriteEnable=v.VK_TRUE, depthCompareOp=v.VK_COMPARE_OP_ALWAYS, stencilTestEnable=v.VK_FALSE),
        layout=draw_layout, renderPass=render_pass, subpass=0, basePipelineIndex=-1)], None)[0]
    framebuffer = v.vkCreateFramebuffer(dev, v.VkFramebufferCreateInfo(renderPass=render_pass, attachmentCount=1, pAttachments=[views[0]], width=RT_W, height=RT_H, layers=1), None)
    source = make_buffer(depths.nbytes)
    source[2][:] = depths.astype(np.float32).tobytes()
    dset = allocate(draw_set_layout)
    v.vkUpdateDescriptorSets(dev, 1, [write_buffer(dset, 0, source[0])], 0, None)

    def record():
        clear = v.VkClearValue(depthStencil=v.VkClearDepthStencilValue(depth=0.25, stencil=STENCIL))
        v.vkCmdBeginRenderPass(cmd, v.VkRenderPassBeginInfo(renderPass=render_pass, framebuffer=framebuffer, renderArea=v.VkRect2D(extent=v.VkExtent2D(RT_W, RT_H)), clearValueCount=1, pClearValues=[clear]), v.VK_SUBPASS_CONTENTS_INLINE)
        v.vkCmdBindPipeline(cmd, v.VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline)
        v.vkCmdBindDescriptorSets(cmd, v.VK_PIPELINE_BIND_POINT_GRAPHICS, draw_layout, 0, 1, [dset], 0, None)
        v.vkCmdPushConstants(cmd, draw_layout, v.VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, v.ffi.new("uint32_t[]", [RT_W]))
        v.vkCmdDraw(cmd, 3, 1, 0, 0)
        v.vkCmdEndRenderPass(cmd)

    submit(record)
    v.vkFreeDescriptorSets(dev, descriptor_pool, 1, [dset])
    return views


def run_dump(views, rect):
    x, y, w, h = rect
    out = make_buffer(w * h * 4)
    dset = allocate(dump_set_layout)
    v.vkUpdateDescriptorSets(dev, 3, [write_image(dset, 0, views[1]), write_image(dset, 1, views[2]), write_buffer(dset, 2, out[0])], 0, None)

    def record():
        v.vkCmdBindPipeline(cmd, v.VK_PIPELINE_BIND_POINT_COMPUTE, dump_pipeline)
        v.vkCmdBindDescriptorSets(cmd, v.VK_PIPELINE_BIND_POINT_COMPUTE, dump_layout, 0, 1, [dset], 0, None)
        v.vkCmdPushConstants(cmd, dump_layout, CS, 0, 16, v.ffi.new("int32_t[]", [x, y, w, h]))
        v.vkCmdDispatch(cmd, (w + 7) // 8, (h + 7) // 8, 1)

    submit(record)
    v.vkFreeDescriptorSets(dev, descriptor_pool, 1, [dset])
    return np.frombuffer(bytes(out[2][:]), dtype=np.uint32).reshape(h, w).copy()


def run_load(guest):
    """texture_load_depth_unorm over a whole 1024x1024 k_24_8 texture with endian k8in32, as
    VulkanTextureCache sets it up: tiled, pitch 1024 blocks, scale 1, host pitch 4096 bytes."""
    src = make_buffer(guest.nbytes)
    src[2][:] = guest.tobytes()
    dst = make_buffer(SIZE * SIZE * 4)
    sets = [allocate(buffer_layout), allocate(buffer_layout)]
    v.vkUpdateDescriptorSets(dev, 2, [write_buffer(sets[0], 0, dst[0]), write_buffer(sets[1], 0, src[0])], 0, None)
    # is_tiled_3d_endian_scale, guest_offset, guest_pitch_aligned, guest_z_stride, size_blocks[3],
    # host_offset, host_pitch, height_texels.
    constants = [1 | (2 << 2) | (1 << 4) | (1 << 7), 0, SIZE, 0, SIZE, SIZE, 1, 0, SIZE * 4, SIZE]
    blocks_per_group_x = 1 << (2 + 3)  # kLoadGuestXThreadsPerGroupLog2 + kDepthUnorm's 3

    def record():
        v.vkCmdBindPipeline(cmd, v.VK_PIPELINE_BIND_POINT_COMPUTE, load_pipeline)
        v.vkCmdBindDescriptorSets(cmd, v.VK_PIPELINE_BIND_POINT_COMPUTE, load_layout, 0, 2, sets, 0, None)
        v.vkCmdPushConstants(cmd, load_layout, CS, 0, 40, v.ffi.new("uint32_t[]", constants))
        v.vkCmdDispatch(cmd, (SIZE + blocks_per_group_x - 1) // blocks_per_group_x, (SIZE + 31) // 32, 1)

    submit(record)
    v.vkFreeDescriptorSets(dev, descriptor_pool, 2, sets)
    return np.frombuffer(bytes(dst[2][:]), dtype=np.uint32).reshape(SIZE, SIZE).copy()


def run_lease(views, rect, bias):
    x, y, w, h = rect
    out = make_buffer(w * h * 4)
    sets = [allocate(lease_depth_layout), allocate(buffer_layout)]
    v.vkUpdateDescriptorSets(dev, 3, [write_image(sets[0], 0, views[1]), write_image(sets[0], 1, views[2]), write_buffer(sets[1], 0, out[0])], 0, None)

    def record():
        v.vkCmdBindPipeline(cmd, v.VK_PIPELINE_BIND_POINT_COMPUTE, lease_pipeline)
        v.vkCmdBindDescriptorSets(cmd, v.VK_PIPELINE_BIND_POINT_COMPUTE, lease_layout, 0, 2, sets, 0, None)
        v.vkCmdPushConstants(cmd, lease_layout, CS, 0, 32, v.ffi.new("int32_t[]", [x, y, w, h, bias, 0, 0, 0]))
        v.vkCmdDispatch(cmd, (w + 7) // 8, (h + 7) // 8, 1)

    submit(record)
    v.vkFreeDescriptorSets(dev, descriptor_pool, 2, sets)
    return np.frombuffer(bytes(out[2][:]), dtype=np.uint32).reshape(h, w).copy()


def run_lease_storage(views, rect, texel_origin, bias):
    """kLeaseStorageShader into a 1024x1024 R32_SFLOAT storage image at the texels, read back."""
    x, y, w, h = rect
    tx, ty = texel_origin
    image = v.vkCreateImage(dev, v.VkImageCreateInfo(imageType=v.VK_IMAGE_TYPE_2D, format=v.VK_FORMAT_R32_SFLOAT, extent=v.VkExtent3D(SIZE, SIZE, 1), mipLevels=1, arrayLayers=1,
                                                     samples=v.VK_SAMPLE_COUNT_1_BIT, tiling=v.VK_IMAGE_TILING_OPTIMAL,
                                                     usage=v.VK_IMAGE_USAGE_STORAGE_BIT | v.VK_IMAGE_USAGE_TRANSFER_SRC_BIT | v.VK_IMAGE_USAGE_TRANSFER_DST_BIT | v.VK_IMAGE_USAGE_SAMPLED_BIT,
                                                     sharingMode=v.VK_SHARING_MODE_EXCLUSIVE, initialLayout=v.VK_IMAGE_LAYOUT_UNDEFINED), None)
    req = v.vkGetImageMemoryRequirements(dev, image)
    memory = v.vkAllocateMemory(dev, v.VkMemoryAllocateInfo(allocationSize=req.size, memoryTypeIndex=memory_type(req.memoryTypeBits, 0)), None)
    v.vkBindImageMemory(dev, image, memory, 0)
    view = v.vkCreateImageView(dev, v.VkImageViewCreateInfo(image=image, viewType=v.VK_IMAGE_VIEW_TYPE_2D, format=v.VK_FORMAT_R32_SFLOAT,
                                                            subresourceRange=v.VkImageSubresourceRange(aspectMask=v.VK_IMAGE_ASPECT_COLOR_BIT, levelCount=1, layerCount=1)), None)
    out = make_buffer(w * h * 4)
    sets = [allocate(lease_depth_layout), allocate(storage_image_layout)]
    v.vkUpdateDescriptorSets(dev, 3, [write_image(sets[0], 0, views[1]), write_image(sets[0], 1, views[2]),
                                      v.VkWriteDescriptorSet(dstSet=sets[1], dstBinding=0, descriptorCount=1, descriptorType=v.VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                                             pImageInfo=[v.VkDescriptorImageInfo(imageView=view, imageLayout=v.VK_IMAGE_LAYOUT_GENERAL)])], 0, None)
    color = v.VkImageSubresourceRange(aspectMask=v.VK_IMAGE_ASPECT_COLOR_BIT, levelCount=1, layerCount=1)

    def record():
        v.vkCmdPipelineBarrier(cmd, v.VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, v.VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, None, 0, None, 1, [v.VkImageMemoryBarrier(
            srcAccessMask=0, dstAccessMask=v.VK_ACCESS_SHADER_WRITE_BIT, oldLayout=v.VK_IMAGE_LAYOUT_UNDEFINED, newLayout=v.VK_IMAGE_LAYOUT_GENERAL,
            srcQueueFamilyIndex=v.VK_QUEUE_FAMILY_IGNORED, dstQueueFamilyIndex=v.VK_QUEUE_FAMILY_IGNORED, image=image, subresourceRange=color)])
        v.vkCmdBindPipeline(cmd, v.VK_PIPELINE_BIND_POINT_COMPUTE, storage_pipeline)
        v.vkCmdBindDescriptorSets(cmd, v.VK_PIPELINE_BIND_POINT_COMPUTE, storage_layout, 0, 2, sets, 0, None)
        v.vkCmdPushConstants(cmd, storage_layout, CS, 0, 32, v.ffi.new("int32_t[]", [x, y, w, h, bias, tx, ty, 0]))
        v.vkCmdDispatch(cmd, (w + 7) // 8, (h + 7) // 8, 1)
        v.vkCmdPipelineBarrier(cmd, v.VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, v.VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, None, 0, None, 1, [v.VkImageMemoryBarrier(
            srcAccessMask=v.VK_ACCESS_SHADER_WRITE_BIT, dstAccessMask=v.VK_ACCESS_TRANSFER_READ_BIT, oldLayout=v.VK_IMAGE_LAYOUT_GENERAL, newLayout=v.VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            srcQueueFamilyIndex=v.VK_QUEUE_FAMILY_IGNORED, dstQueueFamilyIndex=v.VK_QUEUE_FAMILY_IGNORED, image=image, subresourceRange=color)])
        v.vkCmdCopyImageToBuffer(cmd, image, v.VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, out[0], 1, [v.VkBufferImageCopy(
            bufferOffset=0, bufferRowLength=w, bufferImageHeight=h, imageSubresource=v.VkImageSubresourceLayers(aspectMask=v.VK_IMAGE_ASPECT_COLOR_BIT, mipLevel=0, baseArrayLayer=0, layerCount=1),
            imageOffset=v.VkOffset3D(tx, ty, 0), imageExtent=v.VkExtent3D(w, h, 1))])

    submit(record)
    v.vkFreeDescriptorSets(dev, descriptor_pool, 2, sets)
    data = np.frombuffer(bytes(out[2][:]), dtype=np.uint32).reshape(h, w).copy()
    v.vkDestroyImageView(dev, view, None)
    v.vkDestroyImage(dev, image, None)
    v.vkFreeMemory(dev, memory, None)
    return data


def run_write_back(texels, guest, runs):
    """kWriteBackShader: the 1024x1024 R32_SFLOAT texture `texels` (as the lease left it), sampled
    through a 2D array view as WriteBackHolder binds it, into a copy of `guest` (its words from the
    texture's base) for the byte runs `runs`, endian k8in32; the memory after it."""
    image = v.vkCreateImage(dev, v.VkImageCreateInfo(imageType=v.VK_IMAGE_TYPE_2D, format=v.VK_FORMAT_R32_SFLOAT, extent=v.VkExtent3D(SIZE, SIZE, 1), mipLevels=1, arrayLayers=1,
                                                     samples=v.VK_SAMPLE_COUNT_1_BIT, tiling=v.VK_IMAGE_TILING_OPTIMAL, usage=v.VK_IMAGE_USAGE_SAMPLED_BIT | v.VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                                     sharingMode=v.VK_SHARING_MODE_EXCLUSIVE, initialLayout=v.VK_IMAGE_LAYOUT_UNDEFINED), None)
    req = v.vkGetImageMemoryRequirements(dev, image)
    memory = v.vkAllocateMemory(dev, v.VkMemoryAllocateInfo(allocationSize=req.size, memoryTypeIndex=memory_type(req.memoryTypeBits, 0)), None)
    v.vkBindImageMemory(dev, image, memory, 0)
    color = v.VkImageSubresourceRange(aspectMask=v.VK_IMAGE_ASPECT_COLOR_BIT, levelCount=1, layerCount=1)
    view = v.vkCreateImageView(dev, v.VkImageViewCreateInfo(image=image, viewType=v.VK_IMAGE_VIEW_TYPE_2D_ARRAY, format=v.VK_FORMAT_R32_SFLOAT, subresourceRange=color), None)
    upload = make_buffer(SIZE * SIZE * 4)
    upload[2][:] = texels.astype(np.uint32).tobytes()
    upload_buffer = v.vkCreateBuffer(dev, v.VkBufferCreateInfo(size=SIZE * SIZE * 4, usage=v.VK_BUFFER_USAGE_TRANSFER_SRC_BIT, sharingMode=v.VK_SHARING_MODE_EXCLUSIVE), None)
    v.vkBindBufferMemory(dev, upload_buffer, upload[1], 0)
    out = make_buffer(guest.nbytes)
    out[2][:] = guest.tobytes()
    dset = allocate(write_back_set_layout)
    v.vkUpdateDescriptorSets(dev, 2, [write_image(dset, 0, view), write_buffer(dset, 1, out[0])], 0, None)

    def record():
        v.vkCmdPipelineBarrier(cmd, v.VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, v.VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, None, 0, None, 1, [v.VkImageMemoryBarrier(
            srcAccessMask=0, dstAccessMask=v.VK_ACCESS_TRANSFER_WRITE_BIT, oldLayout=v.VK_IMAGE_LAYOUT_UNDEFINED, newLayout=v.VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            srcQueueFamilyIndex=v.VK_QUEUE_FAMILY_IGNORED, dstQueueFamilyIndex=v.VK_QUEUE_FAMILY_IGNORED, image=image, subresourceRange=color)])
        v.vkCmdCopyBufferToImage(cmd, upload_buffer, image, v.VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, [v.VkBufferImageCopy(
            bufferOffset=0, bufferRowLength=SIZE, bufferImageHeight=SIZE, imageSubresource=v.VkImageSubresourceLayers(aspectMask=v.VK_IMAGE_ASPECT_COLOR_BIT, mipLevel=0, baseArrayLayer=0, layerCount=1),
            imageOffset=v.VkOffset3D(0, 0, 0), imageExtent=v.VkExtent3D(SIZE, SIZE, 1))])
        v.vkCmdPipelineBarrier(cmd, v.VK_PIPELINE_STAGE_TRANSFER_BIT, v.VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, None, 0, None, 1, [v.VkImageMemoryBarrier(
            srcAccessMask=v.VK_ACCESS_TRANSFER_WRITE_BIT, dstAccessMask=v.VK_ACCESS_SHADER_READ_BIT, oldLayout=v.VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, newLayout=v.VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            srcQueueFamilyIndex=v.VK_QUEUE_FAMILY_IGNORED, dstQueueFamilyIndex=v.VK_QUEUE_FAMILY_IGNORED, image=image, subresourceRange=color)])
        v.vkCmdBindPipeline(cmd, v.VK_PIPELINE_BIND_POINT_COMPUTE, write_back_pipeline)
        v.vkCmdBindDescriptorSets(cmd, v.VK_PIPELINE_BIND_POINT_COMPUTE, write_back_layout, 0, 1, [dset], 0, None)
        for first, end in runs:
            v.vkCmdPushConstants(cmd, write_back_layout, CS, 0, 32, v.ffi.new("uint32_t[]", [SIZE, SIZE, SIZE, 2, 0, first, end, 0]))
            v.vkCmdDispatch(cmd, (SIZE + 7) // 8, (SIZE + 7) // 8, 1)

    submit(record)
    v.vkFreeDescriptorSets(dev, descriptor_pool, 1, [dset])
    data = np.frombuffer(bytes(out[2][:]), dtype=np.uint32).copy()
    v.vkDestroyImageView(dev, view, None)
    v.vkDestroyImage(dev, image, None)
    v.vkFreeMemory(dev, memory, None)
    v.vkDestroyBuffer(dev, upload_buffer, None)
    return data


# The rectangles: (texel x, y, width, height) in the texture; the render target pixel is
# RT_ORIGIN + the texel (the resolve copies pixel (x, y) to texel (x, y) of the destination).
RECTS = [("car cascade 1024x1024", (0, 0, 1024, 1024)), ("atlas quadrant (512, 512) 512x512", (512, 512, 512, 512)), ("near cascade 520x520", (0, 0, 520, 520))]
bias = 2 if args.control == "depth+2" else 0
depths = depth_values()
failures = 0
seen = 0
compares = 0
for fmt_name, fmt in FORMATS:
    views = draw_depth(fmt, depths)
    for rect_name, (tx, ty, w, h) in RECTS:
        source = (RT_ORIGIN[0] + tx, RT_ORIGIN[1] + ty, w, h)
        words = run_dump(views, source)
        # The copy: each word byte-swapped (k8in32) and put at its tiled place; the rest of the
        # texture's memory is a pattern the comparison never reads.
        guest = np.full(SIZE * SIZE, 0xDEADBEEF, dtype=np.uint32)
        yy, xx = np.mgrid[ty:ty + h, tx:tx + w]
        offsets = tiled_offset_2d(xx.astype(np.int64), yy.astype(np.int64), SIZE, 2) >> 2
        guest[offsets.ravel()] = words.ravel().byteswap()
        stock = run_load(guest)[ty:ty + h, tx:tx + w]
        # The stock texels against the CPU's formula, as a check of the test itself.
        d = (words >> 8).astype(np.uint64)
        cpu = ((d + (d >> 23)).astype(np.float32) * np.float32(2.0 ** -24)).view(np.uint32)
        cpu_differ = int(np.count_nonzero(cpu != stock))
        if cpu_differ:
            failures += 1
        for way in ("copy", "storage"):
            lease = run_lease(views, source, bias) if way == "copy" else run_lease_storage(views, source, (tx, ty), bias)
            differ = int(np.count_nonzero(stock != lease))
            compares += 1
            status = "exact" if differ == 0 else "%d of %d texels differ" % (differ, w * h)
            print("%-19s %-34s %-7s lease vs stock: %s; stock vs the CPU formula: %d differ; distinct texels %d" % (
                fmt_name, rect_name, way, status, cpu_differ, len(np.unique(stock))), flush=True)
            if differ:
                i = int(np.flatnonzero(stock != lease)[0])
                print("    first: texel (%d, %d) lease %08X stock %08X" % (tx + i % w, ty + i // w, lease.ravel()[i], stock.ravel()[i]), flush=True)
                seen += 1
                if not args.control:
                    failures += 1
            if way == "storage" and (tx, ty, w, h) == (0, 0, SIZE, SIZE):
                # The write-back after a CPU write of [+0x58000, +0xD8000) (the map screen's 512 KB
                # texture): stock's memory has the CPU's bytes there and the resolve's elsewhere;
                # the lease's has the CPU's bytes there and zeros elsewhere (the poison), and the
                # write-back fills the pages the CPU did not write from the lease's texels.
                hole = slice(0x58000 // 4, 0xD8000 // 4)
                cpu_bytes = np.arange(hole.stop - hole.start, dtype=np.uint32) * np.uint32(0x9E3779B1)
                stock_memory = guest.copy()
                stock_memory[hole] = cpu_bytes
                leased_memory = np.zeros(SIZE * SIZE, dtype=np.uint32)
                leased_memory[hole] = cpu_bytes
                written = run_write_back(lease, leased_memory, [(0, 0x58000), (0xD8000, SIZE * SIZE * 4)])
                kept = bool(np.array_equal(written[hole], cpu_bytes))
                after_stock = run_load(stock_memory)
                after_lease = run_load(written)
                differ = int(np.count_nonzero(after_stock != after_lease))
                compares += 1
                status = "exact" if differ == 0 else "%d of %d texels differ" % (differ, SIZE * SIZE)
                print("%-19s %-34s %-7s write-back after a CPU write, reload vs stock: %s; the CPU's bytes %s" % (
                    fmt_name, rect_name, way, status, "kept" if kept else "CHANGED"), flush=True)
                if not kept:
                    failures += 1
                # The memory itself: the write-back puts the depth in bits 8...31 and 0 in the low
                # (stencil) byte, which stock's dump fills and the load shifts out. So the reload
                # above is exact for the texture; the memory is not stock's in that byte.
                v_stock = stock_memory.byteswap()
                v_written = written.byteswap()
                outside = np.ones(SIZE * SIZE, dtype=bool)
                outside[hole] = False
                depth_differ = int(np.count_nonzero((v_stock[outside] >> 8) != (v_written[outside] >> 8)))
                low_differ = int(np.count_nonzero((v_stock[outside] & 0xFF) != (v_written[outside] & 0xFF)))
                print("%-19s %-34s %-7s write-back, the memory vs stock's (the texture's words outside the CPU's pages): "
                      "depth bits differ in %d of %d words, the low (stencil) byte in %d: exact for the texture, "
                      "not for the memory's low byte" % (fmt_name, rect_name, way, depth_differ, int(outside.sum()), low_differ),
                      flush=True)
                if depth_differ and not args.control:
                    failures += 1
                if differ:
                    seen += 1
                    if not args.control:
                        failures += 1

if args.control:
    if seen == compares and failures == 0:
        print("CONTROL SEEN: depth+2 differs in every one of the %d compares" % compares)
        sys.exit(0)
    print("CONTROL NOT SEEN: depth+2 differs in %d of %d compares" % (seen, compares))
    sys.exit(1)
if failures:
    print("FAIL: %d of %d compares" % (failures, compares))
    sys.exit(1)
print("PASS: %d compares, every texel's 32 bits equal (%s)" % (compares, ", ".join(n for n, _ in FORMATS)))
