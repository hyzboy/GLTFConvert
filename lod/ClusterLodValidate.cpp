#include "ClusterLodValidate.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cfloat>
#include <sstream>
#include <utility>
#include <vector>

namespace lod
{
    namespace
    {
        struct Reporter
        {
            std::string& err;

            bool Fail(int rule, const std::string& detail) const
            {
                std::ostringstream os;
                os << "[ClusterLOD 6." << rule << "] " << detail;
                err = os.str();
                return false;
            }

            bool FailAt(int rule, const std::string& what, uint64_t index) const
            {
                std::ostringstream os;
                os << "[ClusterLOD 6." << rule << "] " << what << " #" << index;
                err = os.str();
                return false;
            }
        };

        inline bool Terminal(const pure::ClusterGroupRecord& g)
        {
            return (g.flags & pure::kClusterGroupFlagTerminal) != 0u;
        }

        // §6.15 三角形比较键：绕序必须参与比较。
        // 只把 (a,b,c)、(b,c,a)、(c,a,b) 三种「循环旋转」视为同一三角形，
        // 不把反向排列 (a,c,b) 折进来；否则删掉一个正向面再复制它的反向面会被判为"不重不漏"。
        using TriangleKey = std::array<uint32_t, 3>;

        inline TriangleKey MakeTriangleKey(uint32_t a, uint32_t b, uint32_t c)
        {
            const TriangleKey r0{ a, b, c };
            const TriangleKey r1{ b, c, a };
            const TriangleKey r2{ c, a, b };
            const TriangleKey* best = &r0;
            if (r1 < *best)
                best = &r1;
            if (r2 < *best)
                best = &r2;
            return *best;
        }

        inline bool Leaf(const pure::ClusterRecord& c)
        {
            return c.refined_group == pure::kClusterGroupNoneFile;
        }

        inline double SphereDistance(const float a[3], const float b[3])
        {
            const double dx = double(a[0]) - b[0];
            const double dy = double(a[1]) - b[1];
            const double dz = double(a[2]) - b[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        }
    } // namespace

