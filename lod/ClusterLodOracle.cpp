#include "lod/ClusterLodOracle.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <sstream>

// 实现口径与 doc/meshlet-lod-build-contract.md 第 2/6 节严格一致；
// 任何阈值语义改动都必须同步 contract、GeometryLoader 与 check/verify_meshlets.py。
namespace lod
{
    namespace
    {
        struct DagRef
        {
            uint32_t cluster_count = 0;
            uint32_t group_count = 0;
            const pure::ClusterRecord* clusters = nullptr;
            const pure::ClusterGroupRecord* groups = nullptr;
            const uint32_t* members = nullptr;
            uint32_t member_total = 0;
        };

        bool BindDag(const pure::MeshletData& md, DagRef& d, std::string& error)
        {
            d.cluster_count = static_cast<uint32_t>(md.lod_clusters.size());
            d.group_count = static_cast<uint32_t>(md.lod_groups.size());
            d.member_total = static_cast<uint32_t>(md.lod_members.size());
            d.clusters = md.lod_clusters.data();
            d.groups = md.lod_groups.data();
            d.members = md.lod_members.data();

            if (d.cluster_count == 0 || d.group_count == 0)
            {
                error = "oracle: 空 DAG（未构建 cluster LOD）";
                return false;
            }
            if (md.lod_leaf_ids.empty())
            {
                error = "oracle: cluster_leaf_ids 为空";
                return false;
            }

            for (uint32_t g = 0; g < d.group_count; ++g)
            {
                const uint64_t end = static_cast<uint64_t>(d.groups[g].member_offset) + d.groups[g].member_count;
                if (d.groups[g].member_count == 0 || end > d.member_total)
                {
                    std::ostringstream os;
                    os << "oracle: group " << g << " 成员区间越界";
                    error = os.str();
                    return false;
                }
            }
            for (uint32_t x = 0; x < d.cluster_count; ++x)
            {
                const pure::ClusterRecord& c = d.clusters[x];
                if (c.owner_group >= d.group_count)
                {
                    std::ostringstream os;
                    os << "oracle: cluster " << x << " owner_group 越界";
                    error = os.str();
                    return false;
                }
                if (c.refined_group >= 0 && static_cast<uint32_t>(c.refined_group) >= d.group_count)
                {
                    std::ostringstream os;
                    os << "oracle: cluster " << x << " refined_group 越界";
                    error = os.str();
                    return false;
                }
            }
            return true;
        }

        inline bool IsTerminal(const pure::ClusterGroupRecord& g)
        {
            return (g.flags & pure::kClusterGroupFlagTerminal) != 0;
        }

        inline bool IsLeaf(const pure::ClusterRecord& c)
        {
            return c.refined_group < 0;
        }

        // order[g] 按 depth 降序（粗 → 细）
        void BuildDepthOrder(const DagRef& d, std::vector<uint32_t>& order)
        {
            order.resize(d.group_count);
            for (uint32_t g = 0; g < d.group_count; ++g)
                order[g] = g;
            const pure::ClusterGroupRecord* groups = d.groups;
            std::stable_sort(order.begin(), order.end(),
                [groups](uint32_t a, uint32_t b) { return groups[a].depth > groups[b].depth; });
        }

        struct Consumers
        {
            std::vector<uint32_t> offsets;   // group_count + 1
            std::vector<uint32_t> list;      // cluster 下标
        };

        void BuildConsumers(const DagRef& d, Consumers& cs)
        {
            cs.offsets.assign(d.group_count + 1, 0u);
            for (uint32_t x = 0; x < d.cluster_count; ++x)
            {
                const int32_t p = d.clusters[x].refined_group;
                if (p >= 0)
                    ++cs.offsets[static_cast<uint32_t>(p) + 1];
            }
            for (uint32_t g = 0; g < d.group_count; ++g)
                cs.offsets[g + 1] += cs.offsets[g];
            cs.list.assign(d.cluster_count, 0u);
            std::vector<uint32_t> cursor(cs.offsets.begin(), cs.offsets.end() - 1);
            for (uint32_t x = 0; x < d.cluster_count; ++x)
            {
                const int32_t p = d.clusters[x].refined_group;
                if (p >= 0)
                    cs.list[cursor[static_cast<uint32_t>(p)]++] = x;
            }
        }

