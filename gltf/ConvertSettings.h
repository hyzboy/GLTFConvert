#pragma once

#include "common/VertexCompression.h"
#include "pure/ClusterLod.h"

namespace gltf
{
    // Per-conversion import/geometry settings passed explicitly through the pipeline.
    struct ConvertSettings
    {
        pure::NormalExportFormat normal_format = pure::NormalExportFormat::V2UN8;
        bool export_tangent = false;
        bool build_meshlets = true;
        bool with_skin = false;
        bool with_morph = false;
        bool with_skeleton = false;
        bool with_anim = false;
        pure::ClusterLodParams cluster_lod;
    };
} // namespace gltf
