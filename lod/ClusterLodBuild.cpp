#include "lod/ClusterLodBuild.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

#include "meshoptimizer.h"
#include "common/GeometryAttribute.h"
#include "common/VkFormat.h"
#include "pure/Geometry.h"
#include "lod/clusterlod.h"
#include "lod/ClusterLodOracle.h"
#include "lod/ClusterLodValidate.h"

// 实现依据 doc/meshlet-lod-build-contract.md（配置表 §1.1、语义 §2、ABI §3、参数 §5、校验 §6、报告 §7）。
namespace lod
{
    namespace
    {
        // clodBuild 回调返回值：本 group 被丢弃（不占用 group id，故保留 group 的 id 恒等于 lod_groups 下标）。
        constexpr int kDiscardedGroup = -2;

        // 与上游 demo 一致：整条 LOD-on 构建是单线程顺序过程，scratch 复用避免逐 cluster 分配。
        struct BuildState
        {
            const float* positions = nullptr;
            uint32_t position_stride = 0;
            uint32_t vertex_count = 0;
            const pure::ClusterLodParams* params = nullptr;
            pure::MeshletData* md = nullptr;
            ClusterLodStats* stats = nullptr;

            std::vector<unsigned int> local_vertices;   // <= kMaxClusterVertices
            std::vector<unsigned char> local_triangles; // <= kMaxClusterTriangles * 3
            std::vector<uint8_t> over_depth;            // per group: 1 = 超过 depth_limit（构建后撤销）

            // R2 后续（contract §6.24）：被锁源边集合 + 每个 cluster 里出现的被锁源边。
            // 两者都用**位置同一性**键 `(min(ca,cb)<<32)|max(ca,cb)`（ca/cb 为 position remap
            // 的规范顶点）——见下方 VerifyBoundaryChains 的说明。
            std::vector<uint64_t> protected_edges;                  // 升序去重
            std::vector<std::vector<uint64_t>> cluster_protected_edges;
            std::vector<unsigned int> position_remap;               // 与 meshopt 的位置合并口径一致

            // 诊断（ULRE_CLOD_CHAIN_DEBUG=1）：失败组的两端点在成员/粗层里是否还存在。
            bool chain_debug = false;
            const unsigned char* vertex_lock = nullptr;
            uint32_t vertex_lock_count = 0;
            std::vector<std::vector<uint32_t>> cluster_vertices;

            int depth_limit = 255;
            bool failed = false;
            std::string message;
        };

        static bool StartsWith(const std::string& s, const char* prefix)
        {
            const size_t n = std::strlen(prefix);
            return s.size() >= n && std::memcmp(s.data(), prefix, n) == 0;
        }

        // 参与误差度量的属性：连续型外观属性。POSITION 是几何输入；JOINTS_*/WEIGHTS_* 是离散 id
        // 或归一化权重，按连续浮点处理会误导误差度量，v1 明确排除（见 contract §1.2）。
        static bool IsLodAttribute(const std::string& name)
        {
            return StartsWith(name, "NORMAL")
                || StartsWith(name, "TANGENT")
                || StartsWith(name, "TEXCOORD")
                || StartsWith(name, "COLOR");
        }

        struct FormatInfo
        {
            uint32_t components;
            uint32_t bytes;
            // 0=有符号整数 1=无符号整数 2=float32 3=float64
            int kind;
        };

#define LOD_FMT(name, c, b, k) \
    case name: info.components = (c); info.bytes = (b); info.kind = (k); return true;

        static bool DescribeFormat(VkFormat format, FormatInfo& info)
        {
            switch (format)
            {
                LOD_FMT(PF_R8I, 1, 1, 0) LOD_FMT(PF_RG8I, 2, 1, 0) LOD_FMT(PF_RGB8I, 3, 1, 0) LOD_FMT(PF_RGBA8I, 4, 1, 0)
                LOD_FMT(PF_R16I, 1, 2, 0) LOD_FMT(PF_RG16I, 2, 2, 0) LOD_FMT(PF_RGB16I, 3, 2, 0) LOD_FMT(PF_RGBA16I, 4, 2, 0)
                LOD_FMT(PF_R32I, 1, 4, 0) LOD_FMT(PF_RG32I, 2, 4, 0) LOD_FMT(PF_RGB32I, 3, 4, 0) LOD_FMT(PF_RGBA32I, 4, 4, 0)
                LOD_FMT(PF_R8U, 1, 1, 1) LOD_FMT(PF_RG8U, 2, 1, 1) LOD_FMT(PF_RGB8U, 3, 1, 1) LOD_FMT(PF_RGBA8U, 4, 1, 1)
                LOD_FMT(PF_R16U, 1, 2, 1) LOD_FMT(PF_RG16U, 2, 2, 1) LOD_FMT(PF_RGB16U, 3, 2, 1) LOD_FMT(PF_RGBA16U, 4, 2, 1)
                LOD_FMT(PF_R32U, 1, 4, 1) LOD_FMT(PF_RG32U, 2, 4, 1) LOD_FMT(PF_RGB32U, 3, 4, 1) LOD_FMT(PF_RGBA32U, 4, 4, 1)
                LOD_FMT(PF_R8SN, 1, 1, 0) LOD_FMT(PF_RG8SN, 2, 1, 0) LOD_FMT(PF_RGB8SN, 3, 1, 0) LOD_FMT(PF_RGBA8SN, 4, 1, 0)
                LOD_FMT(PF_R16SN, 1, 2, 0) LOD_FMT(PF_RG16SN, 2, 2, 0) LOD_FMT(PF_RGB16SN, 3, 2, 0) LOD_FMT(PF_RGBA16SN, 4, 2, 0)
                LOD_FMT(PF_R8UN, 1, 1, 1) LOD_FMT(PF_RG8UN, 2, 1, 1) LOD_FMT(PF_RGB8UN, 3, 1, 1) LOD_FMT(PF_RGBA8UN, 4, 1, 1)
                LOD_FMT(PF_R16UN, 1, 2, 1) LOD_FMT(PF_RG16UN, 2, 2, 1) LOD_FMT(PF_RGB16UN, 3, 2, 1) LOD_FMT(PF_RGBA16UN, 4, 2, 1)
                LOD_FMT(PF_R32F, 1, 4, 2) LOD_FMT(PF_RG32F, 2, 4, 2) LOD_FMT(PF_RGB32F, 3, 4, 2) LOD_FMT(PF_RGBA32F, 4, 4, 2)
                LOD_FMT(PF_R16F, 1, 2, 2) LOD_FMT(PF_RG16F, 2, 2, 2) LOD_FMT(PF_RGB16F, 3, 2, 2) LOD_FMT(PF_RGBA16F, 4, 2, 2)
                LOD_FMT(PF_R64F, 1, 8, 3) LOD_FMT(PF_RG64F, 2, 8, 3) LOD_FMT(PF_RGB64F, 3, 8, 3) LOD_FMT(PF_RGBA64F, 4, 8, 3)
            default:
                return false;
            }
        }
#undef LOD_FMT

        // 半精度 → 单精度：走 double 中间量，避免手写位操作的次正规数错误；Inf/NaN 由调用侧 isfinite 过滤。
        static float HalfToFloat(uint16_t h)
        {
            const int exp = (h >> 10) & 0x1F;
            const int mant = h & 0x3FF;
            double v;
            if (exp == 0)
                v = double(mant) * 5.9604644775390625e-8; // 2^-24
            else if (exp == 0x1F)
                v = std::numeric_limits<double>::infinity();
            else
                v = std::ldexp(double(mant + 1024), exp - 25);
            return (h & 0x8000u) ? float(-v) : float(v);
        }

        // 整数与归一化分量按类型值域归一到 [0,1] / [-1,1]，避免 u8 颜色（0..255）在误差度量里压过位置项。
        static float NormalizeInteger(int kind, uint32_t bytes, double raw)
        {
            switch (kind * 16 + int(bytes))
            {
            case 0 * 16 + 1: return float(raw / 127.0);   // i8
            case 0 * 16 + 2: return float(raw / 32767.0); // i16
            case 0 * 16 + 4: return float(raw / 2147483647.0);
            case 1 * 16 + 1: return float(raw / 255.0);   // u8
            case 1 * 16 + 2: return float(raw / 65535.0); // u16
            case 1 * 16 + 4: return float(raw / 4294967295.0);
            default: return float(raw);
            }
        }

        static float ReadComponent(const std::byte* p, const FormatInfo& fi)
        {
            switch (fi.kind * 16 + int(fi.bytes))
            {
            case 0 * 16 + 1: return NormalizeInteger(0, 1, double(*reinterpret_cast<const int8_t*>(p)));
            case 0 * 16 + 2: return NormalizeInteger(0, 2, double(*reinterpret_cast<const int16_t*>(p)));
            case 0 * 16 + 4: return NormalizeInteger(0, 4, double(*reinterpret_cast<const int32_t*>(p)));
            case 1 * 16 + 1: return NormalizeInteger(1, 1, double(*reinterpret_cast<const uint8_t*>(p)));
            case 1 * 16 + 2: return NormalizeInteger(1, 2, double(*reinterpret_cast<const uint16_t*>(p)));
            case 1 * 16 + 4: return NormalizeInteger(1, 4, double(*reinterpret_cast<const uint32_t*>(p)));
            case 2 * 16 + 4: return *reinterpret_cast<const float*>(p);
            case 2 * 16 + 2: return HalfToFloat(*reinterpret_cast<const uint16_t*>(p));
            case 3 * 16 + 8: return float(*reinterpret_cast<const double*>(p));
            default: return 0.f;
            }
        }