        // 合法替代（R1.3）：从完整叶集合出发，按深度由细到粗做原子替代，
        // 不再用包围球猜 cluster 的父。球体只用于可见性与误差投影。
        // order 由粗到细，因此反向遍历即「细 → 粗」。
        void VerifySubstitution(const DagRef& d, const Consumers& cs,
            const std::vector<uint8_t>& needs_finer, const std::vector<uint8_t>& selected,
            const std::vector<uint32_t>& order, ClusterLodCut& cut)
        {
            std::vector<uint8_t> active(d.cluster_count, 0u);
            for (uint32_t x = 0; x < d.cluster_count; ++x)
                if (IsLeaf(d.clusters[x]))
                    active[x] = 1u;

            auto dup_violation = [&cut](const char* what, uint32_t group, uint32_t cluster)
            {
                if (cut.first_violation.empty())
                {
                    std::ostringstream os;
                    os << what << "：group " << group << " / cluster " << cluster;
                    cut.first_violation = os.str();
                }
            };

            for (size_t oi = order.size(); oi-- > 0;)
            {
                const uint32_t g = order[oi];
                const pure::ClusterGroupRecord& gg = d.groups[g];
                const bool fine = needs_finer[g] != 0u;

                // 本组是否整体处于活动表示（全部成员都还在）
                bool all_active = true;
                for (uint32_t k = 0; k < gg.member_count; ++k)
                {
                    if (!active[d.members[gg.member_offset + k]])
                    {
                        all_active = false;
                        break;
                    }
                }
                if (fine)
                    continue;

                // R(g) 为空 = 该组没有更粗替代；把它替换成空集就是整块区域消失（空洞）
                if (cs.offsets[g + 1] == cs.offsets[g])
                {
                    cut.hole_leaves += gg.member_count;
                    if (cut.first_violation.empty())
                    {
                        std::ostringstream os;
                        os << "空洞：group " << g << " 无更粗输出却被要求替代其 "
                           << gg.member_count << " 个成员";
                        cut.first_violation = os.str();
                    }
                    continue;
                }
                if (!all_active)
                    continue;

                // 原子替代：移除 M(g)，加入 R(g)
                for (uint32_t k = 0; k < gg.member_count; ++k)
                    active[d.members[gg.member_offset + k]] = 0u;
                for (uint32_t q = cs.offsets[g]; q < cs.offsets[g + 1]; ++q)
                {
                    const uint32_t x = cs.list[q];
                    if (active[x])
                    {
                        ++cut.double_additions;
                        dup_violation("重复替代（粗 cluster 已活动）", g, x);
                    }
                    active[x] = 1u;
                }
            }

            // 最终活动集必须与逐 cluster 选择规则完全是同一个集合（稳定 ID 比较）
            uint64_t mismatches = 0u;
            uint32_t first_mismatch = UINT32_MAX;
            for (uint32_t x = 0; x < d.cluster_count; ++x)
            {
                if ((active[x] != 0u) != (selected[x] != 0u))
                {
                    if (mismatches == 0u)
                        first_mismatch = x;
                    ++mismatches;
                }
            }
            cut.substitute_mismatches = mismatches;
            if (mismatches != 0u && cut.first_violation.empty())
            {
                std::ostringstream os;
                os << "选择规则与合法替代不一致：有 " << mismatches
                   << " 个 cluster 状态不同（首个 cluster " << first_mismatch << "）";
                cut.first_violation = os.str();
            }

            for (uint32_t li = 0; li < d.cluster_count; ++li)
            {
                const pure::ClusterRecord& c = d.clusters[li];
                if (!IsLeaf(c))
                    continue;
                ++cut.leaf_count;
            }

            // 结构上无法判断的区域（例如粗输出本就不完整）由 R1.4 的几何覆盖回归负责；
            // 这里只报可判定的空洞（把组替换成空集）、重复替代与规则/替代不一致，
            // 不再用"猜父"把不可判定的情况伪装成通过。
            cut.duplicate_leaves = cut.double_removals + cut.double_additions;
        }
    } // namespace

