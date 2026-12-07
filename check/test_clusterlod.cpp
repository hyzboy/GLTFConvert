// Cluster DAG 手工用例单元测试（阶段 B 的 B8/B9）。
//
// 目的：用**人工构造**的极简 DAG 精确钉住 cut 语义，而不是只依赖真实资产的统计回归。
//   - contract §2 的选择规则与 `error > T` 的严格边界
//   - contract §6.22 的单调方向（非单调 needs_finer 必须报重复/空洞，MonotoneClosure 恰好修 1 处）
//   - contract §6.19 的离线裁剪下限（T→∞ 时 tri == tri_lowest）
//   - contract §6.17 的 terminal 恒选中
//   - 相机口径（远 / 近 / 正交）与包围球父归属歧义计数器
//   - contract §6 各条校验规则的阴性样本（逐条命中预期规则号）
//
// 只依赖 pure/*.h + lod/ClusterLodOracle.cpp + lod/ClusterLodValidate.cpp（两者均只用 STL），
// 因此本 exe 不需要链接 GLTFConvertCore.dll。
//
// 运行：cmake --build build --config Debug --target GLTFConvertClusterLodCheck
//       或直接运行 build/out/Windows_64_Debug/GLTFConvertClusterLodCheck.exe（退出码 0 = 全通过）

#include <cfloat>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "lod/ClusterLodOracle.h"
#include "lod/ClusterLodValidate.h"
#include "pure/ClusterLod.h"
#include "pure/Meshlet.h"

namespace
{
    int g_checks = 0;
    int g_failed = 0;
    const char* g_case = "";

    void Fail(const char* expr, const char* file, int line)
    {
        std::printf("FAIL [%s] %s:%d  %s\n", g_case, file, line, expr);
        ++g_failed;
    }

    void FailMsg(const char* what, const char* file, int line)
    {
        std::printf("FAIL [%s] %s:%d  %s\n", g_case, file, line, what);
        ++g_failed;
    }
} // namespace

#define CHECK(expr) do { ++g_checks; if (!(expr)) Fail(#expr, __FILE__, __LINE__); } while (0)
#define CHECK_EQ(actual, expected) do { ++g_checks; if (!((actual) == (expected))) { \
    std::printf("FAIL [%s] %s:%d  %s == %s  (got %llu, want %llu)\n", g_case, __FILE__, __LINE__, \
        #actual, #expected, (unsigned long long)(actual), (unsigned long long)(expected)); ++g_failed; } } while (0)
#define CHECK_TRUE(expr) do { ++g_checks; if (!(expr)) FailMsg("expected true: " #expr, __FILE__, __LINE__); } while (0)
#define CHECK_HASRUL(msg, rule) do { ++g_checks; if ((msg).find("[ClusterLOD 6." rule "]") == std::string::npos) { \
    std::printf("FAIL [%s] %s:%d  期望规则 6.%s，实际：%s\n", g_case, __FILE__, __LINE__, rule, (msg).c_str()); ++g_failed; } } while (0)

namespace
{
    // ── 手工 DAG 构造器 ──────────────────────────────────────────────────────
    // 1-D 布局：所有球心在 X 轴上，避免绕弯地构造保守包含关系。
    struct ClusterSpec
    {
        uint32_t tri = 1;          // triangle_count
        int32_t refined = -1;      // refined_group；-1 = 叶
        float center = 0.f;
        float radius = 0.1f;
    };

    struct GroupSpec
    {
        uint32_t depth = 0;
        float error = 0.f;         // terminal 时忽略，自动写 FLT_MAX
        bool terminal = false;
        float center = 0.f;
        float radius = 1.f;
        std::vector<ClusterSpec> clusters;
    };

    pure::MeshletData BuildDag(const std::vector<GroupSpec>& groups)
    {
        pure::MeshletData md;
        for (uint32_t g = 0; g < groups.size(); ++g)
        {
            const GroupSpec& gs = groups[g];
            const uint32_t first = uint32_t(md.descriptors.size());

            pure::ClusterGroupRecord gr{};
            gr.depth = int32_t(gs.depth);
            gr.member_offset = uint32_t(md.lod_members.size());
            gr.member_count = uint32_t(gs.clusters.size());
            gr.flags = gs.terminal ? pure::kClusterGroupFlagTerminal : 0u;
            gr.center[0] = gs.center;
            gr.center[1] = 0.f;
            gr.center[2] = 0.f;
            gr.radius = gs.radius;
            gr.error = gs.terminal ? FLT_MAX : gs.error;
            gr.cluster_first = first;
            gr.cluster_limit = uint32_t(gs.clusters.size());
            gr.reserved32 = 0;
            md.lod_groups.push_back(gr);

            for (uint32_t k = 0; k < gs.clusters.size(); ++k)
            {
                const ClusterSpec& cs = gs.clusters[k];

                pure::MeshletDescriptor d{};
                d.vertex_offset = uint32_t(md.vertices.size());
                d.triangle_offset = uint32_t(md.triangles.size() / 3);
                d.vertex_count = 4;
                d.triangle_count = uint8_t(cs.tri);
                d.reserved16 = 0;
                d.reserved32 = 0;
                md.descriptors.push_back(d);

                // 4 个局部顶点、tri 个 (0,1,2) 三角形：池被 cluster 恰好拼满
                md.vertices.push_back(0);
                md.vertices.push_back(1);
                md.vertices.push_back(2);
                md.vertices.push_back(3);
                for (uint32_t t = 0; t < cs.tri; ++t)
                {
                    md.triangles.push_back(0);
                    md.triangles.push_back(1);
                    md.triangles.push_back(2);
                }

                pure::MeshletBounds b{};
                b.center[0] = cs.center;
                b.center[1] = 0.f;
                b.center[2] = 0.f;
                b.radius = cs.radius;
                md.bounds.push_back(b);

                pure::ClusterRecord cr{};
                cr.vertex_offset = d.vertex_offset;
                cr.triangle_offset = d.triangle_offset;
                cr.bounds_index = uint32_t(md.bounds.size()) - 1u;
                cr.owner_group = g;
                cr.refined_group = cs.refined;
                cr.vertex_count = d.vertex_count;
                cr.triangle_count = d.triangle_count;
                cr.depth = uint8_t(gs.depth);
                cr.flags = (cs.refined < 0) ? pure::kClusterFlagLeaf : 0u;
                md.lod_clusters.push_back(cr);

                md.lod_members.push_back(uint32_t(md.lod_clusters.size()) - 1u);
            }
        }
        for (uint32_t i = 0; i < md.lod_clusters.size(); ++i)
        {
            if (md.lod_clusters[i].refined_group < 0)
                md.lod_leaf_ids.push_back(i);
        }
        return md;
    }