        // 把源属性解码成 vertex_count * components 的交错 float；不支持的属性跳过并计数。
        static void DecodeAttributes(const std::vector<GeometryAttribute>& src, uint32_t vertex_count,
            std::vector<float>& out, ClusterLodStats& stats)
        {
            // 上限 31：attribute_protect_mask 用 (1u << components) - 1 构造，32 位移为未定义行为
            constexpr uint32_t kMaxComponents = 31;

            std::vector<std::vector<float>> kept;
            uint32_t components = 0;

            for (const GeometryAttribute& ga : src)
            {
                if (!IsLodAttribute(ga.name))
                    continue;
                if (ga.count != vertex_count)
                {
                    ++stats.attr_skipped; // 与位置顶点数不一致，无法对齐
                    continue;
                }
                FormatInfo fi{};
                if (!DescribeFormat(ga.format, fi))
                {
                    ++stats.attr_skipped;
                    continue;
                }
                if (fi.components > kMaxComponents - components)
                {
                    ++stats.attr_skipped; // 超出 32 分量上限，截断剩余属性
                    continue;
                }
                const size_t stride = size_t(fi.components) * fi.bytes;
                if (ga.data.size() < stride * size_t(vertex_count))
                {
                    ++stats.attr_skipped;
                    continue;
                }

                std::vector<float> decoded(size_t(vertex_count) * fi.components);
                bool finite = true;
                for (uint32_t v = 0; v < vertex_count && finite; ++v)
                {
                    const std::byte* base = ga.data.data() + size_t(v) * stride;
                    for (uint32_t c = 0; c < fi.components; ++c)
                    {
                        const float f = ReadComponent(base + size_t(c) * fi.bytes, fi);
                        if (!std::isfinite(f))
                        {
                            finite = false;
                            break;
                        }
                        decoded[size_t(v) * fi.components + c] = f;
                    }
                }
                if (!finite)
                {
                    ++stats.attr_skipped;
                    continue;
                }

                kept.push_back(std::move(decoded));
                components += fi.components;
                ++stats.attr_used;
            }

            if (kept.empty())
            {
                stats.attr_components = 0;
                return;
            }

            out.assign(size_t(vertex_count) * components, 0.f);
            for (size_t v = 0; v < vertex_count; ++v)
            {
                size_t dst = v * components;
                for (const std::vector<float>& a : kept)
                {
                    const uint32_t c = uint32_t(a.size() / vertex_count);
                    std::memcpy(&out[dst], &a[v * c], sizeof(float) * c);
                    dst += c;
                }
            }
            stats.attr_components = components;
        }

        // 蒙皮接缝判据：相邻源顶点若主关节不同（或权重发生显著变化），
        // 简化不能跨过该边合并，否则粗层蒙皮权重会产生可见跳变/塌陷。
        static bool SkinEdgeIsSeam(const pure::SkinStream& skin, uint32_t a, uint32_t b)
        {
            const size_t ia = size_t(a) * 4u;
            const size_t ib = size_t(b) * 4u;
            if (ia + 4u > skin.weights.size() || ib + 4u > skin.weights.size()
                || ia + 4u > skin.joints.size() || ib + 4u > skin.joints.size())
                return false;

            float wa[4];
            float wb[4];
            float sum_a = 0.f;
            float sum_b = 0.f;
            for (int k = 0; k < 4; ++k)
            {
                wa[k] = std::max(0.f, skin.weights[ia + size_t(k)]);
                wb[k] = std::max(0.f, skin.weights[ib + size_t(k)]);
                sum_a += wa[k];
                sum_b += wb[k];
            }
            const float inv_a = sum_a > 1e-8f ? 1.f / sum_a : 0.f;
            const float inv_b = sum_b > 1e-8f ? 1.f / sum_b : 0.f;

            int dominant_a = -1;
            int dominant_b = -1;
            float best_a = 0.f;
            float best_b = 0.f;
            float diff = 0.f;
            for (int k = 0; k < 4; ++k)
            {
                wa[k] *= inv_a;
                wb[k] *= inv_b;
                if (wa[k] > best_a)
                {
                    best_a = wa[k];
                    dominant_a = skin.joints[ia + size_t(k)];
                }
                if (wb[k] > best_b)
                {
                    best_b = wb[k];
                    dominant_b = skin.joints[ib + size_t(k)];
                }
                diff += std::fabs(wa[k] - wb[k]);
            }

            if (best_a <= 1e-4f && best_b <= 1e-4f)
                return false;
            if (best_a <= 1e-4f || best_b <= 1e-4f)
                return true;
            if (dominant_a != dominant_b)
                return true;
            return diff > 0.35f;
        }

        static void Fail(BuildState& st, const char* message)
        {
            if (!st.failed)
            {
                st.failed = true;
                st.message = message;
            }
        }

        // 位置同一性边键（contract §6.24）：
        // 两个端点按 position remap 归到规范顶点后取 (min,max)；规范顶点相同 ⇒ 该边在简化里
        // 会退化成自环（同位置的属性接缝双顶点合并），不构成边界链的一段，返回 false。
        static bool MakePositionEdgeKey(const std::vector<unsigned int>& remap,
                                        uint32_t a, uint32_t b, uint64_t& key)
        {
            if (a >= remap.size() || b >= remap.size())
                return false;
            uint32_t ca = remap[a];
            uint32_t cb = remap[b];
            if (ca == cb)
                return false;
            if (ca > cb)
            {
                const uint32_t t = ca;
                ca = cb;
                cb = t;
            }
            key = (uint64_t(ca) << 32) | cb;
            return true;
        }

