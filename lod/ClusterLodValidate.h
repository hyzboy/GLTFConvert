#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "pure/Meshlet.h"

// Cluster DAG 全量校验（doc/meshlet-lod-build-contract.md 第 6 节的规则）。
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

    // §6.24 边界链对拍（R2 后续）的统计。
    struct BoundaryChainReport
    {
        uint32_t groups_checked = 0;  // 参与对拍的非 terminal group 数
        uint32_t edges_required = 0;  // 各组成员边链并集的边数（逐组计，同一条边可被多组计入）
        uint32_t edges_missing  = 0;  // 粗表示里缺失的被锁源边总数

        // 首个失败点的定位信息（供诊断输出）
        uint32_t failed_group   = 0xFFFFFFFFu;
        uint32_t failed_edge_a  = 0;  // 规范顶点对（a < b）
        uint32_t failed_edge_b  = 0;
    };

    // §6.24 边界链保持（design §0.4 第 6 条）。
    //
    // 输入 `cluster_edges[c]` = cluster c 的三角形中出现的**被锁源边**，键为
    // `(ca<<32)|cb`（`ca/cb` 是两端点经 position remap 得到的**规范顶点**，`ca < cb`，
    // 升序去重）。判据：每个非 terminal group g 的粗表示 R(g)（`refined_group == g`
    // 的 cluster）必须完整包含其成员 M(g) 里出现过的全部被锁源边。
    //
    // 为什么这样做：源开放边/非流形边的端点全部被 `meshopt_SimplifyVertex_Lock` 锁死，
    // 因此这些边在任意层的简化里都只能**保持**、不能被缩短。若某层粗表示缺少其中一条，
    // 说明链上的中间顶点被合并 ⇒ 细层仍在、粗层跨过它 ⇒ 出现 T-junction / 裂缝。
    //
    // 为什么键用**规范顶点**而不是原始顶点 id：位置完全相同的重复顶点（UV/法线接缝）
    // 在简化里必然合并，它们之间那条退化边消失是正确行为（实测 `Roof_Tower_RoundTiles`
    // 的 (1034,1038) 就是这种同位置对）。用规范顶点做键既能吸收这类合并，又能保持
    // 「不同位置的顶点不得被焊在同一段链上」——因此仍然不是「只比较坐标」。
    //
    // 按 group 而不是按绝对深度对拍：R1.2 的闭包裁剪会合法地整层撤掉一些组，
    // 按深度求并集会产出假红。
    bool VerifyBoundaryChains(const pure::MeshletData& md,
        const std::vector<std::vector<uint64_t>>& cluster_edges,
        BoundaryChainReport& out, std::string& error);
} // namespace lod