    // 三层链：g0（叶，error 0.5）→ g1（error 2.0）→ g2（terminal）
    // 三角形数：叶 10+10=20，中层 4，顶层 1  ⇒ tri_leaf=20、tri_lowest=1
    std::vector<GroupSpec> ChainGroups()
    {
        return {
            GroupSpec{ 0, 0.5f, false, 2.f, 2.5f, { {10, -1, 0.f, 0.1f}, {10, -1, 4.f, 0.1f} } },
            GroupSpec{ 1, 2.0f, false, 2.f, 2.5f, { {4, 0, 2.f, 2.1f} } },
            GroupSpec{ 2, 0.f, true, 2.f, 3.0f, { {1, 1, 2.f, 3.0f} } },
        };
    }

    // 只核对选中集合与三角数（用于已知 invalid 的 cut）
    void ExpectSelection(const lod::ClusterLodCut& cut, const std::vector<uint32_t>& want, uint64_t want_tri)
    {
        CHECK_EQ(cut.selected.size(), want.size());
        bool same = cut.selected.size() == want.size();
        for (size_t i = 0; i < want.size() && i < cut.selected.size(); ++i)
            same = same && (cut.selected[i] == want[i]);
        if (!same)
            FailMsg("selected 集合与期望不符", __FILE__, __LINE__);
        CHECK_EQ(cut.tri_selected, want_tri);
    }

    void ExpectCut(const lod::ClusterLodCut& cut, const std::vector<uint32_t>& want, uint64_t want_tri,
        uint64_t want_leaf, uint64_t want_lowest)
    {
        CHECK_TRUE(cut.valid);
        CHECK_EQ(cut.hole_leaves, 0ull);
        CHECK_EQ(cut.duplicate_leaves, 0ull);
        CHECK_EQ(cut.selected.size(), want.size());
        bool same = cut.selected.size() == want.size();
        for (size_t i = 0; i < want.size() && i < cut.selected.size(); ++i)
            same = same && (cut.selected[i] == want[i]);
        if (!same)
            FailMsg("selected 集合与期望不符", __FILE__, __LINE__);
        CHECK_EQ(cut.tri_selected, want_tri);
        CHECK_EQ(cut.tri_leaf, want_leaf);
        CHECK_EQ(cut.tri_lowest, want_lowest);
    }

    bool ValidateOk(const pure::MeshletData& md, std::string& err, const lod::ClusterDagValidateOptions& opt = {})
    {
        return lod::ValidateClusterDag(md, opt, err);
    }

    // 正向断言：DAG 必须合法；失败时把规则编号与文字打出来（负向用例用 ValidateOk + CHECK_HASRUL）
    void ExpectValid(const pure::MeshletData& md, const char* ctx)
    {
        std::string err;
        if (!lod::ValidateClusterDag(md, lod::ClusterDagValidateOptions{}, err))
            FailMsg((std::string(ctx) + " 应合法但被拒绝: " + err).c_str(), __FILE__, __LINE__);
    }

    void ExpectInvalid(const pure::MeshletData& md, const char* ctx, const char* rule,
        const lod::ClusterDagValidateOptions& opt = {})
    {
        std::string err;
        const bool ok = lod::ValidateClusterDag(md, opt, err);
        if (ok)
            FailMsg((std::string(ctx) + " 应被拒绝但通过了校验").c_str(), __FILE__, __LINE__);
        else if (err.find(std::string("[ClusterLOD 6.") + rule) == std::string::npos)
            FailMsg((std::string(ctx) + " 期望规则 6." + rule + "，实际: " + err).c_str(), __FILE__, __LINE__);
    }

