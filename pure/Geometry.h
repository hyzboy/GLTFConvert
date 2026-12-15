#pragma once

#include <string>
#include <vector>
#include <optional>
#include <cstddef>
#include <glm/glm.hpp>

#include "common/PrimitiveType.h"
#include "pure/BoundsIndex.h"
#include "math/BoundingVolumes.h"
#include "common/GeometryAttribute.h"
#include "pure/GeometryIndicesMeta.h"
#include "pure/Meshlet.h"

namespace pure
{
    struct SkinStream
    {
        uint32_t vertex_count = 0;
        uint32_t joints_per_vertex = 4;
        std::vector<uint16_t> joints;   // vertex_count * 4
        std::vector<float> weights;     // vertex_count * 4 (normalized)
    };

    struct MorphTargetDeltas
    {
        bool has_position = false;
        bool has_normal = false;
        bool has_tangent = false;
        float weight = 0.0f;
        std::vector<float> positions;
        std::vector<float> normals;
        std::vector<float> tangents;
    };

    struct Geometry
    {
        PrimitiveType                           primitiveType   =PrimitiveType::Triangles;

        std::vector<GeometryAttribute>          attributes;                                         // vertex attributes

        BoundingVolumes                         bounding_volume;

        std::optional<std::vector<std::byte>>   indicesData;                                        // raw index buffer if present
        std::optional<GeometryIndicesMeta>      indices;                                            // metadata for indices

        std::optional<std::vector<glm::vec3>>   positions;                                          // Optional decoded POSITION data (local space, stored as float precision)

        std::optional<MeshletData>              meshlets;                                           // Optional meshlet data

        std::optional<int32_t>                  material;                                           // index into Model::materials

        std::optional<SkinStream>               skin;                                               // optional skinning stream
        std::vector<MorphTargetDeltas>          morph_targets;                                      // optional morph targets
        std::vector<float>                      morph_weights;                                      // default weights
    };

    struct GeometryExportOptions
    {
        bool dgf_enabled = false;
        int dgf_target_bits = 12;
    };

    bool SaveGeometry(Geometry &geometry,const std::string &filename,
                      const GeometryExportOptions &options = GeometryExportOptions{});
} // namespace pure