        // clodBuild 输出回调：收到的是「更细」的一组成员，由我们分配该组 id。
        // 注意 clusters[i].indices 指向会被复用的缓冲区，必须立即拷成 local 形式。
        //
        // R1：回调不再做任何「按组丢弃」。vendor 会把返回值写进后续 cluster 的 refined，
        // 因此返回丢弃哨兵会把粗 cluster 变成假叶（refined<0），使 DAG 同时含细层与假粗层 ——
        // 既可能缺面也可能重复。这里恒返回合法组 id，超预算/超深度的组在构建后
        // 由 PruneByReplacementClosure 按 M(g)/R(g) 关系整体撤销（见 design §0.3）。
        static int ClusterOutputCallback(void* context, clodGroup group, const clodCluster* clusters, size_t cluster_count)
        {
            BuildState& st = *static_cast<BuildState*>(context);
            pure::MeshletData& md = *st.md;

            if (st.failed || cluster_count == 0)
            {
                if (!st.failed)
                    Fail(st, "clodBuild emitted an empty group");
                return kDiscardedGroup;
            }

            // vendor 没有深度开关，深度上限只能在这里拦；但仍必须注册该组，
            // 否则其粗 cluster 会带着丢弃哨兵进入 DAG（同上）。
            // depth_limit = 允许的最大 group.depth：深度达到上限的组不再产生更粗输出
            // （否则会多出 depth_limit+1 层的组），因此判据是 ">= limit" 而不是 "> limit"。
            const bool over_depth = group.depth >= st.depth_limit;
            if (over_depth && int(group.depth) > 254)
            {
                Fail(st, "group depth exceeds the uint8 depth field");
                return kDiscardedGroup;
            }

            const uint32_t group_id = uint32_t(md.lod_groups.size());
            const uint32_t first = uint32_t(md.descriptors.size());

            pure::ClusterGroupRecord gr{};
            gr.depth = group.depth;
            gr.member_offset = uint32_t(md.lod_members.size());
            gr.member_count = uint32_t(cluster_count);
            gr.flags = 0;
            gr.center[0] = group.simplified.center[0];
            gr.center[1] = group.simplified.center[1];
            gr.center[2] = group.simplified.center[2];
            gr.radius = group.simplified.radius;
            gr.error = group.simplified.error; // 原样保留（含 FLT_MAX 停滞标记）；终态判定在 FinalizeGroups 中按引用关系统一处理
            gr.cluster_first = first;
            gr.cluster_limit = uint32_t(cluster_count);
            gr.reserved32 = 0;

            for (size_t i = 0; i < cluster_count; ++i)
            {
                const clodCluster& c = clusters[i];

                if (c.index_count == 0 || c.index_count % 3 != 0)
                {
                    Fail(st, "cluster index count is not a multiple of 3");
                    return kDiscardedGroup;
                }
                const size_t triangle_count = c.index_count / 3;
                if (triangle_count > pure::kMaxClusterTriangles || c.vertex_count > pure::kMaxClusterVertices || c.vertex_count == 0)
                {
                    Fail(st, "cluster exceeds vertex/triangle caps");
                    return kDiscardedGroup;
                }

                // R2 后续（contract §6.24）：记录本 cluster 里出现的被锁源边。
                // `cluster.indices` 直接引用原始顶点缓冲 ⇒ 这里比较的是**哪条源边还在**，
                // 而不是比坐标，满足 design §0.4 第 6 条「不能只比较最终点坐标」。
                if (!st.protected_edges.empty())
                {
                    std::vector<uint64_t> own;
                    for (size_t k = 0; k + 2 < c.index_count; k += 3)
                    {
                        // 退化三角形（任两角点同位置）不构成边界，也不参与对拍：
                        // 它在简化前就会被剔除，其边「消失」是正确行为（§6.24 的实测根因）。
                        bool degenerate = false;
                        for (int e = 0; e < 3 && !degenerate; ++e)
                        {
                            uint64_t probe = 0;
                            degenerate = !MakePositionEdgeKey(st.position_remap,
                                c.indices[k + size_t(e)], c.indices[k + size_t(e == 2 ? 0 : e + 1)], probe);
                        }
                        if (degenerate)
                            continue;

                        for (int e = 0; e < 3; ++e)
                        {
                            const uint32_t a = c.indices[k + size_t(e)];
                            const uint32_t b = c.indices[k + size_t(e == 2 ? 0 : e + 1)];
                            uint64_t key = 0;
                            if (!MakePositionEdgeKey(st.position_remap, a, b, key))
                                continue;
                            if (!std::binary_search(st.protected_edges.begin(), st.protected_edges.end(), key))
                                continue;
                            own.push_back(key);
                        }
                    }
                    std::sort(own.begin(), own.end());
                    own.erase(std::unique(own.begin(), own.end()), own.end());
                    st.cluster_protected_edges.push_back(std::move(own));

                    if (st.chain_debug)
                    {
                        std::vector<uint32_t> verts;
                        for (size_t k = 0; k < c.index_count; ++k)
                        {
                            const uint32_t v = c.indices[k];
                            verts.push_back((v < st.position_remap.size()) ? st.position_remap[v] : v);
                        }
                        std::sort(verts.begin(), verts.end());
                        verts.erase(std::unique(verts.begin(), verts.end()), verts.end());
                        st.cluster_vertices.push_back(std::move(verts));
                    }
                }

                st.local_triangles.resize(c.index_count);
                st.local_vertices.resize(c.vertex_count);
                const size_t unique = clodLocalIndices(st.local_vertices.data(), st.local_triangles.data(), c.indices, c.index_count);
                if (unique != c.vertex_count)
                {
                    Fail(st, "clodLocalIndices disagrees with cluster vertex count");
                    return kDiscardedGroup;
                }

                pure::MeshletDescriptor desc{};
                desc.vertex_offset = uint32_t(md.vertices.size());
                desc.triangle_offset = uint32_t(md.triangles.size() / 3);
                desc.vertex_count = uint8_t(c.vertex_count);
                desc.triangle_count = uint8_t(triangle_count);
                desc.reserved16 = 0;
                desc.reserved32 = 0;

                pure::ClusterRecord cr{};
                cr.vertex_offset = desc.vertex_offset;
                cr.triangle_offset = desc.triangle_offset;
                cr.bounds_index = uint32_t(md.bounds.size());
                cr.owner_group = group_id;
                cr.refined_group = c.refined;
                cr.vertex_count = desc.vertex_count;
                cr.triangle_count = desc.triangle_count;
                cr.depth = uint8_t(group.depth);
                cr.reserved8 = 0;
                cr.flags = (c.refined < 0) ? pure::kClusterFlagLeaf : 0u;
                cr.reserved16 = 0;
                cr.reserved32 = 0;

                meshopt_Bounds b = meshopt_computeMeshletBounds(st.local_vertices.data(), st.local_triangles.data(),
                    triangle_count, st.positions, st.vertex_count, st.position_stride);

                pure::MeshletBounds mb{};
                mb.center[0] = b.center[0];
                mb.center[1] = b.center[1];
                mb.center[2] = b.center[2];
                // 保守半径：cluster 的替代误差计入剔除球（上游 bounds 不含 error，见 contract §3.5）
                mb.radius = b.radius + (c.bounds.error > 0.f && std::isfinite(c.bounds.error) ? c.bounds.error : 0.f);
                mb.cone_apex[0] = b.cone_apex[0];
                mb.cone_apex[1] = b.cone_apex[1];
                mb.cone_apex[2] = b.cone_apex[2];
                mb.cone_axis[0] = b.cone_axis[0];
                mb.cone_axis[1] = b.cone_axis[1];
                mb.cone_axis[2] = b.cone_axis[2];
                mb.cone_cutoff = b.cone_cutoff;
                mb.cone_axis_s8[0] = b.cone_axis_s8[0];
                mb.cone_axis_s8[1] = b.cone_axis_s8[1];
                mb.cone_axis_s8[2] = b.cone_axis_s8[2];
                mb.cone_cutoff_s8 = b.cone_cutoff_s8;

                if (!std::isfinite(mb.center[0]) || !std::isfinite(mb.center[1]) || !std::isfinite(mb.center[2]) || !std::isfinite(mb.radius))
                {
                    Fail(st, "cluster bounds are not finite");
                    return kDiscardedGroup;
                }

                md.descriptors.push_back(desc);
                md.lod_clusters.push_back(cr);
                md.bounds.push_back(mb);
                md.vertices.insert(md.vertices.end(), st.local_vertices.begin(), st.local_vertices.begin() + c.vertex_count);
                md.triangles.insert(md.triangles.end(), st.local_triangles.begin(), st.local_triangles.begin() + c.index_count);
                md.lod_members.push_back(first + uint32_t(i));

                ++st.stats->clusters;
                st.stats->tri_leaf += (c.refined < 0) ? uint32_t(triangle_count) : 0u;
            }

            md.lod_groups.push_back(gr);
            if (over_depth)
            {
                if (st.over_depth.size() <= size_t(group_id))
                    st.over_depth.resize(size_t(group_id) + 1, 0u);
                st.over_depth[size_t(group_id)] = 1u;
            }

            if (group.depth >= int(st.stats->levels))
                st.stats->levels = uint32_t(group.depth) + 1;

            return int(group_id);
        }