    // ── 用例 1：合法 DAG + 阈值扫描（钉死 error > T 的边界与 §6.17/6.19）──
    void TestChainCuts()
    {
        g_case = "ChainCuts";
        pure::MeshletData md = BuildDag(ChainGroups());
        std::string err;
        ExpectValid(md, "chain DAG");
        if (!err.empty())
            FailMsg(err.c_str(), __FILE__, __LINE__);

        struct Row { float T; std::vector<uint32_t> sel; uint64_t tri; };
        const Row rows[] = {
            { 0.00f, {0, 1}, 20 },      // T=0：非 terminal 的 error 全 > 0 ⇒ 出到最细
            { 0.49f, {0, 1}, 20 },
            { 0.50f, {2}, 4 },          // 严格大于：T == g0.error ⇒ g0 不再细化
            { 1.00f, {2}, 4 },
            { 2.00f, {3}, 1 },          // T == g1.error ⇒ 出到顶层
            { 1e6f,  {3}, 1 },
            { FLT_MAX * 0.5f, {3}, 1 }, // §6.19 下限：T→∞ 恰为 tri_lowest
        };
        for (const Row& r : rows)
        {
            lod::ClusterLodCut cut;
            CHECK_TRUE(lod::CutAtThreshold(md, r.T, cut, err));
            if (!err.empty())
                FailMsg(err.c_str(), __FILE__, __LINE__);
            ExpectCut(cut, r.sel, r.tri, 20, 1);
            CHECK_EQ(cut.leaf_count, 2ull);
            CHECK_EQ(cut.closure_flips, 0ull);
        }

        // 阈值必须 < FLT_MAX（terminal 的 FLT_MAX 不允许被当作普通阈值使用）
        err.clear();
        lod::ClusterLodCut cut;
        CHECK(!lod::CutAtThreshold(md, FLT_MAX, cut, err));
        CHECK(!err.empty());

        // needs_finer 逐组真值（钉住 terminal 恒真 + 严格大于）
        std::vector<uint8_t> nf;
        err.clear();
        CHECK_TRUE(lod::ComputeNeedsFinerUniform(md, 1.0f, nf, err));
        CHECK_EQ(nf.size(), 3ull);
        CHECK_EQ(nf[0], 0u);
        CHECK_EQ(nf[1], 1u);
        CHECK_EQ(nf[2], 1u);

        // 单调非增：tri 随 T 增大不增
        uint64_t prev = UINT64_MAX;
        for (float T : { 0.f, 0.25f, 0.5f, 1.f, 2.f, 3.f, 1e9f })
        {
            lod::ClusterLodCut c;
            err.clear();
            CHECK_TRUE(lod::CutAtThreshold(md, T, c, err));
            CHECK(c.tri_selected <= prev);
            prev = c.tri_selected;
        }
    }

    // ── 用例 2：非单调 needs_finer ⇒ 重复覆盖；闭合后修复（contract §6.22）──
    void TestNonMonotoneClosure()
    {
        g_case = "NonMonotoneClosure";
        pure::MeshletData md = BuildDag(ChainGroups());
        std::string err;

        // 人为破坏：细组 true、中间组 false、顶层 true ⇒ 中层 cluster 与其叶同时入选
        // 注意 SelectCut 的返回值就是 cut.valid：非单调导致的重复会让它返回 false，
        // 但计数与 first_violation 仍然填好，供报告使用。
        std::vector<uint8_t> nf = { 1, 0, 1 };
        err.clear();
        lod::ClusterLodCut broken;
        CHECK(!lod::SelectCut(md, nf, broken, err));
        CHECK(!broken.valid);
        // R1.3：这个缺陷现在由「合法替代 vs 选择规则」的不一致报出（不再用球心猜父数重复）
        CHECK_EQ(broken.duplicate_leaves, 0ull);
        CHECK_EQ(broken.substitute_mismatches, 1ull);   // 顶层 cluster 入选，但合法替代里没有它
        CHECK_EQ(broken.hole_leaves, 0ull);
        CHECK(!broken.first_violation.empty());
        CHECK_EQ(broken.tri_selected, 21ull); // c0+c1+c3 = 10+10+1；c2 因 NF(g1)=0 落选
        ExpectSelection(broken, {0, 1, 3}, 21);

        const uint64_t flips = lod::MonotoneClosure(md, nf);
        CHECK_EQ(flips, 1ull);
        CHECK_EQ(nf[0], 1u);
        CHECK_EQ(nf[1], 1u);
        CHECK_EQ(nf[2], 1u);
        CHECK_EQ(lod::MonotoneClosure(md, nf), 0ull); // 幂等

        lod::ClusterLodCut fixed;
        CHECK_TRUE(lod::SelectCut(md, nf, fixed, err));
        ExpectCut(fixed, {0, 1}, 20, 20, 1);

        // 反方向破坏（细 false、粗 true）本身合法，无需闭合
        std::vector<uint8_t> ok = { 0, 0, 1 };
        CHECK_EQ(lod::MonotoneClosure(md, ok), 0ull);
        lod::ClusterLodCut c2;
        CHECK_TRUE(lod::SelectCut(md, ok, c2, err));
        ExpectCut(c2, {3}, 1, 20, 1);

        // 全 false 会把终止组替换成空集 ⇒ 空洞；且选择规则与替代不一致
        std::vector<uint8_t> allf = { 0, 0, 0 };
        err.clear();
        lod::ClusterLodCut c3;
        CHECK(!lod::SelectCut(md, allf, c3, err));
        CHECK(!c3.valid);
        CHECK(c3.hole_leaves >= 1ull);                  // 终止组无更粗输出却被要求替代
        CHECK_EQ(c3.duplicate_leaves, 0ull);
        CHECK(c3.substitute_mismatches >= 1ull);
        ExpectSelection(c3, {}, 0);
    }