    bool ValidateClusterDag(const pure::MeshletData& md,
        const ClusterDagValidateOptions& opt, std::string& error)
    {
        const Reporter R{ error };

        error.clear();
        const uint32_t cluster_count = static_cast<uint32_t>(md.descriptors.size());
        const uint32_t group_count = static_cast<uint32_t>(md.lod_groups.size());

        // 6.16 空集合法（无 cluster 的 Geometry 不写 cluster 段）
        if (cluster_count == 0)
        {
            if (!md.lod_clusters.empty() || !md.lod_groups.empty() ||
                !md.lod_members.empty() || !md.lod_leaf_ids.empty())
                return R.Fail(16, "无 cluster 却残留 DAG 数组");
            return true;
        }

        // 6.1 数组长度与记录宽度
        if (md.lod_clusters.size() != md.descriptors.size())
            return R.Fail(1, "cluster_meshlets 数量与 meshlet 描述符不一致");
        if (md.bounds.size() != md.descriptors.size())
            return R.Fail(1, "cluster_bounds 数量与 cluster 不一致");
        if (md.lod_groups.empty())
            return R.Fail(21, "存在 cluster 但没有 group");

        uint64_t vertex_sum = 0;
        uint64_t triangle_sum = 0;
        uint32_t max_depth = 0;

        // 6.1/6.2/6.4 逐 cluster 内联字段
        for (uint32_t i = 0; i < cluster_count; ++i)
        {
            const pure::ClusterRecord& c = md.lod_clusters[i];
            const pure::MeshletDescriptor& d = md.descriptors[i];

            if (c.vertex_count == 0 || c.vertex_count > pure::kMaxClusterVertices)
                return R.FailAt(2, "cluster vertex_count 越界", i);
            if (c.triangle_count == 0 || c.triangle_count > pure::kMaxClusterTriangles)
                return R.FailAt(2, "cluster triangle_count 越界", i);
            if (c.reserved8 != 0 || c.reserved16 != 0 || c.reserved32 != 0)
                return R.FailAt(1, "cluster reserved 字段非 0", i);
            if ((c.flags & ~uint16_t(pure::kClusterFlagLeaf)) != 0u)
                return R.FailAt(1, "cluster flags 含未定义位", i);
            // 6.7 leaf 标志必须与 refined_group 一致
            if (((c.flags & pure::kClusterFlagLeaf) != 0u) != Leaf(c))
                return R.FailAt(7, "cluster leaf 标志与 refined_group 不一致", i);
            if (c.owner_group >= group_count)
                return R.FailAt(7, "cluster owner_group 越界", i);
            if (c.bounds_index >= cluster_count)
                return R.FailAt(4, "cluster bounds_index 越界", i);
            // 内存镜像一致性：描述符与 cluster 记录必须描述同一段池
            if (d.vertex_offset != c.vertex_offset || d.triangle_offset != c.triangle_offset ||
                d.vertex_count != c.vertex_count || d.triangle_count != c.triangle_count)
                return R.FailAt(1, "meshlet 描述符与 ClusterRecord 不一致", i);
            if (static_cast<uint64_t>(c.vertex_offset) + c.vertex_count > md.vertices.size())
                return R.FailAt(2, "cluster_vertices 区间越界", i);
            if ((static_cast<uint64_t>(c.triangle_offset) + c.triangle_count) * 3 > md.triangles.size())
                return R.FailAt(2, "cluster_triangles 区间越界", i);

            vertex_sum += c.vertex_count;
            triangle_sum += c.triangle_count;
            if (c.depth > max_depth)
                max_depth = c.depth;
        }

        // 6.2 池必须被 cluster 恰好拼满（否则文件里存在无法引用的数据）
        if (vertex_sum != md.vertices.size())
            return R.Fail(2, "cluster_vertices 未被 cluster 恰好覆盖");
        if (triangle_sum * 3 != md.triangles.size())
            return R.Fail(2, "cluster_triangles 未被 cluster 恰好覆盖");

        // 6.3 顶点映射指向本 Geometry
        if (opt.geometry_vertex_count != 0)
        {
            for (uint32_t v = 0; v < md.vertices.size(); ++v)
            {
                if (md.vertices[v] >= opt.geometry_vertex_count)
                    return R.FailAt(3, "cluster_vertices 索引超出 Geometry 顶点数", v);
            }
        }

        // 6.6 成员划分 + 6.14 group 字段合法性
        std::vector<uint32_t> member_owner(cluster_count, 0xFFFFFFFFu);
        std::vector<uint8_t> has_child(group_count, 0u);
        std::vector<std::pair<uint64_t, uint64_t>> spans;
        spans.reserve(group_count);
        uint64_t member_total = 0;
        uint32_t terminal_groups = 0;

        for (uint32_t g = 0; g < group_count; ++g)
        {
            const pure::ClusterGroupRecord& grec = md.lod_groups[g];

            if (grec.depth < 0 || grec.depth > 255)
                return R.FailAt(11, "group depth 越界", g);
            if (grec.member_count == 0)
                return R.FailAt(11, "group member_count 为 0", g);
            if ((grec.flags & ~uint32_t(pure::kClusterGroupFlagTerminal)) != 0u)
                return R.FailAt(1, "group flags 含未定义位", g);
            if (grec.reserved32 != 0u)
                return R.FailAt(1, "group reserved32 非 0", g);
            if (static_cast<uint64_t>(grec.member_offset) + grec.member_count > md.lod_members.size())
                return R.FailAt(6, "group member 区间越界", g);
            // cluster_first/cluster_limit 与 member_offset/member_count 一样必须落在有效区间内，
            // 且每个 group 至少产出一个 cluster（阶段 D 直接用该区间取成员）。
            if (grec.cluster_limit == 0
                || static_cast<uint64_t>(grec.cluster_first) + grec.cluster_limit > cluster_count)
                return R.FailAt(6, "group cluster 区间越界或为空", g);
            spans.emplace_back(grec.cluster_first,
                static_cast<uint64_t>(grec.cluster_first) + grec.cluster_limit);
            for (int k = 0; k < 3; ++k)
            {
                if (!std::isfinite(grec.center[k]))
                    return R.FailAt(14, "group center 非有限", g);
            }
            if (!std::isfinite(grec.radius) || grec.radius < 0.f)
                return R.FailAt(14, "group radius 非法", g);

            const bool terminal = Terminal(grec);
            if (terminal)
            {
                // 6.14 terminal 必须恰为 FLT_MAX（写出侧成对生成，读取侧不得清洗）
                if (grec.error != FLT_MAX)
                    return R.FailAt(14, "terminal group error 非 FLT_MAX", g);
                ++terminal_groups;
            }
            else
            {
                if (!std::isfinite(grec.error) || grec.error < 0.f)
                    return R.FailAt(14, "非 terminal group error 为 Inf/NaN/负值", g);
            }

            member_total += grec.member_count;
            for (uint32_t k = 0; k < grec.member_count; ++k)
            {
                const uint32_t cid = md.lod_members[grec.member_offset + k];
                if (cid >= cluster_count)
                    return R.FailAt(6, "cluster_members 下标越界", cid);
                // 6.6 划分：每个 cluster 出现且仅出现一次
                if (member_owner[cid] != 0xFFFFFFFFu)
                    return R.Fail(6, "cluster 出现在多个 group 中");
                member_owner[cid] = g;
                // 6.7 owner_group 与成员表一致
                if (md.lod_clusters[cid].owner_group != g)
                    return R.FailAt(7, "cluster owner_group 与 cluster_members 不一致", cid);
            }
        }

        if (member_total != md.lod_members.size())
            return R.Fail(6, "cluster_members 未被 group 恰好覆盖");
        for (uint32_t i = 0; i < cluster_count; ++i)
        {
            if (member_owner[i] == 0xFFFFFFFFu)
                return R.FailAt(6, "cluster 不属于任何 group", i);
        }
        if (terminal_groups == 0)
            return R.Fail(21, "没有任何 terminal group");

        // 6.6 cluster_first/cluster_limit 也必须是 cluster 的完整划分（与 member 划分并行成立）
        {
            std::sort(spans.begin(), spans.end());
            uint64_t cursor = 0;
            for (const auto &sp : spans)
            {
                // 必须首尾相接：区间空洞不会被「末段落在 cluster_count」发现，故逐项比对
                if (sp.first != cursor)
                    return R.Fail(6, sp.first < cursor ? "group cluster 区间重叠"
                                                       : "group cluster 区间有洞");
                cursor = sp.second;
            }
            if (cursor != cluster_count)
                return R.Fail(6, "group cluster 区间未拼成整段");
        }
        // 6.11 group 侧深度与 cluster 侧深度同源（cluster 循环已校验逐条相等，这里只核对上限）
        if (max_depth > 255u)
            return R.Fail(11, "max_depth 超出 u8 记录范围");

        // 6.4 cluster_triangles 局部索引 + 6.7/6.8 深度与 refined 链
        for (uint32_t i = 0; i < cluster_count; ++i)
        {
            const pure::ClusterRecord& c = md.lod_clusters[i];
            const pure::ClusterGroupRecord& owner = md.lod_groups[c.owner_group];

            if (c.depth != static_cast<uint8_t>(owner.depth))
                return R.FailAt(7, "cluster depth 与 owner group 不一致", i);

            if (Leaf(c))
            {
                if (owner.depth != 0)
                    return R.FailAt(8, "叶 cluster 不在 depth 0", i);
            }
            else
            {
                const uint32_t r = static_cast<uint32_t>(c.refined_group);
                if (r >= group_count)
                    return R.FailAt(8, "cluster refined_group 越界", i);
                if (r == c.owner_group)
                    return R.FailAt(8, "cluster refined_group 等于 owner_group", i);
                const pure::ClusterGroupRecord& producer = md.lod_groups[r];
                if (producer.depth != owner.depth - 1)
                    return R.FailAt(8, "refined_group 深度不是 owner 深度 - 1", i);
                has_child[r] = 1u;
            }

            const uint8_t* tri = md.triangles.data() + size_t(c.triangle_offset) * 3;
            for (uint32_t t = 0; t < c.triangle_count; ++t)
            {
                for (int k = 0; k < 3; ++k)
                {
                    if (tri[t * 3 + k] >= c.vertex_count)
                        return R.FailAt(4, "cluster_triangles 局部索引越界", i);
                }
            }
        }

        // 6.10 terminal ⟺ 无下游；6.14 terminal ⟺ error == FLT_MAX
        for (uint32_t g = 0; g < group_count; ++g)
        {
            if (Terminal(md.lod_groups[g]) == (has_child[g] != 0u))
                return R.FailAt(10, "terminal 标志与 DAG 引用关系不一致", g);
        }

        // 6.9 leaf_ids 与「refined_group == -1」集合完全一致（升序、无重复）
        {
            std::vector<uint32_t> leaves;
            leaves.reserve(cluster_count);
            for (uint32_t i = 0; i < cluster_count; ++i)
            {
                if (Leaf(md.lod_clusters[i]))
                    leaves.push_back(i);
            }
            if (leaves.size() != md.lod_leaf_ids.size())
                return R.Fail(9, "cluster_leaf_ids 数量与叶 cluster 集合不符");
            for (size_t k = 0; k < leaves.size(); ++k)
            {
                if (md.lod_leaf_ids[k] != leaves[k])
                    return R.FailAt(9, "cluster_leaf_ids 内容与叶 cluster 集合不符", k);
            }
            if (leaves.empty())
                return R.Fail(9, "没有叶 cluster（源表面无人表示）");
        }

        // 6.12 跃变误差沿精炼链单调不减（向粗方向）
        for (uint32_t i = 0; i < cluster_count; ++i)
        {
            const pure::ClusterRecord& c = md.lod_clusters[i];
            if (Leaf(c))
                continue;
            const float up = md.lod_groups[c.owner_group].error;
            const float down = md.lod_groups[static_cast<uint32_t>(c.refined_group)].error;
            if (up < down)
                return R.FailAt(12, "误差链非单调（owner < refined）", i);
        }

        // 6.13 保守包含（自动容差）
        float eps = opt.eps;
        if (eps <= 0.f)
        {
            float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
            float hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
            for (const pure::MeshletBounds& b : md.bounds)
            {
                for (int k = 0; k < 3; ++k)
                {
                    if (!std::isfinite(b.center[k]) || !std::isfinite(b.radius) || b.radius < 0.f)
                        return R.Fail(14, "cluster bounds 非法");
                    lo[k] = (std::min)(lo[k], b.center[k] - b.radius);
                    hi[k] = (std::max)(hi[k], b.center[k] + b.radius);
                }
            }
            double extent = 0.0;
            for (int k = 0; k < 3; ++k)
                extent += std::pow(double(hi[k] - lo[k]), 2.0);
            eps = 1e-4f * static_cast<float>(std::sqrt(extent) + 1.0);
        }

        for (uint32_t i = 0; i < cluster_count; ++i)
        {
            const pure::ClusterRecord& c = md.lod_clusters[i];
            if (Leaf(c))
                continue;
            const pure::ClusterGroupRecord& producer = md.lod_groups[static_cast<uint32_t>(c.refined_group)];
            const pure::MeshletBounds& b = md.bounds[c.bounds_index];
            // 生产组球覆盖成员 cluster 的「几何」球；本 cluster 的存储球已含自身误差
            // （contract 3.5：radius = 几何半径 + 累计误差），而累计误差 = 生产组跃变误差，
            // 简化产生的顶点位移再由同一误差界定，故判定需放宽 2 * producer.error。
            const double slack = producer.radius + 2.0 * double(producer.error) + double(eps) -
                (SphereDistance(producer.center, b.center) + b.radius);
            if (slack < 0.0)
            {
                std::ostringstream os;
                os << "cluster bounds 未被生产组误差球覆盖 #" << i
                   << "（超出 " << -slack << "：dist=" << SphereDistance(producer.center, b.center)
                   << " r=" << b.radius << "，组球 r=" << producer.radius
                   << " err=" << producer.error << "）";
                return R.Fail(13, os.str());
            }
        }

        // 6.15/6.20 叶子精确覆盖源三角形
        if (opt.source_indices != nullptr && opt.source_triangle_count != 0)
        {
            std::vector<std::array<uint32_t, 3>> got;
            got.reserve(opt.source_triangle_count);
            for (uint32_t i = 0; i < cluster_count; ++i)
            {
                const pure::ClusterRecord& c = md.lod_clusters[i];
                if (!Leaf(c))
                    continue;
                const uint32_t* map = md.vertices.data() + c.vertex_offset;
                const uint8_t* tri = md.triangles.data() + size_t(c.triangle_offset) * 3;
                for (uint32_t t = 0; t < c.triangle_count; ++t)
                {
                    got.push_back(MakeTriangleKey(
                        map[tri[t * 3 + 0]], map[tri[t * 3 + 1]], map[tri[t * 3 + 2]]));
                }
            }
            if (got.size() != opt.source_triangle_count)
            {
                std::ostringstream os;
                os << "叶子三角形总数 " << got.size() << " != 源三角形数 " << opt.source_triangle_count;
                return R.Fail(15, os.str());
            }
            std::vector<std::array<uint32_t, 3>> want;
            want.reserve(opt.source_triangle_count);
            for (uint32_t t = 0; t < opt.source_triangle_count; ++t)
            {
                want.push_back(MakeTriangleKey(
                    opt.source_indices[t * 3 + 0], opt.source_indices[t * 3 + 1], opt.source_indices[t * 3 + 2]));
            }
            std::sort(got.begin(), got.end());
            std::sort(want.begin(), want.end());
            if (got != want)
                return R.Fail(15, "叶子 cluster 集合与源三角形不重不漏地相等失败（比较保留绕序：循环旋转等价，反向不等价）");
        }

        // 6.17/6.19 选择规则封闭性与离线裁剪一致性
        if (opt.cut_threshold > 0.f)
        {
            const float T = opt.cut_threshold;
            uint64_t tri_cut = 0;
            uint64_t tri_lowest = 0;
            for (uint32_t i = 0; i < cluster_count; ++i)
            {
                const pure::ClusterRecord& c = md.lod_clusters[i];
                const pure::ClusterGroupRecord& owner = md.lod_groups[c.owner_group];
                if (Terminal(owner))
                    tri_lowest += c.triangle_count;
                const bool finer_exists = !Leaf(c);
                const float own = Leaf(c) ? 0.f : md.lod_groups[static_cast<uint32_t>(c.refined_group)].error;
                const bool selected = (owner.error > T) && (!finer_exists || own <= T);
                // terminal 层在任何有限阈值下都必须被选中，否则 cut 顶部出现空洞
                if (Terminal(owner) && !selected)
                    return R.FailAt(17, "terminal cluster 未被 cut 选中", i);
                if (selected)
                    tri_cut += c.triangle_count;
            }
            if (tri_cut == 0)
                return R.Fail(17, "cut 为空集");
            if (tri_cut != tri_lowest)
            {
                std::ostringstream os;
                os << "离线裁剪不一致：tri_cut " << tri_cut << " != tri_lowest " << tri_lowest;
                return R.Fail(19, os.str());
            }
        }

        return true;
    }