        // R1.2：按 M(g)/R(g) 的完整替代关系做闭包裁剪。
        //
        // 规则（design §0.3）：
        //   1) 超预算或超深度的组 g 不能作为粗表示 ⇒ 撤销 R(g)（它产出的全部粗 cluster）；
        //   2) 撤销 cluster c 后，c 的 owner 组 o 的成员集不再完整 ⇒ o 同样不能作为
        //      「完整简化输出」的来源，撤销 R(o)；
        //   3) 工作队列传播到稳定；原始叶永不被删除；
        //   4) 只剩成员为空的组才删除；随后按原顺序压紧 ID 并重写全部引用。
        //
        // 不做这一步的后果：运行时可能用「只保留了一部分粗输出」的组去替代细层，
        // 于是该区域既没有细层也没有完整粗层 —— 静默缺面（review 反例：投影覆盖 9216 → 8330）。
        static void PruneByReplacementClosure(BuildState& st)
        {
            pure::MeshletData& md = *st.md;
            ClusterLodStats& stats = *st.stats;
            const size_t group_count = md.lod_groups.size();
            const size_t cluster_count = md.lod_clusters.size();
            if (group_count == 0 || cluster_count == 0)
                return;

            const float budget = st.params->error;
            const bool budget_active = budget > 0.f && budget < FLT_MAX;

            // R(g)：组 g 简化出的全部粗 cluster
            std::vector<uint32_t> out_first(group_count + 1u, 0u);
            for (size_t c = 0; c < cluster_count; ++c)
            {
                const int32_t r = md.lod_clusters[c].refined_group;
                if (r >= 0 && size_t(r) < group_count)
                    ++out_first[size_t(r) + 1u];
            }
            for (size_t g = 0; g < group_count; ++g)
                out_first[g + 1u] += out_first[g];
            std::vector<uint32_t> out_list(out_first[group_count], 0u);
            {
                std::vector<uint32_t> cursor(out_first.begin(), out_first.end() - 1);
                for (size_t c = 0; c < cluster_count; ++c)
                {
                    const int32_t r = md.lod_clusters[c].refined_group;
                    if (r >= 0 && size_t(r) < group_count)
                        out_list[cursor[size_t(r)]++] = uint32_t(c);
                }
            }

            // 初始撤销集合：无法作为合法粗表示的组
            std::vector<uint8_t> revoked(group_count, 0u);
            std::vector<uint32_t> queue;
            for (size_t g = 0; g < group_count; ++g)
            {
                const bool over_depth = (g < st.over_depth.size() && st.over_depth[g] != 0u);
                const float e = md.lod_groups[g].error;
                const bool over_budget = budget_active && !(e >= 0.f && e <= budget);
                // R(g) 为空的组（vendor 停止/停滞）本来就是 terminal，撤销它没有副作用
                if ((over_depth || over_budget) && out_first[g + 1u] > out_first[g])
                {
                    revoked[g] = 1u;
                    ++stats.dropped_groups;
                    queue.push_back(uint32_t(g));
                }
            }

            std::vector<uint8_t> removed(cluster_count, 0u);
            while (!queue.empty())
            {
                const uint32_t g = queue.back();
                queue.pop_back();
                for (uint32_t q = out_first[g]; q < out_first[g + 1u]; ++q)
                {
                    const uint32_t c = out_list[q];
                    if (removed[c])
                        continue;
                    removed[c] = 1u;
                    const uint32_t o = md.lod_clusters[c].owner_group;
                    if (o < group_count && !revoked[o])
                    {
                        revoked[o] = 1u;
                        ++stats.dropped_groups;
                        queue.push_back(o);
                    }
                }
            }

            size_t removed_clusters = 0;
            for (size_t c = 0; c < cluster_count; ++c)
                if (removed[c])
                    ++removed_clusters;
            if (removed_clusters == 0)
                return; // 无需压紧

            stats.dropped_clusters += uint32_t(removed_clusters);

            // R1.1 的完整替代不变量：一个组的粗输出要么全部保留，要么全部撤销。
            // 部分是审查反例的根因（R(g) 只留下 2/5，g 仍被引用 ⇒ 运行时用不完整粗层替代细层 ⇒ 缺面）。
            for (size_t g = 0; g < group_count; ++g)
            {
                const uint32_t total = out_first[g + 1u] - out_first[g];
                if (total == 0)
                    continue;
                uint32_t gone = 0;
                for (uint32_t q = out_first[g]; q < out_first[g + 1u]; ++q)
                    gone += removed[out_list[q]] ? 1u : 0u;
                if (gone != 0u && gone != total)
                {
                    Fail(st, "prune left a group with a partial coarse replacement");
                    return;
                }
            }

            // 组存活：至少有一个成员未被删除
            std::vector<uint8_t> keep_group(group_count, 0u);
            for (size_t c = 0; c < cluster_count; ++c)
                if (!removed[c])
                    keep_group[md.lod_clusters[c].owner_group] = 1u;

            // 压紧：保留原顺序（组按创建顺序、组内按成员顺序），因此每组的 cluster 区间仍连续
            std::vector<uint32_t> new_cluster_id(cluster_count, UINT32_MAX);
            uint32_t next_cluster = 0;
            for (size_t c = 0; c < cluster_count; ++c)
                if (!removed[c])
                    new_cluster_id[c] = next_cluster++;

            std::vector<uint32_t> new_group_id(group_count, UINT32_MAX);
            uint32_t next_group = 0;
            for (size_t g = 0; g < group_count; ++g)
                if (keep_group[g])
                    new_group_id[g] = next_group++;

            pure::MeshletData out;
            out.lod_clusters.resize(next_cluster);
            out.bounds.resize(next_cluster);
            out.lod_groups.resize(next_group);
            out.vertices.clear();
            out.triangles.clear();

            for (size_t c = 0; c < cluster_count; ++c)
            {
                if (removed[c])
                    continue;
                const uint32_t dst = new_cluster_id[c];
                // 边界边表与 cluster 同序压紧（dst <= c，顺序保持 ⇒ 前移安全）
                if (c < st.cluster_protected_edges.size())
                    st.cluster_protected_edges[dst] = std::move(st.cluster_protected_edges[c]);
                if (c < st.cluster_vertices.size())
                    st.cluster_vertices[dst] = std::move(st.cluster_vertices[c]);
                const pure::ClusterRecord& src = md.lod_clusters[c];
                pure::ClusterRecord cr = src;
                cr.owner_group = new_group_id[src.owner_group];
                if (src.refined_group >= 0)
                {
                    const uint32_t rg = uint32_t(src.refined_group);
                    if (rg >= group_count || new_group_id[rg] == UINT32_MAX)
                    {
                        Fail(st, "prune left a cluster pointing at a removed group");
                        return;
                    }
                    cr.refined_group = int32_t(new_group_id[rg]);
                }
                // 顶点/三角形池同步压紧：被撤销 cluster 的数据不能留在池里，
                // 否则 §6.2「池被 cluster 恰好拼满」不再成立。
                cr.vertex_offset = uint32_t(out.vertices.size());
                out.vertices.insert(out.vertices.end(),
                    md.vertices.begin() + src.vertex_offset,
                    md.vertices.begin() + src.vertex_offset + src.vertex_count);
                cr.triangle_offset = uint32_t(out.triangles.size() / 3);
                out.triangles.insert(out.triangles.end(),
                    md.triangles.begin() + size_t(src.triangle_offset) * 3,
                    md.triangles.begin() + size_t(src.triangle_offset + src.triangle_count) * 3);
                cr.bounds_index = dst; // bounds 与 cluster 平行重建
                out.lod_clusters[dst] = cr;
                out.bounds[dst] = md.bounds[src.bounds_index];

                pure::MeshletDescriptor desc = md.descriptors[c];
                desc.vertex_offset = cr.vertex_offset;
                desc.triangle_offset = cr.triangle_offset;
                out.descriptors.push_back(desc);
            }

            if (!st.cluster_protected_edges.empty())
                st.cluster_protected_edges.resize(next_cluster);
            if (!st.cluster_vertices.empty())
                st.cluster_vertices.resize(next_cluster);

            // 组：重写成员区间与 cluster_first/limit，terminal/error 由 FinalizeGroups 重算
            for (size_t g = 0; g < group_count; ++g)
            {
                if (!keep_group[g])
                    continue;
                const pure::ClusterGroupRecord& src = md.lod_groups[g];
                pure::ClusterGroupRecord gr = src;
                gr.member_offset = uint32_t(out.lod_members.size());
                gr.member_count = 0;
                gr.cluster_first = UINT32_MAX;
                gr.cluster_limit = 0;
                for (size_t k = 0; k < src.member_count; ++k)
                {
                    const uint32_t c = md.lod_members[src.member_offset + k];
                    if (removed[c])
                        continue;
                    const uint32_t nc = new_cluster_id[c];
                    out.lod_members.push_back(nc);
                    ++gr.member_count;
                    if (gr.cluster_first == UINT32_MAX)
                        gr.cluster_first = nc;
                    ++gr.cluster_limit;
                }
                if (gr.member_count == 0)
                {
                    Fail(st, "prune produced an empty group");
                    return;
                }
                out.lod_groups[new_group_id[g]] = gr;
            }

            out.lod_leaf_ids.clear();
            for (uint32_t c = 0; c < next_cluster; ++c)
                if (out.lod_clusters[c].refined_group < 0)
                    out.lod_leaf_ids.push_back(c);

            md = std::move(out);

            // 报告：层级数按保留的组重算
            uint32_t levels = 0;
            for (const pure::ClusterGroupRecord& gr : md.lod_groups)
                levels = std::max(levels, uint32_t(gr.depth) + 1u);
            stats.levels = levels;
            stats.groups = uint32_t(md.lod_groups.size());
            stats.clusters = uint32_t(md.lod_clusters.size());
        }