    bool ClusterLodOracleCamera::IsValid() const
    {
        if (!std::isfinite(scale) || scale <= 0.f)
            return false;
        if (!std::isfinite(proj11) || proj11 == 0.f)
            return false;
        if (!std::isfinite(viewport_height) || viewport_height <= 0.f)
            return false;
        if (!std::isfinite(near_plane) || near_plane <= 0.f)
            return false;
        if (!std::isfinite(pixel_threshold) || pixel_threshold < 0.f)
            return false;
        for (int k = 0; k < 3; ++k)
        {
            if (!std::isfinite(eye[k]) || !std::isfinite(forward[k]))
                return false;
        }
        const double length_sq = double(forward[0]) * forward[0] + double(forward[1]) * forward[1]
                               + double(forward[2]) * forward[2];
        if (!std::isfinite(length_sq) || std::fabs(length_sq - 1.0) > 1e-4)
            return false;
        return true;
    }

    bool ComputeNeedsFinerUniform(const pure::MeshletData& md, float threshold,
        std::vector<uint8_t>& needs_finer, std::string& error)
    {
        error.clear();
        DagRef d;
        if (!BindDag(md, d, error))
            return false;
        if (!std::isfinite(threshold) || threshold >= FLT_MAX)
        {
            error = "oracle: 统一阈值必须有限且 < FLT_MAX";
            return false;
        }

        needs_finer.assign(d.group_count, 0u);
        for (uint32_t g = 0; g < d.group_count; ++g)
        {
            const pure::ClusterGroupRecord& grp = d.groups[g];
            needs_finer[g] = (IsTerminal(grp) || grp.error > threshold) ? 1u : 0u;
        }
        return true;
    }

    bool ComputeNeedsFinerCamera(const pure::MeshletData& md, const ClusterLodOracleCamera& cam,
        std::vector<uint8_t>& needs_finer, std::string& error)
    {
        error.clear();
        DagRef d;
        if (!BindDag(md, d, error))
            return false;
        if (!cam.IsValid())
        {
            error = "oracle: 相机参数无效";
            return false;
        }

        const double s = cam.scale;
        const double px = double(std::fabs(cam.proj11)) * double(cam.viewport_height) * 0.5;
        const double thr = double(cam.pixel_threshold);

        needs_finer.assign(d.group_count, 0u);
        for (uint32_t g = 0; g < d.group_count; ++g)
        {
            const pure::ClusterGroupRecord& grp = d.groups[g];
            if (IsTerminal(grp))
            {
                needs_finer[g] = 1u;
                continue;
            }
            if (!std::isfinite(grp.error) || grp.error < 0.f ||
                !std::isfinite(grp.radius) || grp.radius < 0.f ||
                !std::isfinite(grp.center[0]) || !std::isfinite(grp.center[1]) || !std::isfinite(grp.center[2]))
            {
                std::ostringstream os;
                os << "oracle: group " << g << " 误差球字段非有限";
                error = os.str();
                return false;
            }

            const double r_world = double(grp.radius) * s;
            const double e_world = double(grp.error) * s;
            double dx = double(grp.center[0]) * s - double(cam.eye[0]);
            double dy = double(grp.center[1]) * s - double(cam.eye[1]);
            double dz = double(grp.center[2]) * s - double(cam.eye[2]);
            const double forward_length = std::sqrt(double(cam.forward[0]) * cam.forward[0]
                                                  + double(cam.forward[1]) * cam.forward[1]
                                                  + double(cam.forward[2]) * cam.forward[2]);
            const double depth = (dx * cam.forward[0] + dy * cam.forward[1] + dz * cam.forward[2])
                               / forward_length;
            const double guard = 1.9073486328125e-6 * (1.0
                + std::fabs(double(grp.center[0]) * s) + std::fabs(double(grp.center[1]) * s)
                + std::fabs(double(grp.center[2]) * s) + std::fabs(double(cam.eye[0]))
                + std::fabs(double(cam.eye[1])) + std::fabs(double(cam.eye[2]))
                + r_world + double(cam.near_plane));
            const double nearest_depth = depth - r_world;
            const double near_limit = double(cam.near_plane) + guard;
            if (!std::isfinite(depth) || !std::isfinite(r_world)
                || !std::isfinite(e_world) || !std::isfinite(guard)
                || !std::isfinite(nearest_depth) || !std::isfinite(near_limit))
            {
                error = "oracle: 非有限世界空间深度或半径";
                return false;
            }

            if (nearest_depth <= near_limit)
            {
                needs_finer[g] = 1u;
                continue;
            }

            const double pixel = cam.ortho
                ? e_world * px
                : e_world * px / nearest_depth;
            if (!std::isfinite(pixel))
            {
                error = "oracle: 非有限像素误差";
                return false;
            }
            needs_finer[g] = (pixel > thr) ? 1u : 0u;
        }
        return true;
    }

