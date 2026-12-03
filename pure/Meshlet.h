#pragma once

#include <cstdint>
#include <vector>

#include "pure/ClusterLod.h"

namespace pure
{
#pragma pack(push, 1)
    struct MeshletDescriptor
    {
        uint32_t vertex_offset;    // start offset in global meshlet_vertices (unit: uint32)
        uint32_t triangle_offset;  // start offset in global meshlet_triangles (unit: u8vec3 / 3 bytes)
        uint8_t  vertex_count;     // local unique vertex count (<= 64)
        uint8_t  triangle_count;   // local micro triangle count (<= 124)
        uint16_t reserved16;       // alignment padding / flags
        uint32_t reserved32;       // pad to 16 bytes (matches BDA buffer_reference_align=16)
    };
    static_assert(sizeof(MeshletDescriptor) == 16, "MeshletDescriptor must be 16 bytes");

    struct MeshletBounds
    {
        float center[3];
        float radius;
        float cone_apex[3];
        float cone_axis[3];
        float cone_cutoff;
        int8_t cone_axis_s8[3];
        int8_t cone_cutoff_s8;
    };
    static_assert(sizeof(MeshletBounds) == 48, "MeshletBounds must be 48 bytes (cluster_bounds ABI)");
#pragma pack(pop)

    struct MeshletData
    {
        std::vector<MeshletDescriptor> descriptors;
        std::vector<uint32_t>          vertices;
        std::vector<uint8_t>           triangles;   // 3 bytes per triangle (u8vec3)
        std::vector<MeshletBounds>     bounds;

        // ---- Cluster DAG（Meshlet 分层 LOD）----
        // 未开启 LOD 时由 SynthesizeLeafOnlyDag 合成「每个 cluster 一个 depth-0 terminal group」，
        // 因此以下数组在任何情况下都与 descriptors 一一对应且非空（只要 descriptors 非空）。
        std::vector<ClusterRecord>      lod_clusters; // 与 descriptors 同序同长
        std::vector<ClusterGroupRecord> lod_groups;   // 下标即 group id
        std::vector<uint32_t>           lod_members;  // 展平成员（cluster 下标），group.member_offset 索引
        std::vector<uint32_t>           lod_leaf_ids; // refined_group == -1 的 cluster 下标，升序
    };
} // namespace pure