        // terminal ⟺ 没有任何已存储 cluster 引用该组。
        static void FinalizeGroups(BuildState& st, ClusterLodStats& stats)
        {
            pure::MeshletData& md = *st.md;

            // 引用关系从最终 cluster 集合现算，不再依赖构建期的增量记录
            // （裁剪会删除 cluster，增量记录会立刻过期）
            std::vector<uint8_t> referenced(md.lod_groups.size(), 0u);
            for (const pure::ClusterRecord& cr : md.lod_clusters)
            {
                const int32_t r = cr.refined_group;
                if (r >= 0 && size_t(r) < referenced.size())
                    referenced[size_t(r)] = 1u;
            }

            for (size_t g = 0; g < md.lod_groups.size(); ++g)
            {
                pure::ClusterGroupRecord& gr = md.lod_groups[g];
                const bool terminal = (referenced[g] == 0u);
                if (terminal)
                {
                    gr.flags |= pure::kClusterGroupFlagTerminal;
                    // 契约：terminal 组「无更粗替代」，误差写成 FLT_MAX（与上游一致），
                    // 这样纯误差形式的剔除规则恒选中该层，不会在 DAG 顶部留下空洞。
                    gr.error = FLT_MAX;
                    ++stats.terminal_groups;
                }
                else
                {
                    // 被引用的组必须携带有限的累积误差；FLT_MAX 表示上游停滞，按契约不可作为可替换组
                    if (!(gr.error >= 0.f) || gr.error >= FLT_MAX)
                    {
                        Fail(st, "referenced group carries non-finite or stalled error");
                        return;
                    }
                    stats.error_max = std::max(stats.error_max, gr.error);
                    stats.error_mean += double(gr.error);
                    // 逐层误差阶梯：用于标定 lod_error（contract 第 1.1 节误差量级说明）
                    if (stats.depth_err.size() <= size_t(gr.depth))
                        stats.depth_err.resize(size_t(gr.depth) + 1, 0.f);
                    stats.depth_err[size_t(gr.depth)] = std::max(stats.depth_err[size_t(gr.depth)], gr.error);
                }
            }

            if (stats.groups > stats.terminal_groups)
                stats.error_mean /= double(stats.groups - stats.terminal_groups);

            // §6.13 由构造保证：生产组误差球必须覆盖它生产出的更粗 cluster。
            // meshoptimizer 的 clodGroup::simplified 球只界定「本组几何」，而简化出的粗
            // cluster 球可能略大（实测 FlightHelmet 超出 0.033），故按消费关系向外膨胀。
            // 膨胀方向是保守的：只会让 runtime 更早细化，不会产生空洞或重复。
            {
                float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
                float hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
                for (const pure::MeshletBounds& b : md.bounds)
                {
                    for (int k = 0; k < 3; ++k)
                    {
                        lo[k] = (std::min)(lo[k], b.center[k] - b.radius);
                        hi[k] = (std::max)(hi[k], b.center[k] + b.radius);
                    }
                }
                double extent = 0.0;
                for (int k = 0; k < 3; ++k)
                    extent += std::pow(double(hi[k] - lo[k]), 2.0);
                // 与 ClusterLodValidate 的自动容差同式
                const float eps = 1e-4f * static_cast<float>(std::sqrt(extent) + 1.0);

                for (const pure::ClusterRecord& cr : md.lod_clusters)
                {
                    if (cr.refined_group < 0 || size_t(cr.refined_group) >= md.lod_groups.size())
                        continue;
                    pure::ClusterGroupRecord& pr = md.lod_groups[uint32_t(cr.refined_group)];
                    if (pr.flags & pure::kClusterGroupFlagTerminal)
                        continue; // FLT_MAX 误差恒覆盖，无需膨胀
                    const pure::MeshletBounds& b = md.bounds[cr.bounds_index];
                    const double dx = double(b.center[0]) - double(pr.center[0]);
                    const double dy = double(b.center[1]) - double(pr.center[1]);
                    const double dz = double(b.center[2]) - double(pr.center[2]);
                    // 校验判据（§6.13）：dist + r(cluster) <= r(group) + 2*err(group) + eps
                    // ⇒ 组半径至少需要 need = dist + r - 2*err - eps。
                    //
                    // ⚠ 判据里**不能**再带一份 eps：旧实现写成 `need > radius + eps` 才膨胀、
                    // 且置为 `need + eps`，等价于允许「差 eps 以内就不补」，而校验器用同一个 eps
                    // ⇒ 恰好留下 0..eps 的负 slack。实测大模型报
                    // `超出 0.0312687（dist=22.3705 r=67.6282，组球 r=74.892 err=7.46117）`：
                    // need = 89.9987-14.92234-0.1531 = 74.9233 > 74.892，只因 74.9233 <= 74.892+eps
                    // 被跳过。现在只要 need 超过现有半径就补到 need + eps，保证校验器 slack >= eps。
                    const double need = std::sqrt(dx * dx + dy * dy + dz * dz) + double(b.radius)
                        - 2.0 * double(pr.error) - double(eps);
                    if (need > double(pr.radius))
                    {
                        pr.radius = float(need) + eps; // 留一份容差，避免 float 舍入卡在边界
                        ++stats.dilated_groups;
                    }
                }

                // §6.13 自证：膨胀后必须对所有非叶 cluster 严格成立（不再依赖校验器代劳）。
                for (const pure::ClusterRecord& cr : md.lod_clusters)
                {
                    if (cr.refined_group < 0 || size_t(cr.refined_group) >= md.lod_groups.size())
                        continue;
                    const pure::ClusterGroupRecord& pr = md.lod_groups[uint32_t(cr.refined_group)];
                    if (pr.flags & pure::kClusterGroupFlagTerminal)
                        continue;
                    const pure::MeshletBounds& b = md.bounds[cr.bounds_index];
                    const double dx = double(b.center[0]) - double(pr.center[0]);
                    const double dy = double(b.center[1]) - double(pr.center[1]);
                    const double dz = double(b.center[2]) - double(pr.center[2]);
                    const double slack = double(pr.radius) + 2.0 * double(pr.error) + double(eps)
                        - (std::sqrt(dx * dx + dy * dy + dz * dz) + double(b.radius));
                    if (slack < 0.0)
                    {
                        Fail(st, "dilated group sphere still misses its produced cluster bounds");
                        return;
                    }
                }
            }

            // 引用完整性（廉价自检，B7 有完整校验器）
            for (size_t i = 0; i < md.lod_clusters.size(); ++i)
            {
                const pure::ClusterRecord& cr = md.lod_clusters[i];
                if (cr.owner_group >= md.lod_groups.size())
                {
                    Fail(st, "cluster owner_group out of range");
                    return;
                }
                if (cr.refined_group != pure::kClusterGroupNoneFile && cr.refined_group >= md.lod_groups.size())
                {
                    Fail(st, "cluster refined_group out of range");
                    return;
                }
                if (cr.refined_group == uint32_t(kDiscardedGroup))
                {
                    Fail(st, "cluster references a discarded group");
                    return;
                }
            }

            // 叶子 id 升序（存储顺序即 depth 递增，叶子恒在最前，仍显式排序保证 ABI 约定）
            md.lod_leaf_ids.clear();
            for (size_t i = 0; i < md.lod_clusters.size(); ++i)
                if (md.lod_clusters[i].refined_group < 0)
                    md.lod_leaf_ids.push_back(uint32_t(i));

            // 最粗 cut = 所有 terminal 组（DAG 顶层）的 cluster 集合。
            // terminal 组无更粗替代，其 cluster 覆盖各自区域且互不重叠，构成一次合法 cut；
            // 误差阈值再高也不会比它更省，故 tri_lowest 是该资产可达到的最小三角数。
            // 注意与 cluster.refined_group 方向无关：refined_group 指向更细的子组，顶层判定只看组级引用关系。
            for (size_t i = 0; i < md.lod_clusters.size(); ++i)
            {
                const pure::ClusterRecord& cr = md.lod_clusters[i];
                if (md.lod_groups[cr.owner_group].flags & pure::kClusterGroupFlagTerminal)
                    stats.tri_lowest += cr.triangle_count;
            }
            // 以 lod_error 为阈值时的 cut 开销：runtime 剔除规则的离线全扫描等价形式（contract 第 2/8.2 节）。
            // group.error =「本组简化出的更粗 cluster 的累计误差」（上游 clodGroup::simplified 语义），
            // terminal 组写 FLT_MAX 表示无更粗替代，故规则可纯用误差表达：
            //   渲染 cluster x ⟺ error(owner(x)) > threshold ∧ (x.refined == none ∨ error(x.refined) <= threshold)
            const float threshold = st.params->error;
            for (size_t i = 0; i < md.lod_clusters.size(); ++i)
            {
                const pure::ClusterRecord& cr = md.lod_clusters[i];
                if (!(md.lod_groups[cr.owner_group].error > threshold))
                    continue; // 更粗替代在预算内，本 cluster 不渲染
                if (cr.refined_group != pure::kClusterGroupNoneFile &&
                    !(md.lod_groups[cr.refined_group].error <= threshold))
                    continue; // 自身误差超预算，回落到更细的一层
                stats.tri_budget += cr.triangle_count;
            }
        }

        static clodConfig MakeConfig(const pure::ClusterLodParams& params)

        {
            clodConfig config = clodDefaultConfig(pure::kMaxClusterTriangles);

            if (params.dgf_mode)
            {
                config.max_vertices = std::min<size_t>(params.dgf_cluster_max_vertices, pure::kMaxClusterVertices);
                config.max_triangles = std::min<size_t>(params.dgf_cluster_max_triangles, pure::kMaxClusterTriangles);
                config.min_triangles = std::max<size_t>(1, config.max_triangles / 3);
            }
            else
            {
                config.max_vertices = pure::kMaxClusterVertices;
                config.max_triangles = pure::kMaxClusterTriangles;
            }
            if (params.min_triangles > 0)
                config.min_triangles = size_t(params.min_triangles);

            config.partition_spatial = true;
            config.partition_sort = false;
            config.partition_size = size_t(params.group_size);

            config.cluster_spatial = false;
            config.cluster_fill_weight = 0.f;
            config.cluster_split_factor = 2.0f;

            config.optimize_clusters = true;
            config.optimize_clusters_level = 1;
            config.optimize_bounds = true;

            config.simplify_ratio = params.reduction;
            // 上游「停滞」判定门限：简化结果体积 > 合并体积*0.85 视为无法继续压缩 -> 该组终态。
            // 因此 lod_reduction 必须显著小于 0.85，否则每个 depth-0 组都直接终态（DAG 退化为单层）；
            // 反过来放大该门限会让压缩链永不收敛（实测 reduction>=0.9 时 240s 不结束），故在参数校验里限制上限。
            config.simplify_threshold = 0.85f;
            config.simplify_error_merge_previous = 1.0f;
            config.simplify_error_merge_additive = 0.0f;
            config.simplify_error_factor_sloppy = 2.0f;
            config.simplify_error_edge_limit = 0.f;
            config.simplify_error_clamped = true;
            // permissive 允许跨属性接缝简化，因此必须配合 attribute_protect_mask（见上）标记接缝；
            // 关闭 permissive 会让简化器无法处理缝合网格，粗层误差反而暴涨（实测 0.587 -> 见 §1.1）。
            config.simplify_permissive = true;
            config.simplify_fallback_permissive = false; // 已是主路径，无需回退
            // contract §1.1：上游默认 true，此处按契约关闭。sloppy 回退会跨属性接缝重连顶点，
            // 在 oct 法线 / UV 接缝处产生可见跳变；关闭后无法严格简化的层级被判为停滞（terminal），
            // 结构仍然封闭，由报告 levels / tri_lowest 暴露"约不粗"的事实。
            config.simplify_fallback_sloppy = false;
            config.simplify_regularize = false;
            config.simplify_preserve_folds = false;
            config.simplify_dilate_borders = false; // 会就地改写 positions

            return config;
        }
    } // namespace