    // ── 用例 3：SynthesizeLeafOnlyDag 的形状（每 cluster 一个 depth-0 terminal 组）──
    void TestLeafOnly()
    {
        g_case = "LeafOnly";
        std::vector<GroupSpec> gs;
        for (uint32_t i = 0; i < 3; ++i)
        {
            GroupSpec g;
            g.depth = 0;
            g.terminal = true;
            g.center = float(i) * 4.f;
            g.radius = 1.f;
            g.clusters = { {5, -1, float(i) * 4.f, 0.5f} };
            gs.push_back(g);
        }
        pure::MeshletData md = BuildDag(gs);
        std::string err;
        ExpectValid(md, "leaf-only 合成");

        for (float T : { 0.f, 1.f, FLT_MAX * 0.5f })
        {
            lod::ClusterLodCut cut;
            CHECK_TRUE(lod::CutAtThreshold(md, T, cut, err));
            ExpectCut(cut, {0, 1, 2}, 15, 15, 15); // 无层级：上限=下限=全选
            CHECK_EQ(cut.substitute_mismatches, 0ull);
            CHECK_EQ(cut.double_removals + cut.double_additions, 0ull);
        }
    }

    // ── 用例 4：相机口径（远 / 贴脸 / 球内 / 正交 / 非法参数）──
    void TestCamera()
    {
        g_case = "Camera";
        pure::MeshletData md = BuildDag(ChainGroups());
        std::string err;

        lod::ClusterLodOracleCamera cam;
        cam.eye[0] = 1e5f;
        cam.eye[1] = 0.f;
        cam.eye[2] = 0.f;
        cam.forward[0] = -1.f;
        cam.forward[2] = 0.f;
        cam.scale = 1.f;
        cam.proj11 = 1.f;
        cam.viewport_height = 1000.f;
        cam.near_plane = 0.1f;
        cam.pixel_threshold = 1.f;

        lod::ClusterLodCut far_cut;
        CHECK_TRUE(lod::CutAtCamera(md, cam, far_cut, err));
        ExpectCut(far_cut, {3}, 1, 20, 1);          // 远景必须落到 tri_lowest
        CHECK_EQ(far_cut.needs_finer[0], 0u);
        CHECK_EQ(far_cut.needs_finer[2], 1u);        // terminal 恒真

        cam.eye[0] = 2.0f;                            // 贴在模型上（球内）
        lod::ClusterLodCut near_cut;
        CHECK_TRUE(lod::CutAtCamera(md, cam, near_cut, err));
        ExpectCut(near_cut, {0, 1}, 20, 20, 1);       // 保守细化到最细

        cam.eye[0] = 60.0f;                           // 中等距离：只放开 g1 一层
        lod::ClusterLodCut mid_cut;
        CHECK_TRUE(lod::CutAtCamera(md, cam, mid_cut, err));
        CHECK_TRUE(mid_cut.valid);
        CHECK(mid_cut.tri_selected >= mid_cut.tri_lowest);
        CHECK(mid_cut.tri_selected <= mid_cut.tri_leaf);

        cam.eye[0] = 1e5f;
        cam.ortho = true;                             // 正交无距离衰减 ⇒ 恒细化到最细
        lod::ClusterLodCut ortho_cut;
        CHECK_TRUE(lod::CutAtCamera(md, cam, ortho_cut, err));
        ExpectCut(ortho_cut, {0, 1}, 20, 20, 1);

        cam.ortho = false;
        cam.scale = 0.f;
        lod::ClusterLodCut bad;
        err.clear();
        CHECK(!lod::CutAtCamera(md, cam, bad, err));  // 非法相机必须报错
        CHECK(!err.empty());
        cam.scale = 1.f;
        CHECK_TRUE(lod::ComputeNeedsFinerCamera(md, cam, bad.needs_finer, err));

        cam.eye[0] = 0.f;
        cam.forward[0] = 0.f;
        cam.forward[2] = -1.f;
        cam.near_plane = 1.f;
        cam.pixel_threshold = 1e6f;
        md.lod_groups[0].center[0] = 0.8f;
        md.lod_groups[0].center[2] = -1.f;
        md.lod_groups[0].radius = 0.1f;
        CHECK_TRUE(lod::ComputeNeedsFinerCamera(md, cam, bad.needs_finer, err));
        CHECK_EQ(bad.needs_finer[0], 1u);
        md.lod_groups[0].center[2] = -1.125f;
        md.lod_groups[0].radius = 0.125f;
        CHECK_TRUE(lod::ComputeNeedsFinerCamera(md, cam, bad.needs_finer, err));
        CHECK_EQ(bad.needs_finer[0], 1u);
        md.lod_groups[0].center[2] = -1.1875f;
        CHECK_TRUE(lod::ComputeNeedsFinerCamera(md, cam, bad.needs_finer, err));
        CHECK_EQ(bad.needs_finer[0], 0u);
        cam.forward[2] = 0.f;
        CHECK(!lod::ComputeNeedsFinerCamera(md, cam, bad.needs_finer, err));
    }