    uint64_t MonotoneClosure(const pure::MeshletData& md, std::vector<uint8_t>& needs_finer)
    {
        DagRef d;
        std::string ignored;
        if (!BindDag(md, d, ignored) || needs_finer.size() != d.group_count)
            return 0u;

        std::vector<uint32_t> order;
        BuildDepthOrder(d, order);
        Consumers cs;
        BuildConsumers(d, cs);

        uint64_t flips = 0u;
        // 合法 cut 要求 needs_finer 沿精炼链是「粗侧 true 前缀」（terminal 恒 true 作链头）。
        // 因此把 true 向更粗方向闭合：g 需要更细 ⇒ 生产自 g 的更粗 cluster 所在组也必须 true。
        // order 是 depth 降序（粗→细），反向遍历即细→粗，一趟即可覆盖整条链。
        for (uint32_t gi = uint32_t(order.size()); gi-- > 0;)
        {
            const uint32_t g = order[gi];
            if (!needs_finer[g])
                continue;
            for (uint32_t k = cs.offsets[g]; k < cs.offsets[g + 1]; ++k)
            {
                const pure::ClusterRecord& c = d.clusters[cs.list[k]];
                uint8_t& nf = needs_finer[c.owner_group];
                if (!nf)
                {
                    nf = 1u;
                    ++flips;
                }
            }
        }
        return flips;
    }

    bool SelectCut(const pure::MeshletData& md, const std::vector<uint8_t>& needs_finer,
        ClusterLodCut& cut, std::string& error)
    {
        error.clear();
        DagRef d;
        if (!BindDag(md, d, error))
            return false;
        if (needs_finer.size() != d.group_count)
        {
            error = "oracle: needs_finer 长度与 group 数不符";
            return false;
        }

        cut = ClusterLodCut{};
        cut.needs_finer = needs_finer;

        std::vector<uint8_t> selected(d.cluster_count, 0u);
        cut.selected.reserve(d.cluster_count);
        for (uint32_t x = 0; x < d.cluster_count; ++x)
        {
            const pure::ClusterRecord& c = d.clusters[x];
            const bool owner_finer = needs_finer[c.owner_group] != 0u;
            const bool producer_finer = (c.refined_group >= 0) &&
                (needs_finer[static_cast<uint32_t>(c.refined_group)] != 0u);
            if (owner_finer && !producer_finer)
            {
                selected[x] = 1u;
                cut.selected.push_back(x);
                cut.tri_selected += c.triangle_count;
            }
            if (IsLeaf(c))
                cut.tri_leaf += c.triangle_count;
            if (IsTerminal(d.groups[c.owner_group]))
                cut.tri_lowest += c.triangle_count;
        }

        Consumers cs;
        BuildConsumers(d, cs);
        std::vector<uint32_t> order;
        // 替代按「细 → 粗」推进：order 是 depth 降序（粗→细），在 VerifySubstitution 内部反向遍历
        BuildDepthOrder(d, order);
        VerifySubstitution(d, cs, needs_finer, selected, order, cut);

        cut.valid = (cut.hole_leaves == 0u && cut.duplicate_leaves == 0u
            && cut.substitute_mismatches == 0u);
        if (!cut.valid && error.empty() && !cut.first_violation.empty())
            error = cut.first_violation;
        return cut.valid;
    }

    bool CutAtThreshold(const pure::MeshletData& md, float threshold, ClusterLodCut& cut,
        std::string& error)
    {
        std::vector<uint8_t> nf;
        if (!ComputeNeedsFinerUniform(md, threshold, nf, error))
            return false;
        return SelectCut(md, nf, cut, error);
    }