    bool BuildClusterDag(const float* positions, uint32_t vertex_count, uint32_t position_stride,
        const uint32_t* indices, uint32_t triangle_count,
        const std::vector<GeometryAttribute>* attributes,
        const pure::ClusterLodParams& params,
        pure::MeshletData& md, ClusterLodStats& stats, std::string& error,
        const pure::SkinStream* skin)
    {
        error.clear();
        stats = ClusterLodStats{};

        if (!params.enabled)
        {
            error = "BuildClusterDag requires enabled params";
            return false;
        }
        if (skin && (skin->vertex_count != vertex_count
            || skin->joints_per_vertex != 4
            || skin->joints.size() < size_t(vertex_count) * 4u
            || skin->weights.size() < size_t(vertex_count) * 4u))
        {
            error = "invalid skin stream for cluster LOD";
            return false;
        }
        if (!positions || vertex_count == 0 || !indices || triangle_count == 0
            || position_stride < 3 * sizeof(float) || position_stride > 256 || position_stride % sizeof(float) != 0)
        {
            error = "invalid geometry input for cluster LOD";
            return false;
        }
        // 上限来自 MakeConfig 的「停滞」门限 0.85：lod_reduction >= 0.85 时每个 depth-0 组都被判为停滞，
        // DAG 退化为单层（实测 DamagedHelmet: reduction=0.9 -> levels=1 / dropped=0/0），静默失去 LOD 意义。
        if (params.reduction <= 0.f || params.reduction >= 0.8f)
        {
            error = "lod_reduction must be in (0, 0.8): per-level target ratio too close to 1 makes the simplifier consider every group stuck (no coarser levels are built)";
            return false;
        }
        if (params.group_size < 1 || params.group_size > 1024)
        {
            error = "lod_group_size must be in [1, 1024]";
            return false;
        }
        if (params.min_triangles < 0 || params.min_triangles >= int(pure::kMaxClusterTriangles))
        {
            error = "lod_min_triangles must be < 124";
            return false;
        }
        // lod_error <= 0（默认 -1）= 自动模式：不做离线裁剪，保留完整 DAG（等价于阈值无穷大）。
        // 理由：lod_error 是「位置+属性」合并的局部空间绝对误差，绝对值无法跨模型迁移；
        // 而运行时（阶段 C）会按实例像素误差（design 8.2）自行选层，离线阈值只是省内存/省构建时间的裁剪手段。
        // 终态组用 FLT_MAX 表达「无更粗替代」，所以阈值必须严格小于它，否则顶层无任何 cluster 满足剔除规则。
        pure::ClusterLodParams clamped = params;
        stats.error_used = params.error;

        int depth_limit = 255;
        if (params.max_depth > 0 && params.max_depth < depth_limit)
            depth_limit = params.max_depth;

        std::vector<float> decoded;
        if (attributes && !attributes->empty())
            DecodeAttributes(*attributes, vertex_count, decoded, stats);

        md = pure::MeshletData{};

        BuildState st;
        st.positions = positions;
        st.position_stride = position_stride;
        const size_t position_step = position_stride / sizeof(float);
        st.vertex_count = vertex_count;
        st.params = &clamped;
        st.md = &md;
        st.stats = &stats;
        st.depth_limit = depth_limit;
        st.local_vertices.reserve(pure::kMaxClusterVertices);
        st.local_triangles.reserve(pure::kMaxClusterTriangles * 3);
        st.chain_debug = (std::getenv("ULRE_CLOD_CHAIN_DEBUG") != nullptr);

        clodConfig config = MakeConfig(clamped);

        // 报告用：局部 AABB 对角线长度。lod_error 是局部空间绝对误差，给出尺度才能判断量级是否合理。
        {
            float lo[3] = { FLT_MAX, FLT_MAX, FLT_MAX };
            float hi[3] = { -FLT_MAX, -FLT_MAX, -FLT_MAX };
            for (uint32_t v = 0; v < vertex_count; ++v)
            {
                for (int a = 0; a < 3; ++a)
                {
                    const float x = positions[v * position_step + a];
                    if (!std::isfinite(x))
                        continue;
                    lo[a] = std::min(lo[a], x);
                    hi[a] = std::max(hi[a], x);
                }
            }
            float d2 = 0.f;
            for (int a = 0; a < 3; ++a)
            {
                const float e = hi[a] - lo[a];
                if (e > 0.f)
                    d2 += e * e;
            }
            stats.extent = std::sqrt(d2);
        }

        if (params.error <= 0.f || !std::isfinite(params.error))
        {
            clamped.error = FLT_MAX * 0.5f; // 自动：离线不裁剪，保留完整 DAG
            stats.error_auto = true;
        }
        else
        {
            clamped.error = params.error;
            stats.error_auto = false;
        }
        if (!(clamped.error < FLT_MAX * 0.5f))
            clamped.error = FLT_MAX * 0.5f;
        stats.error_used = clamped.error;

        clodMesh mesh = {};
        mesh.indices = indices;
        mesh.index_count = triangle_count * 3;
        mesh.vertex_count = vertex_count;
        mesh.vertex_positions = positions;
        mesh.vertex_positions_stride = position_stride;
        mesh.vertex_attributes = decoded.empty() ? nullptr : decoded.data();
        mesh.vertex_attributes_stride = stats.attr_components ? sizeof(float) * stats.attr_components : 0;

        // R2：开放边 / 非流形边的源顶点锁。
        //
        // vendor 的 lockBoundary 只锁「被不同组共享」的顶点；源网格自身的开放边界
        // （单侧没有邻接面的边）不在它的保护范围内，简化时会被缩短，
        // 于是同一侧边界在细层和粗层落点不同 —— 斜视角可见裂缝/T-junction。
        // 这里按源拓扑统计无向边出现次数：1 = 开放边，> 2 = 非流形；
        // 端点一律锁死（Lock），clodBuild 每层都会把 vertex_lock OR 进 locks（clusterlod.h:442-443）。
        std::vector<unsigned char> vertex_lock;
        {
            // 位置同一性映射：与 clodBuild 内部（锁传播/顶点合并）同一套口径。
            // 位置完全相同的重复顶点（属性接缝）在简化里必然合并，因此边链对拍必须按
            // 规范顶点（canonical）比较，否则「同位置双顶点之间那条退化边消失」会被误判为断裂。
            st.position_remap.assign(vertex_count, 0u);
            if (vertex_count > 0)
                meshopt_generatePositionRemap(st.position_remap.data(), positions, vertex_count, position_stride);

            std::vector<uint32_t> edge_keys;
            edge_keys.reserve(size_t(triangle_count) * 3u);
            const size_t index_total = size_t(triangle_count) * 3u;
            size_t degenerate_triangles = 0;
            for (size_t i = 0; i + 2 < index_total; i += 3)
            {
                const uint32_t tri[3] = { indices[i], indices[i + 1], indices[i + 2] };

                // 退化三角形（任两个角点**同位置**）必须整体跳过：
                // meshopt 在简化前会把同位置顶点归并成索引相同 ⇒ 该三角形面积为零、被直接剔除，
                // 于是只被它引用的顶点/边必然消失（实测 seam 网格：tri=(25996,25997,237)，
                // 25997 与 237 同位置，三个点都已 Lock，简化仍把它丢掉 ⇒ 6.24 误报）。
                // 零面积三角形不构成边界，所以它既不该产生锁，也不该计入开放边统计
                // （否则它会把邻居真实边界边的 count 从 1 抬到 2，反而漏锁）。
                {
                    bool degenerate = false;
                    for (int k = 0; k < 3 && !degenerate; ++k)
                    {
                        const uint32_t a = st.position_remap[tri[k]];
                        const uint32_t b = st.position_remap[tri[(k + 1) % 3]];
                        degenerate = (a == b);
                    }
                    if (degenerate)
                    {
                        ++degenerate_triangles;
                        continue;
                    }
                }

                for (int k = 0; k < 3; ++k)
                {
                    uint32_t a = tri[k];
                    uint32_t b = tri[(k + 1) % 3];
                    if (a > b)
                    {
                        const uint32_t t = a;
                        a = b;
                        b = t;
                    }
                    edge_keys.push_back(a);
                    edge_keys.push_back(b);
                }
            }
            std::vector<uint32_t> order(edge_keys.size() / 2u);
            for (uint32_t e = 0; e < uint32_t(order.size()); ++e)
                order[e] = e;
            const uint32_t* keys = edge_keys.data();
            std::sort(order.begin(), order.end(), [keys](uint32_t x, uint32_t y)
            {
                const uint64_t kx = (uint64_t(keys[x * 2u]) << 32) | keys[x * 2u + 1u];
                const uint64_t ky = (uint64_t(keys[y * 2u]) << 32) | keys[y * 2u + 1u];
                return kx < ky;
            });

            vertex_lock.assign(vertex_count, 0u);
            std::vector<uint64_t> protected_edges; // R2 后续：与 vertex_lock 同一判据（count != 2）
            stats.degenerate_triangles = uint32_t(degenerate_triangles);
            size_t i = 0;
            while (i < order.size())
            {
                const uint32_t e = order[i];
                const uint32_t a = keys[e * 2u];
                const uint32_t b = keys[e * 2u + 1u];
                size_t j = i + 1;
                while (j < order.size())
                {
                    const uint32_t f = order[j];
                    if (keys[f * 2u] != a || keys[f * 2u + 1u] != b)
                        break;
                    ++j;
                }
                const size_t count = j - i;
                if (count != 2u && a < vertex_count && b < vertex_count)
                {
                    vertex_lock[a] |= meshopt_SimplifyVertex_Lock;
                    vertex_lock[b] |= meshopt_SimplifyVertex_Lock;

                    uint64_t key = 0;
                    if (MakePositionEdgeKey(st.position_remap, a, b, key))
                        protected_edges.push_back(key);
                }
                i = j;
            }

            // meshoptimizer 的硬要求（meshoptimizer.h 对 simplifySloppy 的 vertex_lock 说明）：
            // 「同一位置的所有顶点必须**一致**地置 1」。若只锁原始顶点而它的规范化顶点（position
            // remap 的代表）没被锁，简化器会从这个代表顶点下刀，整个位置随之消失 ⇒ 边界边丢失
            // （实测：带 UV 接缝的 160×160 网格在 group #3 丢掉 (237,25996)）。
            // remap 把每个等价类映到同一代表，故「代表 ← 成员」+「成员 ← 代表」两遍即闭合等价类。
            if (!st.position_remap.empty())
            {
                for (uint32_t v = 0; v < vertex_count; ++v)
                    if (vertex_lock[v])
                        vertex_lock[st.position_remap[v]] |= vertex_lock[v];
                for (uint32_t v = 0; v < vertex_count; ++v)
                    vertex_lock[v] |= vertex_lock[st.position_remap[v]];
            }

            // 同一无向边可能出现多次（非流形）；对拍只需要集合
            std::sort(protected_edges.begin(), protected_edges.end());
            protected_edges.erase(std::unique(protected_edges.begin(), protected_edges.end()), protected_edges.end());
            st.protected_edges.swap(protected_edges);
            stats.locked_edges = uint32_t(st.protected_edges.size());

            // R2 加固（2026-12-02）：**只锁边的两个端点不足以保证这条边存活**。
            // 边界边只有 1 个相邻三角形 (a,b,x)：a、b 虽不可折叠，但 x 可以折叠进 a 或 b，
            // 使三角形退化成 (a,b,a)/(a,b,b) 被删除 ⇒ 这条边随三角形一起消失（粗层链路缩短）。
            // 因此凡含被锁边的三角形，三个角点全部锁定 ⇒ 谁都不能被折叠走 ⇒ 三角形与边在每层都保留，
            // 6.24 的判据由构造成立。代价是边界一环更保守（§0.4「不以压缩率换接缝」）。
            // 可用 --lod-boundary-lock=triangles 开启（默认 edges：实测本仓库回归资产 bmiss=0，
            // 而三角形级锁定会让最粗层 160→386 三角形，故不默认为它付压缩率代价）。
            if ((!st.params || st.params->boundary_lock_triangles) && !st.protected_edges.empty())
            {
                for (size_t t = 0; t + 2 < index_total; t += 3)
                {
                    bool touches = false;
                    for (int e = 0; e < 3 && !touches; ++e)
                    {
                        uint64_t key = 0;
                        if (!MakePositionEdgeKey(st.position_remap, indices[t + size_t(e)],
                                                 indices[t + size_t(e == 2 ? 0 : e + 1)], key))
                            continue;
                        touches = std::binary_search(st.protected_edges.begin(), st.protected_edges.end(), key);
                    }
                    if (!touches)
                        continue;

                    for (int e = 0; e < 3; ++e)
                    {
                        const uint32_t v = indices[t + size_t(e)];
                        if (v < vertex_count)
                            vertex_lock[v] |= meshopt_SimplifyVertex_Lock;
                    }
                }

                // 三角形锁定后新增的顶点也要按位置等价类闭合（meshopt 的硬要求）
                for (uint32_t v = 0; v < vertex_count; ++v)
                    if (vertex_lock[v])
                        vertex_lock[st.position_remap[v]] |= vertex_lock[v];
                for (uint32_t v = 0; v < vertex_count; ++v)
                    vertex_lock[v] |= vertex_lock[st.position_remap[v]];
            }

            // 蒙皮感知粗层保护：与关节/权重边界相邻的三角形整三角锁定。
            // 与边界锁同一口径：只锁边端点不足以阻止第三角点被折叠带走三角形，
            // 故整三角锁死；同一位置等价类必须同步锁定（meshoptimizer 硬要求）。
            if (skin)
            {
                bool has_skin_seam = false;
                for (size_t t = 0; t + 2 < index_total; t += 3)
                {
                    const uint32_t a = indices[t];
                    const uint32_t b = indices[t + 1];
                    const uint32_t c = indices[t + 2];
                    if (a >= vertex_count || b >= vertex_count || c >= vertex_count)
                        continue;
                    if (!SkinEdgeIsSeam(*skin, a, b)
                        && !SkinEdgeIsSeam(*skin, b, c)
                        && !SkinEdgeIsSeam(*skin, c, a))
                        continue;
                    vertex_lock[a] |= meshopt_SimplifyVertex_Lock;
                    vertex_lock[b] |= meshopt_SimplifyVertex_Lock;
                    vertex_lock[c] |= meshopt_SimplifyVertex_Lock;
                    has_skin_seam = true;
                }
                if (has_skin_seam)
                {
                    for (uint32_t v = 0; v < vertex_count; ++v)
                        if (vertex_lock[v])
                            vertex_lock[st.position_remap[v]] |= vertex_lock[v];
                    for (uint32_t v = 0; v < vertex_count; ++v)
                        vertex_lock[v] |= vertex_lock[st.position_remap[v]];
                }
            }

            for (size_t v = 0; v < vertex_lock.size(); ++v)
                if (vertex_lock[v])
                    ++stats.locked_vertices;
        }
        mesh.vertex_lock = vertex_lock.empty() ? nullptr : vertex_lock.data();
        st.vertex_lock = mesh.vertex_lock;
        st.vertex_lock_count = vertex_count;

        mesh.attribute_count = stats.attr_components;
        // 保护所有属性分量的不连续（UV 接缝、法线八面体接缝、顶点色断口）。
        // clodBuild 会把位置重合但属性不同的顶点标记为 protect，permissive 简化即不会跨缝焊接。
        mesh.attribute_protect_mask = stats.attr_components ? ((1u << stats.attr_components) - 1u) : 0u;

        std::vector<float> weights;
        if (stats.attr_components)
        {
            // 0.5 与上游 demo/nanite.cpp 一致：法线/UV 的归一化跳变（可达 1~2）若以 1.0 计入误差，
            // 会淹没位置误差，使 lod_error 不再是几何量纲。
            weights.assign(stats.attr_components, 0.5f);
            mesh.attribute_weights = weights.data();
        }

        clodBuild(config, mesh, &st, &ClusterOutputCallback);

        if (st.failed)
        {
            error = st.message;
            return false;
        }
        if (md.lod_groups.empty() || md.descriptors.empty())
        {
            error = "cluster LOD build produced no groups";
            return false;
        }

        stats.groups = uint32_t(md.lod_groups.size());

        // R1.2：构建期不做裁剪；在这里按 M(g)/R(g) 关系整体撤销超预算/超深度的组，
        // 保证文件里的每个非 terminal 组都持有**完整**的粗表示。
        PruneByReplacementClosure(st);
        if (st.failed)
        {
            error = st.message;
            return false;
        }

        FinalizeGroups(st, stats);
        if (st.failed)
        {
            error = st.message;
            return false;
        }

        // R2 后续（contract §6.24）：边界链对拍。被锁源边在每层粗表示里都必须完整保留，
        // 否则细层仍在、粗层跨过去 ⇒ T-junction / 裂缝。
        if (!st.protected_edges.empty())
        {
            BoundaryChainReport bc;
            std::string chain_error;
            if (!VerifyBoundaryChains(md, st.cluster_protected_edges, bc, chain_error))
            {                if (st.chain_debug)
                {
                    // ULRE_CLOD_CHAIN_DEBUG=1：定位「端点是否还在」——决定是锁失效还是三角化变化。
                    const uint32_t g = bc.failed_group;
                    auto in_set = [](const std::vector<uint32_t>& set, uint32_t v)
                    {
                        return std::binary_search(set.begin(), set.end(), v) ? 1 : 0;
                    };
                    uint32_t member_clusters = 0, coarse_clusters = 0;
                    uint32_t in_member_a = 0, in_member_b = 0, in_coarse_a = 0, in_coarse_b = 0;
                    if (g < md.lod_groups.size())
                    {
                        const pure::ClusterGroupRecord& gr = md.lod_groups[g];
                        member_clusters = gr.member_count;
                        for (uint32_t m = 0; m < gr.member_count; ++m)
                        {
                            const uint32_t c = md.lod_members[size_t(gr.member_offset) + m];
                            if (c >= st.cluster_vertices.size())
                                continue;
                            in_member_a |= in_set(st.cluster_vertices[c], bc.failed_edge_a);
                            in_member_b |= in_set(st.cluster_vertices[c], bc.failed_edge_b);
                        }
                    }
                    for (uint32_t c = 0; c < md.lod_clusters.size(); ++c)
                    {
                        if (md.lod_clusters[c].refined_group != int32_t(g))
                            continue;
                        ++coarse_clusters;
                        if (c >= st.cluster_vertices.size())
                            continue;
                        in_coarse_a |= in_set(st.cluster_vertices[c], bc.failed_edge_a);
                        in_coarse_b |= in_set(st.cluster_vertices[c], bc.failed_edge_b);
                    }
                    const uint32_t lock_a = (st.vertex_lock && bc.failed_edge_a < st.vertex_lock_count)
                        ? uint32_t(st.vertex_lock[bc.failed_edge_a]) : 0u;
                    const uint32_t lock_b = (st.vertex_lock && bc.failed_edge_b < st.vertex_lock_count)
                        ? uint32_t(st.vertex_lock[bc.failed_edge_b]) : 0u;
                    std::fprintf(stderr,
                        "[ChainDebug] group=%u members=%u coarse=%u edge=(%u,%u) locks=(%u,%u) "
                        "in_members=(%u,%u) in_coarse=(%u,%u)\n",
                        g, member_clusters, coarse_clusters,
                        bc.failed_edge_a, bc.failed_edge_b, lock_a, lock_b,
                        in_member_a, in_member_b, in_coarse_a, in_coarse_b);

                    // 同位置孪生顶点：若粗层用孪生 id 而不是报告里的那个，说明是「按位置等价性
                    // 未归并」造成的假红，而不是真的丢边。
                    auto report_twins = [&](uint32_t v, const char* tag)
                    {
                        if (!st.positions || v >= vertex_count)
                            return;
                        uint32_t twins = 0, twins_in_coarse = 0;
                        for (uint32_t u = 0; u < vertex_count; ++u)
                        {
                            if (u == v)
                                continue;
                            if (std::memcmp(st.positions + u * position_step, st.positions + v * position_step,
                                            sizeof(float) * 3) != 0)
                                continue;
                            ++twins;
                            for (uint32_t c = 0; c < md.lod_clusters.size(); ++c)
                            {
                                if (md.lod_clusters[c].refined_group != int32_t(g)
                                    || c >= st.cluster_vertices.size())
                                    continue;
                                if (in_set(st.cluster_vertices[c], u))
                                {
                                    ++twins_in_coarse;
                                    break;
                                }
                            }
                        }
                        std::fprintf(stderr,
                            "[ChainDebug]   %s=%u pos=(%.4f,%.4f,%.4f) twins=%u twins_in_coarse=%u\n",
                            tag, v,
                            double(st.positions[v * position_step]), double(st.positions[v * position_step + 1]),
                            double(st.positions[v * position_step + 2]), twins, twins_in_coarse);
                    };
                    report_twins(bc.failed_edge_a, "a");
                    report_twins(bc.failed_edge_b, "b");
                    std::fflush(stderr);
                }

                // 告警模式（--lod-boundary-check=warn）：把缺口计入报告后继续，
                // 供「已知缺口未修好、但必须先出资产」的场景使用。默认仍是硬门禁。
                if (st.params && !st.params->boundary_check_strict)
                {
                    stats.bchain_missing += bc.edges_missing;
                    stats.bchain_groups = bc.groups_checked;
                }
                else
                {
                    Fail(st, chain_error.c_str());
                    error = st.message;
                    return false;
                }
            }
            else
            {
                stats.bchain_groups = bc.groups_checked;
            }
        }

        stats.leaf_clusters = uint32_t(md.lod_leaf_ids.size());
        if (stats.tri_leaf != triangle_count)
        {
            error = "leaf clusters do not cover the source triangles exactly once";
            return false;
        }

        if (params.target_triangles > 0)
        {
            stats.target_met = (stats.tri_lowest <= uint32_t(params.target_triangles));
            if (!stats.target_met && params.strict_target)
            {
                error = "coarsest LOD cut exceeds lod_target_triangles (strict_target)";
                return false;
            }
        }

        // §6.17/§6.19 需要 cut 阈值，而阈值不写入文件（§3.1 无该字段），故在构建期闭合：
        // 以实际生效的 error_used 做一次全量扫描，确认离线预裁剪与运行时选择规则一致。
        {
            ClusterDagValidateOptions vo;
            vo.cut_threshold = stats.error_used;
            vo.source_indices = indices;
            vo.source_triangle_count = triangle_count;
            vo.geometry_vertex_count = vertex_count;
            std::string verr;
            if (!ValidateClusterDag(md, vo, verr))
            {
                error = "built cluster DAG violates contract: " + verr;
                return false;
            }
        }

        // B7：CPU 全扫描 cut oracle（独立实现，与上面的规则校验互为对拍）。
        // 它逐个阈值重建 cut 并验证「每个叶子恰好被一个选中 cluster 覆盖」，
        // 同时核对 tri_budget 统计与相机口径下的远/近行为。
        {
            ClusterLodOracleReport ore;
            std::string oerr;
            if (!RunClusterLodOracleSelfCheck(md, stats.depth_err, stats.error_used,
                stats.error_auto, stats.tri_budget, ore, oerr))
            {
                error = "cluster LOD oracle rejected the DAG: " + oerr;
                return false;
            }
            stats.oracle = ore.text;
        }

        return true;
    }