    // ── 用例 5：合法替代与逐 cluster 选择规则必须给出同一个集合（R1.3）──
    void TestSubstitutionConsistency()
    {
        g_case = "SubstitutionConsistency";
        pure::MeshletData md = BuildDag(ChainGroups());
        std::string err;

        // 非法输入之一：所有组都"不需要更细" ⇒ 替代会把整条链一路推翻到最粗，
        // 而逐 cluster 选择规则一个都不选。两者不是同一个集合，必须报不一致。
        std::vector<uint8_t> none(md.lod_groups.size(), 0u);
        lod::ClusterLodCut bad;
        CHECK(!lod::SelectCut(md, none, bad, err));
        CHECK(!bad.valid);
        CHECK(bad.substitute_mismatches > 0ull);
        CHECK_TRUE(!bad.first_violation.empty());

        // 全部置真：保持叶表示，替代与选择规则一致
        std::vector<uint8_t> all(md.lod_groups.size(), 1u);
        lod::ClusterLodCut cut;
        CHECK_TRUE(lod::SelectCut(md, all, cut, err));
        CHECK_TRUE(cut.valid);
        CHECK_EQ(cut.substitute_mismatches, 0ull);
        CHECK_EQ(cut.double_removals + cut.double_additions, 0ull);
        CHECK_EQ(cut.tri_selected, cut.tri_leaf);

        // 不一致：细组保持细表示时，中间组无法整体替代，
        // 但选择规则仍会选中顶层 cluster（它的生产组"不需要更细"）⇒ 集合不同
        std::vector<uint8_t> gap(md.lod_groups.size(), 0u);
        gap[0] = 1u;
        gap[md.lod_groups.size() - 1] = 1u;
        lod::ClusterLodCut gap_cut;
        const bool gap_ok = lod::SelectCut(md, gap, gap_cut, err);
        CHECK(!gap_ok);
        CHECK(gap_cut.substitute_mismatches >= 1ull);
        CHECK_TRUE(!gap_cut.first_violation.empty());

        // 多对多替代：一个生产组的粗输出分布在两个 owner 组里（R1.2 的真实形态）
        std::vector<GroupSpec> many = {
            GroupSpec{ 0, 0.5f, false, 0.f, 2.f, { {4, -1, 0.f, 0.2f}, {4, -1, 2.f, 0.2f} } },
            GroupSpec{ 1, 1.0f, false, 0.f, 2.f, { {3, 0, 0.f, 1.0f} } },
            GroupSpec{ 1, 1.0f, false, 2.f, 2.f, { {3, 0, 2.f, 1.0f} } },
            GroupSpec{ 2, 0.f, true, 1.f, 3.f, { {2, 1, 0.f, 1.2f}, {2, 2, 2.f, 1.2f} } },
        };
        pure::MeshletData md_many = BuildDag(many);
        std::vector<uint8_t> nf_many = { 0, 0, 0, 1 };
        lod::ClusterLodCut many_cut;
        err.clear();
        CHECK_TRUE(lod::SelectCut(md_many, nf_many, many_cut, err));
        ExpectCut(many_cut, {4, 5}, 4, 8, 4);
    }

