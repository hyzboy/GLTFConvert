#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "pure/ClusterLod.h"

namespace dgf
{
    // 阶段配置（由 GLTFConvertCore 在转换前设置，ExportGeometry 读取）。
    void SetExportOptions(bool enabled, int target_bits);
    bool IsExportEnabled();
    int GetTargetBits();

    struct ClusterBakeResult
    {
        std::vector<uint8_t>  dgf_blocks;        // cluster_count * 128B（叶子前置后的最终 cluster 顺序）
        std::vector<uint32_t> vertex_table;      // DGF 块局部顶点 -> 几何全局顶点下标（连续展平）
        std::vector<uint32_t> vertex_offsets;    // 每个 cluster 在 vertex_table 的起点
        std::vector<uint32_t> triangle_offsets;  // DGF 模式恒 0（保留字段以便与 descriptor 对齐）
        std::vector<uint8_t>  vertex_counts;     // DGF 块头解码顶点数
        std::vector<uint8_t>  triangle_counts;   // DGF 块头解码三角形数
        bool quantization_loss = false;           // true 时调用方可安全回退到 Standard
    };

    // 对叶子前置重排后的 clusters 逐一烘焙 DGF，强制 1 Cluster = 1 个 128B 块。
    // 任一 cluster 被 DGFBaker 拆分、退化三角形导致计数变化或顶点下标越界时返回 false 并填写 err。
    bool BakeClusters(const std::vector<glm::vec3> &positions,
                      const std::vector<uint32_t> &meshlet_vertices,
                      const std::vector<uint8_t> &meshlet_triangles,
                      const std::vector<pure::ClusterRecord> &clusters,
                      int target_bits,
                      ClusterBakeResult &out,
                      std::string &err);
} // namespace dgf
