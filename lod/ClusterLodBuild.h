#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "pure/Meshlet.h"

struct GeometryAttribute; // common/GeometryAttribute.h（全局命名空间）
namespace pure { struct SkinStream; }

// Cluster DAG 离线构建（阶段 B）。
// 语义、配置与校验规则冻结于 doc/meshlet-lod-build-contract.md；改动必须同步该文档。
namespace lod
{
    // 构建统计，供报告（contract 第 7 节）与 lod_target_triangles 校验使用。
    struct ClusterLodStats
    {
        uint32_t levels = 0;           // max(group.depth) + 1
        uint32_t clusters = 0;         // 保留的 cluster 总数
        uint32_t leaf_clusters = 0;    // refined_group == -1 的 cluster 数
        uint32_t groups = 0;           // 保留的 group 总数
        uint32_t terminal_groups = 0;  // 无更粗替代（停滞 / 到达误差或深度上限）
        uint32_t dropped_groups = 0;   // 因误差 / 深度上限被丢弃的候选 group 数
        uint32_t dropped_clusters = 0; // 随之丢弃的 cluster 数
        uint32_t dilated_groups = 0;   // 为满足 §6.13 而膨胀误差球的 group 数
        uint32_t locked_vertices = 0;  // 因开放边/非流形边被锁定的源顶点数（R2）
        uint32_t locked_edges = 0;     // 被锁定的源开放/非流形边数（R2 后续的边界链对拍口径）
        uint32_t bchain_groups = 0;    // 参与边界链对拍的非 terminal group 数（contract §6.24）
        uint32_t bchain_missing = 0;   // §6.24 未通过的 (group, 边) 数；仅在告警模式下非 0
        uint32_t degenerate_triangles = 0; // 任两角点同位置的退化三角形数（不参与锁与边链统计）
        uint32_t tri_leaf = 0;         // 叶子层三角形总数（应等于源三角形数）
        uint32_t tri_lowest = 0;       // 最粗 cut（全部 terminal 组）的三角形总数
        uint32_t tri_budget = 0;       // 以 lod_error 为阈值时的 cut 三角形总数（实际渲染开销下限）
        std::vector<float> depth_err;  // depth_err[d] = 第 d 层→第 d+1 层的最大累计误差（terminal 组不计）
        float extent = 0.f;            // 源网格局部 AABB 对角线长，用于解释 lod_error 的量级
        bool error_auto = false;       // lod_error <= 0：离线不裁剪，保留完整 DAG
        float error_used = 0.f;        // 实际生效的 cut 阈值（自动模式下为 FLT_MAX/2 哨兵值）
        float error_max = 0.f;         // 非 terminal group 的最大累计误差
        double error_mean = 0.0;       // 非 terminal group 的平均累计误差
        uint32_t attr_used = 0;        // 参与属性感知简化的属性个数
        uint32_t attr_skipped = 0;     // 被跳过的属性个数（不支持的格式 / 顶点数不符 / 非有限值）
        uint32_t attr_components = 0;  // 解码后的浮点属性分量总数（<= 31，为 protect_mask 位移留安全边界）
        bool target_met = true;        // tri_lowest <= lod_target_triangles
        std::string oracle;            // CPU cut oracle 自检摘要（空 = 未运行）
    };

    // 用 clodBuild 构建完整 DAG（含叶子层），填充 md 的全部数组（descriptors/vertices/triangles/bounds/lod_*）。
    // positions: 每顶点前三个 float 为局部坐标，position_stride 为字节步长（含对齐填充）。
    // indices: triangle_count*3 个 u32（已展开为 Triangles）。
    // attributes 可为空；非空时取 NORMAL*/TANGENT*/TEXCOORD*/COLOR* 解码为交错 float 参与误差度量。
    // 建议传入量化后的导出属性（pure::Geometry::attributes），使误差度量与最终渲染数据一致。
    // skin 可为空；非空时校验 4 骨骼/顶点布局，并将主关节切换或权重突变的蒙皮接缝三角形锁定，
    // 防止简化跨骨骼边界合并导致粗层权重跳变/塌陷。
    // 失败返回 false 并写入 error，md/stats 内容未定义。
    bool BuildClusterDag(const float* positions, uint32_t vertex_count, uint32_t position_stride,
        const uint32_t* indices, uint32_t triangle_count,
        const std::vector<GeometryAttribute>* attributes,
        const pure::ClusterLodParams& params,
        pure::MeshletData& md, ClusterLodStats& stats, std::string& error,
        const pure::SkinStream* skin = nullptr);

    // LOD 关闭时的合成 DAG：每个已有 cluster 自成一个 depth-0 terminal group（行为与旧版一致）。
    // 要求 md.descriptors / md.bounds 已由 meshlet 构建流程填好且同序。
    bool SynthesizeLeafOnlyDag(pure::MeshletData& md, std::string& error);

    // ── 构建报告（contract 第 7 节）────────────────────────────────
    // 每个网格生成一行摘要，由调用方收集；转换流程结束时由 core 打印。
    // 转换器内部的 gltf/ 层没有日志通道（只返回 error 字符串），故用报告中转。
    std::string FormatBuildReport(uint32_t mesh_index, const ClusterLodStats& stats);
} // namespace lod