    // ── 用例 6：§6 校验规则的阴性样本（逐条命中规则号）──
    void TestValidatorNegatives()
    {
        g_case = "ValidatorNegatives";
        std::string err;

        { // 基线必须通过
            pure::MeshletData md = BuildDag(ChainGroups());
            ExpectValid(md, "基线 chain DAG");
        }
        { // 6.1 描述符与 ClusterRecord 不一致
            pure::MeshletData md = BuildDag(ChainGroups());
            md.descriptors[0].vertex_count = 3;
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "1");
        }
        { // 6.1 flags 含未定义位
            pure::MeshletData md = BuildDag(ChainGroups());
            md.lod_clusters[0].flags = uint16_t(pure::kClusterFlagLeaf | 0x0004u);
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "1");
        }
        { // 6.2 顶点池未被恰好覆盖（尾部多一个元素）
            pure::MeshletData md = BuildDag(ChainGroups());
            md.vertices.push_back(0);
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "2");
        }
        { // 6.2 三角形池多一段
            pure::MeshletData md = BuildDag(ChainGroups());
            md.triangles.push_back(0);
            md.triangles.push_back(1);
            md.triangles.push_back(2);
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "2");
        }
        { // 6.4 局部索引越界
            pure::MeshletData md = BuildDag(ChainGroups());
            md.triangles[2] = 7;
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "4");
        }
        { // 6.6 cluster 不属于任何 group（抹掉一个成员并缩短 member_count）
            pure::MeshletData md = BuildDag(ChainGroups());
            md.lod_groups[1].member_count = 0;
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "11");
        }
        { // 6.6 cluster 区间划分有洞
            pure::MeshletData md = BuildDag(ChainGroups());
            md.lod_groups[0].cluster_limit = 1;
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "6");
        }
        { // 6.7 owner_group 与成员表不一致
            pure::MeshletData md = BuildDag(ChainGroups());
            md.lod_clusters[1].owner_group = 1;
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "7");
        }
        { // 6.7 cluster depth 与 owner group 不一致
            pure::MeshletData md = BuildDag(ChainGroups());
            md.lod_clusters[2].depth = 0;
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "7");
        }
        { // 6.8 leaf 标志与 refined_group 不一致
            pure::MeshletData md = BuildDag(ChainGroups());
            md.lod_clusters[0].flags = 0;
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "7");
        }
        { // 6.8 refined 链跨层（refined_group 深度不是 owner-1）
            pure::MeshletData md = BuildDag(ChainGroups());
            md.lod_clusters[3].refined_group = 0;
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "8");
        }
        { // 6.9 leaf_ids 缺项
            pure::MeshletData md = BuildDag(ChainGroups());
            md.lod_leaf_ids.pop_back();
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "9");
        }
        { // 6.10 terminal 标志与引用关系不一致（存在下游 cluster 却标 terminal）
            pure::MeshletData md = BuildDag(ChainGroups());
            md.lod_groups[0].flags = pure::kClusterGroupFlagTerminal;
            md.lod_groups[0].error = FLT_MAX;          // 避开 6.14 先命中
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "10");
        }
        { // 6.12 误差链非单调（把 owner 组误差改小）
            pure::MeshletData md = BuildDag(ChainGroups());
            md.lod_groups[1].error = 0.1f;
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "12");
        }
        { // 6.13 组误差球不足以覆盖产出 cluster
            pure::MeshletData md = BuildDag(ChainGroups());
            md.lod_groups[0].radius = 0.2f;
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "13");
        }
        { // 6.13 容差语义：自动 eps 恰好覆盖浮点噪声，收紧 eps 后同一份数据必须失败
            pure::MeshletData md = BuildDag(ChainGroups());
            // 需求 slack = r(g0) + eps - 1.1；自动 eps = 1e-4*(sqrt(108)+1) ≈ 1.139e-3
            md.lod_groups[0].radius = 1.0995f;
            ExpectValid(md, "eps 边界（自动容差应覆盖）");
            lod::ClusterDagValidateOptions tight;
            tight.eps = 0.0001f;
            std::string e2;
            CHECK(!lod::ValidateClusterDag(md, tight, e2));
            CHECK_HASRUL(e2, "13");
        }
        { // 6.13 容差只有一份：把半径压到「差半个 eps」必须失败
          // （旧构建器用 `need > radius + eps` 当膨胀触发条件，等价于容忍差一个 eps，
          //  大模型实测因此报 `超出 0.0312687 (dist=22.3705 r=67.6282, 组球 r=74.892, err=7.46117)`）
            pure::MeshletData md = BuildDag(ChainGroups());
            const float eps = 1e-4f * (std::sqrt(108.0f) + 1.0f); // 与自动容差同式
            md.lod_groups[0].radius = 1.1f - eps * 1.5f;          // 需求 = 1.1 - eps，这里差 0.5 个 eps
            std::string e3;
            CHECK(!lod::ValidateClusterDag(md, lod::ClusterDagValidateOptions{}, e3));
            CHECK_HASRUL(e3, "13");
        }
        { // 6.14 terminal 组 error 必须恰为 FLT_MAX
            pure::MeshletData md = BuildDag(ChainGroups());
            md.lod_groups[2].error = 1e30f;
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "14");
        }
        { // 6.21 没有任何 terminal group
            pure::MeshletData md = BuildDag(ChainGroups());
            md.lod_groups[2].flags = 0;
            md.lod_groups[2].error = 3.f;
            md.lod_clusters[3].refined_group = -1;    // 让顶层也变叶，避免 6.10 先命中
            md.lod_clusters[3].flags = pure::kClusterFlagLeaf;
            md.lod_leaf_ids.push_back(3);
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "21");
        }
        { // 6.17/6.19 离线裁剪一致性：阈值落在中层 ⇒ 先命中 6.17（terminal cluster 失选）
            pure::MeshletData md = BuildDag(ChainGroups());
            lod::ClusterDagValidateOptions opt;
            opt.cut_threshold = 2.5f;                 // 只选顶层 ⇒ 与 tri_lowest 相等
            err.clear();
            CHECK(lod::ValidateClusterDag(md, opt, err));
            opt.cut_threshold = 1.0f;                 // 中层接管 ⇒ 顶层 cluster 不再入选
            err.clear();
            CHECK(!lod::ValidateClusterDag(md, opt, err));
            CHECK_HASRUL(err, "17");
        }
        { // 空 DAG（无 cluster 也无 DAG 数组）必须合法：v1 网格/无 meshlet 的几何走这条路径
            pure::MeshletData md;
            err.clear();
            CHECK_TRUE(ValidateOk(md, err));
            CHECK(err.empty());
        }
        { // 6.16 无 cluster 却残留 DAG 数组
            pure::MeshletData md;
            md.lod_groups.push_back(pure::ClusterGroupRecord{});
            err.clear();
            CHECK(!ValidateOk(md, err));
            CHECK_HASRUL(err, "16");
        }
    }

    // ── 用例 6b：§6.15 三角形多重集必须保留绕序（R5）──
    // 只做循环旋转等价，反向三角形不等价；重复三角形按出现次数匹配。
    void TestTriangleMultiset()
    {
        g_case = "TriangleMultiset";

        // 单叶组、单 cluster、4 个顶点；triangles 由各子用例改写
        auto MakeLeaf = [](std::vector<uint8_t> tris) {
            GroupSpec g;
            g.depth = 0;
            g.terminal = true;
            g.clusters = { { uint32_t(tris.size() / 3), -1, 0.f, 1.f } };
            pure::MeshletData md = BuildDag({ g });
            md.triangles = std::move(tris);
            return md;
        };

        lod::ClusterDagValidateOptions opt;
        opt.geometry_vertex_count = 4;
        std::string err;

        { // 循环旋转等价：(1,2,0) 与源 (0,1,2) 是同一走向
            const uint32_t src[3] = { 0, 1, 2 };
            opt.source_indices = src;
            opt.source_triangle_count = 1;
            pure::MeshletData md = MakeLeaf({ 1, 2, 0 });
            err.clear();
            CHECK_TRUE(ValidateOk(md, err, opt));
            if (!err.empty())
                FailMsg(err.c_str(), __FILE__, __LINE__);
        }
        { // 反向不等价：(0,2,1) 必须被拒绝（旧实现三索引排序后会误判为相同）
            const uint32_t src[3] = { 0, 1, 2 };
            opt.source_indices = src;
            opt.source_triangle_count = 1;
            pure::MeshletData md = MakeLeaf({ 0, 2, 1 });
            err.clear();
            CHECK(!ValidateOk(md, err, opt));
            CHECK_HASRUL(err, "15");
        }
        { // 重复三角形按次数匹配：源两个 (0,1,2)，叶一个正一个循环旋转 ⇒ 合法
            const uint32_t src[6] = { 0, 1, 2, 0, 1, 2 };
            opt.source_indices = src;
            opt.source_triangle_count = 2;
            pure::MeshletData md = MakeLeaf({ 0, 1, 2, 1, 2, 0 });
            err.clear();
            CHECK_TRUE(ValidateOk(md, err, opt));
            if (!err.empty())
                FailMsg(err.c_str(), __FILE__, __LINE__);
        }
        { // 同数量但"删一面 + 复制另一面"必须失败：源 {(0,1,2),(0,1,3)}，叶 {(0,1,2),(0,1,2)}
            const uint32_t src[6] = { 0, 1, 2, 0, 1, 3 };
            opt.source_indices = src;
            opt.source_triangle_count = 2;
            pure::MeshletData md = MakeLeaf({ 0, 1, 2, 0, 1, 2 });
            err.clear();
            CHECK(!ValidateOk(md, err, opt));
            CHECK_HASRUL(err, "15");
        }
        { // 数量本来就不同：叶少一个面必须失败
            const uint32_t src[6] = { 0, 1, 2, 0, 1, 2 };
            opt.source_indices = src;
            opt.source_triangle_count = 2;
            pure::MeshletData md = MakeLeaf({ 0, 1, 2 });
            err.clear();
            CHECK(!ValidateOk(md, err, opt));
            CHECK_HASRUL(err, "15");
        }
    }

    // ── 用例 7：构建后自检入口（§6.19 对拍 + 报告字段）──
    void TestSelfCheck()
    {
        g_case = "SelfCheck";
        pure::MeshletData md = BuildDag(ChainGroups());
        std::vector<float> depth_err = { 0.5f, 2.0f };
        std::string err;
        lod::ClusterLodOracleReport rep;

        // 自动模式（error_used = FLT_MAX/2）：预算 = tri_lowest = 1
        CHECK(lod::RunClusterLodOracleSelfCheck(md, depth_err, FLT_MAX * 0.5f, true, 1ull, rep, err));
        if (!err.empty())
            FailMsg(err.c_str(), __FILE__, __LINE__);
        CHECK(rep.thresholds >= 2u);
        CHECK(rep.lowest_matches);
        CHECK(rep.budget_matches);
        CHECK(rep.monotone_ok);
        CHECK(!rep.text.empty());

        // 预算对拍不上必须报错（B11 报告的 tri_budget 与 oracle 口径不一致 = 缺陷）
        err.clear();
        lod::ClusterLodOracleReport rep2;
        CHECK(!lod::RunClusterLodOracleSelfCheck(md, depth_err, FLT_MAX * 0.5f, true, 20ull, rep2, err));
        CHECK(!err.empty());

        // 显式误差模式：--lod-error 会丢掉粗于跃变误差的层，故 §6.19 对拍只对「已裁剪」的形状成立。
        // 这里手工构造裁剪后的两层链：叶组 + terminal 组（cut@0.5 = {c2}，tri_lowest 同为 4）。
        pure::MeshletData trimmed = BuildDag({
            GroupSpec{ 0, 0.5f, false, 2.f, 2.5f, { {10, -1, 0.f, 0.1f}, {10, -1, 4.f, 0.1f} } },
            GroupSpec{ 1, 0.f, true, 2.f, 3.0f, { {4, 0, 2.f, 2.1f} } },
        });
        ExpectValid(trimmed, "两层裁剪链");
        std::vector<float> trimmed_err = { 0.5f };
        err.clear();
        lod::ClusterLodOracleReport rep3;
        CHECK(lod::RunClusterLodOracleSelfCheck(trimmed, trimmed_err, 0.5f, false, 4ull, rep3, err));
        if (!err.empty())
            FailMsg(err.c_str(), __FILE__, __LINE__);
        CHECK(rep3.budget_matches);
        CHECK(rep3.lowest_matches);
    }

    // ── 用例 9：边界链保持（§6.24 / design §0.4 第 6 条）──
    //
    // 判据：非 terminal 组 g 的粗表示 R(g) 必须完整包含其成员 M(g) 里出现过的全部
    // **被锁源边**。用源顶点身份比较，因此「相近但不相连」的薄片不会被误判为已接上。
    void TestBoundaryChains()
    {
        g_case = "BoundaryChains";

        // 三层链：g0（2 个叶 members）→ g1（1 个粗 cluster）→ g2（terminal）
        // 注意 members 是各组**自己产出的** cluster，R(g) 是 `refined_group == g` 的 cluster。
        const pure::MeshletData md = BuildDag({
            GroupSpec{ 0, 0.5f, false, 2.f, 2.5f, { {10, -1, 0.f, 0.1f}, {10, -1, 4.f, 0.1f} } },
            GroupSpec{ 1, 2.0f, false, 2.f, 3.0f, { {4, 0, 2.f, 2.1f} } },
            GroupSpec{ 2, 0.f, true, 2.f, 3.5f, { {1, 1, 2.f, 3.1f} } },
        });

        auto e = [](uint32_t a, uint32_t b) { return (uint64_t(a) << 32) | b; };

        // c0/c1 = g0 的叶 members，c2 = g1 的粗 cluster（R(g0)），c3 = g2 的粗 cluster（R(g1)）
        const std::vector<uint64_t> chain = { e(0, 1), e(1, 2), e(2, 3), e(3, 4) };

        // 正例：粗表示完整保留成员边链；terminal 组不参与对拍
        std::vector<std::vector<uint64_t>> good(4);
        good[0] = { e(0, 1), e(1, 2) };
        good[1] = { e(1, 2), e(2, 3), e(3, 4) };
        good[2] = chain;
        good[3] = chain;
        {
            lod::BoundaryChainReport rep;
            std::string err;
            CHECK(lod::VerifyBoundaryChains(md, good, rep, err));
            CHECK(err.empty());
            CHECK_EQ(rep.groups_checked, 2u);   // g1 对 g0 的成员、g2 对 g1 的成员
            CHECK_EQ(rep.edges_required, 8u);   // 4 + 4
            CHECK_EQ(rep.edges_missing, 0u);
        }

        // 反例 1：粗层丢一条被锁源边 = 链上中间顶点被合并（T-junction）
        {
            std::vector<std::vector<uint64_t>> bad = good;
            bad[2] = { e(0, 1), e(1, 2), e(3, 4) }; // 缺 e(2,3)
            lod::BoundaryChainReport rep;
            std::string err;
            CHECK(!lod::VerifyBoundaryChains(md, bad, rep, err));
            CHECK_HASRUL(err, "24");
            CHECK_EQ(rep.edges_missing, 1u);
        }

        // 反例 2：不同属性/不同薄片的边不能冒充同一条源边（身份比较，不比坐标）
        {
            std::vector<std::vector<uint64_t>> bad = good;
            bad[2] = chain;
            bad[2][2] = e(2, 99); // 端点数不同 ⇒ 不是同一条源边
            lod::BoundaryChainReport rep;
            std::string err;
            CHECK(!lod::VerifyBoundaryChains(md, bad, rep, err));
            CHECK_HASRUL(err, "24");
        }

        // 反例 3：边表长度与 cluster 数量不一致（簿记错位必须显式失败，不能静默跳过）
        {
            std::vector<std::vector<uint64_t>> short_table(3);
            lod::BoundaryChainReport rep;
            std::string err;
            CHECK(!lod::VerifyBoundaryChains(md, short_table, rep, err));
            CHECK_HASRUL(err, "24");
        }

        // 闭合网格：没有任何被锁边 ⇒ 无可对拍，直接通过
        {
            std::vector<std::vector<uint64_t>> none(4);
            lod::BoundaryChainReport rep;
            std::string err;
            CHECK(lod::VerifyBoundaryChains(md, none, rep, err));
            CHECK_EQ(rep.groups_checked, 0u);
        }
    }

    // ── 用例 8：ABI 尺寸（写出/读取侧逐字段序列化依赖这些常量）──
    void TestAbiLayout()
    {
        g_case = "AbiLayout";
        CHECK_EQ(sizeof(pure::ClusterHeader), 64ull);
        CHECK_EQ(sizeof(pure::ClusterRecord), 32ull);
        CHECK_EQ(sizeof(pure::ClusterGroupRecord), 48ull);
        CHECK_EQ(sizeof(pure::MeshletBounds), 48ull);
        CHECK_EQ(sizeof(pure::MeshletDescriptor), 16ull);
        CHECK_EQ(offsetof(pure::ClusterRecord, refined_group), 16ull);
        CHECK_EQ(offsetof(pure::ClusterGroupRecord, error), 32ull);
        CHECK_EQ(pure::kClusterFormatVersion, 1u);
        CHECK_EQ(pure::kClusterGroupNone, 0xFFFFFFFFu);
    }
} // namespace

int main()
{
    TestAbiLayout();
    TestChainCuts();
    TestNonMonotoneClosure();
    TestLeafOnly();
    TestCamera();
    TestSubstitutionConsistency();
    TestValidatorNegatives();
    TestTriangleMultiset();
    TestSelfCheck();
    TestBoundaryChains();

    std::printf("[ClusterLOD check] %d 项断言，失败 %d\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
