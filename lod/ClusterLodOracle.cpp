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
            const pure::MeshletBounds* bounds = nullptr;   // 可空：仅用于恢复父归属
        };

        bool BindDag(const pure::MeshletData& md, DagRef& d, std::string& error)
        {
            d.cluster_count = static_cast<uint32_t>(md.lod_clusters.size());
            d.group_count = static_cast<uint32_t>(md.lod_groups.size());
            d.member_total = static_cast<uint32_t>(md.lod_members.size());
            d.clusters = md.lod_clusters.data();
            d.groups = md.lod_groups.data();
            d.members = md.lod_members.data();
            d.bounds = md.bounds.empty() ? nullptr : md.bounds.data();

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

        void CountCoverage(const DagRef& d, const Consumers& cs, const std::vector<uint8_t>& selected,
            const std::vector<uint32_t>& order, ClusterLodCut& cut)
        {
            // 精确到 cluster 的覆盖计数：cov(c) = (selected(c) ? 1 : 0) + cov(parent(c))，
            // 即「从 c 到根这条链上被选中的 cluster 个数」。合法切面要求每个 leaf 恰好为 1：
            // 0 = 空洞（没人细化到它），≥2 = 重复（同时选中了它和它的某个祖先）。
            // 文件里没有 parent 字段（每个 cluster 只有一个更粗的父母），用
            // 「refined(x)==owner(c) 且 x 的包围球包含 c 的球心」恢复；
            // order 由粗到细，处理 c 时其父母一定已算好。
            std::vector<uint64_t> cov(d.cluster_count, 0u);
            uint64_t multi = 0u;
            uint64_t none = 0u;
            for (uint32_t gi = 0; gi < order.size(); ++gi)
            {
                const uint32_t g = order[gi];
                const pure::ClusterGroupRecord& gg = d.groups[g];
                if (IsTerminal(gg))
                {
                    // 顶层：无父母，选中即覆盖一次
                    for (uint32_t k = 0; k < gg.member_count; ++k)
                    {
                        const uint32_t c = d.members[gg.member_offset + k];
                        cov[c] = selected[c] ? 1u : 0u;
                    }
                    continue;
                }
                for (uint32_t k = 0; k < gg.member_count; ++k)
                {
                    const uint32_t c = d.members[gg.member_offset + k];
                    uint64_t best = 0u;
                    int hits = 0;
                    double best_dist = 0.0;
                    for (uint32_t q = cs.offsets[g]; q < cs.offsets[g + 1]; ++q)
                    {
                        const uint32_t x = cs.list[q];
                        double contain = -1.0;
                        if (d.bounds != nullptr)
                        {
                            const pure::MeshletBounds& bx = d.bounds[d.clusters[x].bounds_index];
                            const pure::MeshletBounds& bc = d.bounds[d.clusters[c].bounds_index];
                            const double dx = double(bc.center[0]) - bx.center[0];
                            const double dy = double(bc.center[1]) - bx.center[1];
                            const double dz = double(bc.center[2]) - bx.center[2];
                            const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
                            const double tol = double(bx.radius) + 1e-3 * (double(bx.radius) + 1.0);
                            if (dist > tol)
                                continue;
                            contain = dist;
                        }
                        ++hits;
                        if (hits == 1 || contain < best_dist)
                        {
                            best_dist = contain;
                            best = cov[x];
                        }
                        else if (cov[x] > best)
                        {
                            best = cov[x];   // 父归属不确定时取偏大值，宁可报重复不误报空洞
                        }
                    }
                    if (hits == 0)
                    {
                        // 无包围球或无父可判：退化为「任一父」，计入歧义但不直接判错
                        ++none;
                        for (uint32_t q = cs.offsets[g]; q < cs.offsets[g + 1]; ++q)
                            best = std::max<uint64_t>(best, cov[cs.list[q]]);
                    }
                    else if (hits > 1)
                    {
                        ++multi;
                    }
                    cov[c] = (selected[c] ? 1u : 0u) + best;
                }
            }

            cut.ambiguous_parents = multi;
            cut.parentless = none;
            for (uint32_t li = 0; li < d.cluster_count; ++li)
            {
                const pure::ClusterRecord& c = d.clusters[li];
                if (!IsLeaf(c))
                    continue;
                ++cut.leaf_count;
                const uint64_t cnt = cov[li];
                if (cnt >= 2u)
                {
                    ++cut.duplicate_leaves;
                    if (cut.first_violation.empty())
                    {
                        std::ostringstream os;
                        os << "重复：leaf cluster " << li << "（group " << c.owner_group
                           << "）被 " << cnt << " 个选中 cluster 覆盖";
                        cut.first_violation = os.str();
                    }
                }
                else if (cnt == 0u)
                {
                    ++cut.hole_leaves;
                    if (cut.first_violation.empty())
                    {
                        std::ostringstream os;
                        os << "空洞：leaf cluster " << li << "（group " << c.owner_group
                           << "）无任何选中 cluster 覆盖";
                        cut.first_violation = os.str();
                    }
                }
            }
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
            if (!std::isfinite(eye[k]))
                return false;
        }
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
            double dx = double(grp.center[0]) * s - double(cam.eye[0]);
            double dy = double(grp.center[1]) * s - double(cam.eye[1]);
            double dz = double(grp.center[2]) * s - double(cam.eye[2]);
            const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);

            // 相机在误差球内 / 球穿越近裁剪面：保守细化（design §8.1）
            if (dist <= r_world + double(cam.near_plane))
            {
                needs_finer[g] = 1u;
                continue;
            }

            const double e_world = double(grp.error) * s;
            const double pixel = cam.ortho
                ? e_world * px
                : e_world * px / (dist - r_world);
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
        // 覆盖累加需要「细 → 粗」的反向依赖：S[g] 依赖更粗组的 S，故按 depth 降序处理
        BuildDepthOrder(d, order);
        CountCoverage(d, cs, selected, order, cut);

        cut.valid = (cut.hole_leaves == 0u && cut.duplicate_leaves == 0u);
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
           << " amb=" << coarsest.ambiguous_parents << " nop=" << coarsest.parentless
           << " budget=" << (report.budget_matches ? "ok" : "skip")
           << " mode=" << (error_auto ? "auto" : "explicit");
        if (!coarsest.first_violation.empty())
            os << " note=" << coarsest.first_violation;
        report.text = os.str();
        report.monotone_ok = true;
        return true;
    }
} // namespace lod