    bool SynthesizeLeafOnlyDag(pure::MeshletData& md, std::string& error)
    {
        error.clear();

        if (md.descriptors.size() != md.bounds.size())
        {
            error = "meshlet descriptors and bounds are out of sync";
            return false;
        }
        if (md.descriptors.empty())
        {
            md.lod_clusters.clear();
            md.lod_groups.clear();
            md.lod_members.clear();
            md.lod_leaf_ids.clear();
            return true;
        }

        md.lod_clusters.clear();
        md.lod_groups.clear();
        md.lod_members.clear();
        md.lod_leaf_ids.clear();
        md.lod_clusters.reserve(md.descriptors.size());
        md.lod_groups.reserve(md.descriptors.size());
        md.lod_members.reserve(md.descriptors.size());
        md.lod_leaf_ids.reserve(md.descriptors.size());

        for (size_t i = 0; i < md.descriptors.size(); ++i)
        {
            const pure::MeshletDescriptor& desc = md.descriptors[i];
            const pure::MeshletBounds& mb = md.bounds[i];

            if (!std::isfinite(mb.center[0]) || !std::isfinite(mb.center[1]) || !std::isfinite(mb.center[2]) || !std::isfinite(mb.radius))
            {
                error = "meshlet bounds are not finite";
                return false;
            }

            pure::ClusterRecord cr{};
            cr.vertex_offset = desc.vertex_offset;
            cr.triangle_offset = desc.triangle_offset;
            cr.bounds_index = uint32_t(i);
            cr.owner_group = uint32_t(i);
            cr.refined_group = pure::kClusterGroupNoneFile;
            cr.vertex_count = desc.vertex_count;
            cr.triangle_count = desc.triangle_count;
            cr.depth = 0;
            cr.reserved8 = 0;
            cr.flags = pure::kClusterFlagLeaf;
            cr.reserved16 = 0;
            cr.reserved32 = 0;
            md.lod_clusters.push_back(cr);

            pure::ClusterGroupRecord gr{};
            gr.depth = 0;
            gr.member_offset = uint32_t(i);
            gr.member_count = 1;
            gr.flags = pure::kClusterGroupFlagTerminal;
            gr.center[0] = mb.center[0];
            gr.center[1] = mb.center[1];
            gr.center[2] = mb.center[2];
            gr.radius = mb.radius;
            gr.error = FLT_MAX; // terminal：无更粗替代，纯误差形式的剔除规则据此恒选中本层
            gr.cluster_first = uint32_t(i);
            gr.cluster_limit = 1;
            gr.reserved32 = 0;
            md.lod_groups.push_back(gr);

            md.lod_members.push_back(uint32_t(i));
            md.lod_leaf_ids.push_back(uint32_t(i));
        }

        return true;
    }

