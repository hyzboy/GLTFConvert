#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "pure/ClusterLod.h"
#include "pure/Meshlet.h"

// CPU 全扫描 cut oracle（doc/meshlet-lod-design-and-implementation-plan.md 第 8.1/8.2 节，
// doc/meshlet-lod-build-contract.md 第 6 节规则 17/18/19）。
//
// 它是阶段 D GPU 选择的正确性基准：不依赖任何剔除/上传路径，纯数组扫描，
// 并且**验证** cut 的良构性（每个叶子恰好被一个选中 cluster 覆盖），而不是假设
// §8.2 的公式对任意 needs_finer 赋值都成立。
//
// 选择规则（唯一权威形式）：
//   渲染 x ⟺ needs_finer[owner(x)] ∧ (refined(x) == none ∨ ¬needs_finer[refined(x)])
// needs_finer 的来源可以是统一误差阈值，也可以是逐组误差球的屏幕像素判定；
// 但只有 needs_finer 沿精炼链是「粗侧 true 前缀」（链头 terminal 恒真，一旦出现 false
// 其后所有更细组都必须 false）时，上式才构成无空洞、无重复的 cut。
// ComputeNeedsFinerUniform 天然满足（契约 §6.12 的误差链单调 + terminal 写 FLT_MAX），
// ComputeNeedsFinerCamera 不保证（各组距离不同），必须经 MonotoneClosure 闭合。
namespace lod
{
    // 逐组阈值来源之一：屏幕像素判定所需的最小相机信息。
    // 世界换算按「几何局部 → 世界」的一致缩放 s（含剪切时应传 |mat3| 的范数上界）。
    struct ClusterLodOracleCamera
    {
        float eye[3] = { 0.f, 0.f, 0.f };
        float scale = 1.f;            // s：局部误差球 → 世界误差球的缩放
        float proj11 = 1.f;           // projection[1][1]（内部取绝对值）
        float viewport_height = 1080.f;
        float near_plane = 0.1f;
        float pixel_threshold = 1.f;  // 目标像素误差
        bool ortho = false;           // 正交：去掉距离分母

        bool IsValid() const;         // 有限、正数、非退化
    };

    struct ClusterLodCut
    {
        bool valid = false;                // hole_leaves == 0 && duplicate_leaves == 0
        std::vector<uint8_t> needs_finer;  // 每组 1 字节（输入副本）
        std::vector<uint32_t> selected;    // 选中 cluster 下标，升序
        uint64_t tri_selected = 0;         // 选中集三角形总数
        uint64_t tri_leaf = 0;             // 全部叶子三角形总数（覆盖上限）
        uint64_t tri_lowest = 0;           // 全部 terminal 组成员三角形总数（覆盖下限）
        uint64_t leaf_count = 0;           // 参与覆盖校验的叶子数
        uint64_t hole_leaves = 0;          // 无任何选中项覆盖的叶子数
        uint64_t duplicate_leaves = 0;     // 被 2 个以上选中项覆盖的叶子数
        uint64_t closure_flips = 0;        // MonotoneClosure 置真的组数（诊断用）
        uint64_t double_removals = 0;      // 同一成员被两次替代移除（重复表示）
        uint64_t double_additions = 0;     // 同一粗 cluster 被两次加入活动集（重复表示）
        uint64_t substitute_mismatches = 0;// 合法替代活动集与逐 cluster 选择规则不一致的 cluster 数
        std::string first_violation;       // 首个违规的可读描述（空 = 无违规）
    };

    // needs_finer[g] = terminal(g) ∨ groups[g].error > threshold。
    // threshold 必须 < FLT_MAX；terminal 组恒真（否则 DAG 顶部出现空洞）。
    bool ComputeNeedsFinerUniform(const pure::MeshletData& md, float threshold,
        std::vector<uint8_t>& needs_finer, std::string& error);

    // design §8.1 公式：pixel ≈ error*s*|proj11|*viewport_h / (2*d)，
    // d = max(dist(center*s, eye) - radius*s, near)；正交去掉距离分母。
    // 相机在误差球内或球穿越近裁剪面时保守置真。结果**不保证单调**，
    // 需 MonotoneClosure 后才可用于良构 cut。相机无效时返回 false。
    bool ComputeNeedsFinerCamera(const pure::MeshletData& md, const ClusterLodOracleCamera& cam,
        std::vector<uint8_t>& needs_finer, std::string& error);

    // 向粗侧闭合：若 needs_finer[g] 为真，则「生产自 g 的更粗 cluster 所在组」也置真，
    // 使 needs_finer 成为精炼链上的「粗侧 true 前缀」。按 depth 升序（细→粗）单趟覆盖整条链。
    // 方向是保守的：只会强制细化，绝不粗化，因此不会制造空洞。返回被置真的组数（0 = 已单调）。
    uint64_t MonotoneClosure(const pure::MeshletData& md, std::vector<uint8_t>& needs_finer);

    // 按 §8.2 规则求 cut 并做每叶子「恰好一次」覆盖校验（全量扫描，O(clusters + members)）。
    // 不修改 needs_finer。cut.valid 由 hole_leaves == 0 && duplicate_leaves == 0 决定。
    bool SelectCut(const pure::MeshletData& md, const std::vector<uint8_t>& needs_finer,
        ClusterLodCut& cut, std::string& error);

    // 统一阈值便捷入口（内部 = Uniform + SelectCut）。
    bool CutAtThreshold(const pure::MeshletData& md, float threshold, ClusterLodCut& cut,
        std::string& error);

    // 相机入口（内部 = Camera + MonotoneClosure + SelectCut）。
    // 同时把「未闭合时的原始违规数」写进 cut 的 first_violation 之前的诊断串。
    bool CutAtCamera(const pure::MeshletData& md, const ClusterLodOracleCamera& cam,
        ClusterLodCut& cut, std::string& error);

    struct ClusterLodOracleReport
    {
        uint32_t thresholds = 0;      // 实际扫描的阈值个数
        uint64_t max_selected = 0;    // 各阈值下选中 cluster 数上限
        bool lowest_matches = false;  // threshold = error_used 时 tri_selected == tri_lowest（§6.19）
        bool budget_matches = false;  // threshold = error_used 时 tri_selected == 统计 tri_budget
        bool monotone_ok = true;      // 统一阈值扫描无空洞/重复
        std::string text;             // 单行摘要，追加到构建报告
    };

    // 构建后自检：对 {0, 各 depth_err 边界, error_used} 全量扫描，校验 §6.17/6.19/6.20，
    // 并与构建统计对拍（expect_tri_budget：以 error_used 为阈值时 tri_selected 必须等于它；0 = 跳过）。
    // 额外跑一次相机口径（远观 / 贴脸 / 球内保守）。
    // 任何空洞、重复或不变量不成立都视为缺陷：返回 false 并写入 error。
    bool RunClusterLodOracleSelfCheck(const pure::MeshletData& md,
        const std::vector<float>& depth_err, float error_used, bool error_auto,
        uint64_t expect_tri_budget, ClusterLodOracleReport& report, std::string& error);
} // namespace lod