    // §6.24 边界链保持（design §0.4 第 6 条）。
    // 判据与理由见 ClusterLodValidate.h 的注释：被锁源边在每层粗表示里都必须完整保留。
    bool VerifyBoundaryChains(const pure::MeshletData& md,
        const std::vector<std::vector<uint64_t>>& cluster_edges,
        BoundaryChainReport& out, std::string& error)
    {
        const Reporter R{ error };

        error.clear();
        out = BoundaryChainReport{};

        const uint32_t cluster_count = static_cast<uint32_t>(md.lod_clusters.size());
        const uint32_t group_count = static_cast<uint32_t>(md.lod_groups.size());

        if (cluster_edges.size() != md.lod_clusters.size())
            return R.Fail(24, "边界边表长度与 cluster 数量不一致");

        // R(g)：`refined_group == g` 的 cluster 就是 g 的粗表示（与 §6.10/§6.21 的口径一致）
        std::vector<std::vector<uint32_t>> coarse(group_count);
        for (uint32_t c = 0; c < cluster_count; ++c)
        {
            const int32_t r = md.lod_clusters[c].refined_group;
            if (r >= 0 && uint32_t(r) < group_count)
                coarse[size_t(r)].push_back(c);
        }

        std::vector<uint64_t> required;
        for (uint32_t g = 0; g < group_count; ++g)
        {
            if (coarse[g].empty())
                continue; // terminal：本组不产出粗表示，不存在「替代后链条是否完整」的问题

            const pure::ClusterGroupRecord& gr = md.lod_groups[g];
            if (size_t(gr.member_offset) + size_t(gr.member_count) > md.lod_members.size())
                return R.FailAt(24, "group 成员区间越界", g);

            required.clear();
            for (uint32_t m = 0; m < gr.member_count; ++m)
            {
                const uint32_t c = md.lod_members[size_t(gr.member_offset) + m];
                if (c >= cluster_count)
                    return R.FailAt(24, "group 成员 cluster 越界", c);
                required.insert(required.end(), cluster_edges[c].begin(), cluster_edges[c].end());
            }
            if (required.empty())
                continue; // 闭合网格 / 本组区域内没有被锁边

            std::sort(required.begin(), required.end());
            required.erase(std::unique(required.begin(), required.end()), required.end());

            ++out.groups_checked;
            out.edges_required += static_cast<uint32_t>(required.size());

            for (const uint64_t e : required)
            {
                bool found = false;
                for (const uint32_t c : coarse[g])
                {
                    if (std::binary_search(cluster_edges[c].begin(), cluster_edges[c].end(), e))
                    {
                        found = true;
                        break;
                    }
                }
                if (found)
                    continue;

                ++out.edges_missing;
                out.failed_group = g;
                out.failed_edge_a = uint32_t(e >> 32);
                out.failed_edge_b = uint32_t(e & 0xffffffffull);
                std::ostringstream os;
                os << "边界链断裂：group #" << g << " 的粗表示缺少被锁源边 ("
                   << (e >> 32) << "," << (e & 0xffffffffull) << ")";
                return R.Fail(24, os.str());
            }
        }

        return true;
    }
} // namespace lod