    std::string FormatBuildReport(uint32_t mesh_index, const ClusterLodStats& stats)
    {
        // 单行、可 grep；字段顺序与 ClusterLodStats 一致（contract 第 7 节）。
        const char* note = "ok";
        if (stats.levels < 2)
            note = "leafonly"; // 误差预算过紧或网格过小：DAG 退化，LOD 实际不生效
        else if (!stats.target_met)
            note = "target_over"; // 最粗 cut 仍超过 lod_target_triangles
        else if (stats.attr_skipped)
            note = "attr_partial"; // 有属性未参与误差度量

        char buf[512];
        std::string ladder; // 逐层→更粗一次的累计误差阶梯，供 lod_error 标定
        for (size_t d = 0; d < stats.depth_err.size(); ++d)
        {
            char e32[32];
            std::snprintf(e32, sizeof(e32), "%s%.4g", d ? "/" : "", double(stats.depth_err[d]));
            ladder += e32;
        }
        char thr[32];
        if (stats.error_auto)
            std::snprintf(thr, sizeof(thr), "auto");
        else
            std::snprintf(thr, sizeof(thr), "%.4g", double(stats.error_used));
        std::snprintf(buf, sizeof(buf),
            "[ClusterLOD] mesh#%u levels=%u clusters=%u leaf=%u groups=%u terminal=%u dropped=%u/%u dil=%u locked=%u "
            "bopen=%u bchain=%u bmiss=%u deg=%u "
            "tri_leaf=%u tri_lowest=%u tri_cut=%u ext=%.4g thr=%s derr=%s err_max=%.6g err_mean=%.6g "
            "attr=%u/%u comp=%u target=%s note=%s",
            mesh_index, stats.levels, stats.clusters, stats.leaf_clusters, stats.groups,
            stats.terminal_groups, stats.dropped_groups, stats.dropped_clusters, stats.dilated_groups,
            stats.locked_vertices, stats.locked_edges, stats.bchain_groups, stats.bchain_missing,
            stats.degenerate_triangles,
            stats.tri_leaf, stats.tri_lowest, stats.tri_budget, stats.extent, thr,
            ladder.empty() ? "-" : ladder.c_str(),
            stats.error_max, stats.error_mean,
            stats.attr_used, stats.attr_used + stats.attr_skipped, stats.attr_components,
            stats.target_met ? "ok" : "miss", note);
        return std::string(buf);
    }

} // namespace lod