    bool CutAtCamera(const pure::MeshletData& md, const ClusterLodOracleCamera& cam,
        ClusterLodCut& cut, std::string& error)
    {
        std::vector<uint8_t> nf;
        if (!ComputeNeedsFinerCamera(md, cam, nf, error))
            return false;

        ClusterLodCut raw;
        std::string raw_error;
        SelectCut(md, nf, raw, raw_error);   // 仅诊断，允许失败

        const uint64_t flips = MonotoneClosure(md, nf);
        if (!SelectCut(md, nf, cut, error))
            return false;
        cut.closure_flips = flips;

        if (raw.hole_leaves + raw.duplicate_leaves > 0)
        {
            std::ostringstream os;
            os << "原始逐组像素判定非单调（空洞 " << raw.hole_leaves << " / 重复 "
               << raw.duplicate_leaves << "），已闭合 " << flips << " 组";
            cut.first_violation = os.str();
        }
        return true;
    }

    bool RunClusterLodOracleSelfCheck(const pure::MeshletData& md,
        const std::vector<float>& depth_err, float error_used, bool error_auto,
        uint64_t expect_tri_budget, ClusterLodOracleReport& report, std::string& error)
    {
        error.clear();
        report = ClusterLodOracleReport{};

        DagRef d;
        if (!BindDag(md, d, error))
            return false;

        // 阈值集合：0、各层误差精确值与 ±0.1% 邻域、error_used
        std::vector<float> thresholds;
        thresholds.push_back(0.f);
        for (size_t i = 0; i < depth_err.size(); ++i)
        {
            const double v = depth_err[i];
            if (!std::isfinite(v) || v <= 0.0 || v >= FLT_MAX)
                continue;
            thresholds.push_back(static_cast<float>(v * 0.999));
            thresholds.push_back(static_cast<float>(v));
            thresholds.push_back(static_cast<float>(v * 1.001));
        }
        if (std::isfinite(error_used) && error_used > 0.f && error_used < FLT_MAX)
            thresholds.push_back(error_used);
        thresholds.push_back(FLT_MAX * 0.5f);
        std::sort(thresholds.begin(), thresholds.end());
        thresholds.erase(std::unique(thresholds.begin(), thresholds.end()), thresholds.end());

        uint64_t prev_tri = 0u;
        bool first = true;
        ClusterLodCut coarsest;          // 最大阈值下的 cut（最粗表示）
        bool have_coarsest = false;
        for (size_t i = 0; i < thresholds.size(); ++i)
        {
            ClusterLodCut cut;
            std::string cerr;
            if (!CutAtThreshold(md, thresholds[i], cut, cerr))
            {
                std::ostringstream os;
                os << "oracle: 阈值 " << thresholds[i] << " 的 cut 非法：" << (cut.first_violation.empty() ? cerr : cut.first_violation);
                error = os.str();
                return false;
            }
            // 统一阈值下天然单调，闭合不应改动任何位
            std::vector<uint8_t> probe = cut.needs_finer;
            const uint64_t flips = MonotoneClosure(md, probe);
            if (flips != 0u)
            {
                std::ostringstream os;
                os << "oracle: 阈值 " << thresholds[i] << " 的 needs_finer 不满足链单调（需闭合 "
                   << flips << " 组），违反 contract §6.12";
                error = os.str();
                return false;
            }
            if (cut.tri_selected < cut.tri_lowest || cut.tri_selected > cut.tri_leaf)
            {
                std::ostringstream os;
                os << "oracle: 阈值 " << thresholds[i] << " 的 tri_selected " << cut.tri_selected
                   << " 不在 [tri_lowest " << cut.tri_lowest << ", tri_leaf " << cut.tri_leaf << "]";
                error = os.str();
                return false;
            }
            if (!first && cut.tri_selected > prev_tri)
            {
                std::ostringstream os;
                os << "oracle: 阈值递增但 tri_selected 从 " << prev_tri << " 升到 "
                   << cut.tri_selected << "，cut 不自洽";
                error = os.str();
                return false;
            }
            prev_tri = cut.tri_selected;
            first = false;
            report.max_selected = std::max<uint64_t>(report.max_selected, cut.selected.size());
            coarsest = cut;
            have_coarsest = true;
        }
        report.thresholds = static_cast<uint32_t>(thresholds.size());

        // §6.19 + 与构建统计对拍：以 error_used 为阈值时 cut 必须落在最粗表示，
        // 且 tri_selected 必须等于 builder 内联扫描得到的 tri_budget（两套独立实现）。
        if (std::isfinite(error_used) && error_used > 0.f && error_used < FLT_MAX && have_coarsest)
        {
            ClusterLodCut cut;
            std::string cerr;
            if (!CutAtThreshold(md, error_used, cut, cerr))
            {
                std::ostringstream os;
                os << "oracle: error_used 阈值 cut 非法：" << cerr;
                error = os.str();
                return false;
            }
            report.lowest_matches = (cut.tri_selected == cut.tri_lowest);
            if (!report.lowest_matches)
            {
                std::ostringstream os;
                os << "oracle: 离线裁剪不一致（§6.19），tri_selected " << cut.tri_selected
                   << " != tri_lowest " << cut.tri_lowest;
                error = os.str();
                return false;
            }
            if (expect_tri_budget != 0u && cut.tri_selected != expect_tri_budget)
            {
                std::ostringstream os;
                os << "oracle: 与构建统计不符，tri_selected " << cut.tri_selected
                   << " != tri_budget " << expect_tri_budget;
                error = os.str();
                return false;
            }
            report.budget_matches = (expect_tri_budget == 0u) || (cut.tri_selected == expect_tri_budget);
        }
        else
        {
            report.lowest_matches = true;   // 无有效阈值可核对
            report.budget_matches = true;
        }

        // 相机口径：远观（应落到最粗）、贴脸（应回到叶子集）、球内（保守细化）
        const double tri_leaf = have_coarsest && coarsest.tri_leaf ? static_cast<double>(coarsest.tri_leaf) : 1.0;
        ClusterLodOracleCamera cam;
        cam.forward[2] = -1.f;
        for (int k = 0; k < 3; ++k)
            cam.eye[k] = 0.f;
        cam.scale = 1.f;
        cam.proj11 = 1.f;
        cam.viewport_height = 1080.f;
        cam.near_plane = 0.01f;

        double rmax = 0.0;
        for (uint32_t g = 0; g < d.group_count; ++g)
        {
            const pure::ClusterGroupRecord& grp = d.groups[g];
            const double cx = grp.center[0], cy = grp.center[1], cz = grp.center[2];
            rmax = std::max(rmax, std::sqrt(cx * cx + cy * cy + cz * cz) + double(grp.radius));
        }
        if (!std::isfinite(rmax) || rmax <= 0.0)
            rmax = 1.0;

        // 远观阈值：取一个足以让所有非 terminal 组都「无需细化」的像素预算
        cam.eye[2] = static_cast<float>(rmax * 100.0);
        cam.pixel_threshold = 1e6f;
        ClusterLodCut far_cut;
        std::string cerr;
        if (!CutAtCamera(md, cam, far_cut, cerr))
        {
            std::ostringstream os;
            os << "oracle: 远距相机 cut 非法：" << cerr;
            error = os.str();
            return false;
        }
        const double far_ratio = double(far_cut.tri_selected) / tri_leaf;

        cam.eye[2] = static_cast<float>(rmax * 0.05);
        cam.pixel_threshold = 1.f;
        ClusterLodCut near_cut;
        if (!CutAtCamera(md, cam, near_cut, cerr))
        {
            std::ostringstream os;
            os << "oracle: 近距相机 cut 非法：" << cerr;
            error = os.str();
            return false;
        }
        const double near_ratio = double(near_cut.tri_selected) / tri_leaf;

        if (near_cut.tri_selected < far_cut.tri_selected)
        {
            std::ostringstream os;
            os << "oracle: 近距视角三角形数少于远距（" << near_cut.tri_selected
               << " < " << far_cut.tri_selected << "），像素换算方向可疑";
            error = os.str();
            return false;
        }

        std::ostringstream os;
        os << "oracle[" << report.thresholds << "thr] sel<=" << report.max_selected
           << " tri_leaf=" << coarsest.tri_leaf << " tri_lowest=" << coarsest.tri_lowest
           << " far=" << int(far_ratio * 1000) << "/1000 near=" << int(near_ratio * 1000)
           << "/1000 flips=" << near_cut.closure_flips
           << " dup=" << (coarsest.double_removals + coarsest.double_additions)
           << " mism=" << coarsest.substitute_mismatches
           << " budget=" << (report.budget_matches ? "ok" : "skip")
           << " mode=" << (error_auto ? "auto" : "explicit");
        if (!coarsest.first_violation.empty())
            os << " note=" << coarsest.first_violation;
        report.text = os.str();
        report.monotone_ok = true;
        return true;
    }
} // namespace lod
