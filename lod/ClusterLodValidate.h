#pragma once

#include <cstdint>
#include <string>

#include "pure/Meshlet.h"

// Cluster DAG 全量校验（doc/meshlet-lod-build-contract.md 第 6 节的 21 条规则）。
// 同一套规则供导出前（B5）与加载后（B6）复用：内存态数组即文件段的逐字段镜像，
// 文件级（magic / 记录宽度 / reserved 清零 / 段长度）检查由各自的读写侧完成。
//
// 误差语义与选择规则见 contract 第 2 节，改动必须同步文档与 inc/hgl/graph/ssbo/ClusterRows.h。
namespace lod
{
    struct ClusterDagValidateOptions
    {
        // §6.15 叶子精确覆盖：源三角形索引（已展开为 Triangles，3×u32）。nullptr = 跳过该规则。
        const uint32_t* source_indices = nullptr;
        uint32_t source_triangle_count = 0;

        // §6.3/§6.4 顶点索引上界（GeometryHeader.vertexCount）。0 = 跳过该检查。
        uint32_t geometry_vertex_count = 0;

        // §6.19 离线裁剪一致性：以该阈值做全量扫描，要求 tri_cut == tri_lowest。<= 0 = 跳过。
        float cut_threshold = 0.f;

        // §6.13 保守包含容差。<= 0 = 自动取 1e-4 * extent（由 cluster bounds 推出）。
        float eps = 0.f;
    };

    // 通过返回 true；失败返回 false 并把首个违规写入 error（含规则编号与下标，便于定位）。
    bool ValidateClusterDag(const pure::MeshletData& md,
        const ClusterDagValidateOptions& opt, std::string& error);
} // namespace lod
