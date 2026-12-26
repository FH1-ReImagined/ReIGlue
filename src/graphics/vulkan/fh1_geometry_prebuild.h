// Device-specific lowering of geometry-stage entries in portable FH1 pipeline lists.
#pragma once

#include <rex/graphics/pipeline/shader/spirv_translator.h>

namespace rex::graphics::vulkan {

// Match PrimitiveProcessor::Process and GetCurrentStateDescription at first draw.
// The list describes the source device, whereas the driver cache key and shader
// translations must describe the active primitive processor's output.
template <typename Description, typename PrimitivePolicy>
bool SpecializePrebuildGeometry(Description& description, const PrimitivePolicy& policy) {
  using Geometry = decltype(description.geometry_shader);
  using Topology = decltype(description.primitive_topology);
  using HostVS = Shader::HostVertexShaderType;
  const Geometry geometry = description.geometry_shader;
  if (geometry == Geometry::kNone) return false;

  SpirvShaderTranslator::Modification vs(description.vertex_shader_modification);
  SpirvShaderTranslator::Modification ps(description.pixel_shader_modification);
  if (description.primitive_restart || static_cast<unsigned>(description.tessellation_mode) ||
      vs.vertex.host_vertex_shader_type != HostVS::kVertex || vs.vertex.tessellation_mode ||
      (!description.pixel_shader_hash && description.pixel_shader_modification)) {
    return false;
  }
  switch (geometry) {
    case Geometry::kQuadList:
      if (description.primitive_topology != Topology::kLineListWithAdjacency ||
          !policy.IsConvertingQuadListsToTriangleLists()) {
        return false;
      }
      // Index conversion emits an ordinary triangle list with the original VS.
      description.primitive_topology = Topology::kTriangleList;
      break;
    case Geometry::kPointList:
    case Geometry::kRectangleList: {
      const bool point = geometry == Geometry::kPointList;
      if (point ? (description.primitive_topology != Topology::kPointList ||
                   !policy.IsExpandingPointSpritesInVS())
                : (description.primitive_topology != Topology::kTriangleList ||
                   !policy.IsExpandingRectangleListsInVS())) {
        return false;
      }
      vs.vertex.host_vertex_shader_type =
          point ? HostVS::kPointListAsTriangleStrip : HostVS::kRectangleListAsTriangleStrip;
      // On a GS host this bit requests a point size. On a VS-expansion host it
      // requests point coordinates if the pixel shader uses parameter generation.
      vs.vertex.output_point_parameters = point && ps.pixel.param_gen_enable;
      // ApplyFh1DirtSeamModification only enables the seam for the ordinary VS.
      vs.vertex.fh1_dirt_seam = 0;
      vs.vertex.fh1_dirt_seam_interpolator = 0;
      ps.pixel.fh1_dirt_seam = 0;
      ps.pixel.fh1_dirt_seam_interpolator = 0;
      description.vertex_shader_modification = vs.value;
      description.pixel_shader_modification = ps.value;
      description.primitive_topology = Topology::kTriangleStrip;
      description.primitive_restart = true;
      break;
    }
    default:
      return false;
  }
  description.geometry_shader = Geometry::kNone;
  return true;
}

}  // namespace rex::graphics::vulkan
