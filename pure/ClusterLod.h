#pragma once

#include <cstddef>
#include <cstdint>

// Cluster DAG（Meshlet LOD）文件 ABI 与构建参数。
// 布局逐字段冻结于 doc/meshlet-lod-build-contract.md 第 3 节；
// 任何改动必须同步该文档、ExportGeometry、GeometryLoader 与 check/ 校验器。
// 写出时逐字段序列化（本结构仅作内存镜像，禁止直接 dump）。
namespace pure
{
    inline constexpr uint32_t kClusterHeaderMagic = 0x444F4C43u; // 内存字节序 'C','L','O','D'
    inline constexpr uint16_t kClusterFormatVersion = 3u; // v5 GPU-Native 导出（支持 Standard / DGF 双模式）
    inline constexpr uint16_t kClusterHeaderSize = 64u;
    inline constexpr uint16_t kClusterRecordSize = 32u;
    inline constexpr uint16_t kClusterGroupRecordSize = 48u;
    inline constexpr uint16_t kClusterBoundsRecordSize = 48u;

    // 无引用哨兵：文件里 refined_group 写 int32 -1，读取后规范化为 0xFFFFFFFF。
    inline constexpr uint32_t kClusterGroupNone = 0xFFFFFFFFu;
    inline constexpr int32_t kClusterGroupNoneFile = -1;

    inline constexpr uint16_t kMaxClusterVertices = 64u;
    inline constexpr uint16_t kMaxClusterTriangles = 124u;
    inline constexpr uint16_t kMaxDgfClusterVertices = 64u;
    inline constexpr uint16_t kMaxDgfClusterTriangles = 64u;

    // cluster_header.flags（format_version = 3）
    // bit0 = DGF 模式（cluster_dgf_blocks 存在、cluster_triangles 禁止）
    // bit1 = 含 BVH 段（当前仍保留，必须为 0）
    inline constexpr uint16_t kClusterHeaderFlagDgf = 1u << 0;
    inline constexpr uint16_t kClusterHeaderFlagHasBvh = 1u << 1;
    // ClusterRecord.flags
    inline constexpr uint16_t kClusterFlagLeaf = 1u << 0;
    // ClusterGroupRecord.flags
    inline constexpr uint32_t kClusterGroupFlagTerminal = 1u << 0;

#pragma pack(push, 1)
    struct ClusterHeader
    {
        uint32_t magic;                   // 0  kClusterHeaderMagic
        uint16_t format_version;          // 4  kClusterFormatVersion
        uint16_t flags;                   // 6  bit0 = 含 BVH 段
        uint32_t cluster_count;           // 8
        uint32_t group_count;             // 12
        uint32_t member_total;            // 16  cluster_members 元素数
        uint32_t leaf_count;              // 20  cluster_leaf_ids 元素数
        uint32_t cluster_vertex_total;    // 24  cluster_vertices 元素数
        uint32_t cluster_triangle_total;  // 28  cluster_triangles 三角形数
        uint32_t bvh_node_count;          // 32  阶段 B 恒 0
        uint32_t bvh_root_count;          // 36  阶段 B 恒 0
        uint16_t max_depth;               // 40  max(group.depth)
        uint16_t cluster_record_size;     // 42  必须 32
        uint16_t group_record_size;       // 44  必须 48
        uint16_t bounds_record_size;      // 46  必须 48
        uint16_t max_cluster_vertices;    // 48  写出侧上限 (64)
        uint16_t max_cluster_triangles;   // 50  写出侧上限 (124)
        uint32_t reserved0[3];            // 52  必须全 0
    };
    static_assert(sizeof(ClusterHeader) == 64, "ClusterHeader must be 64 bytes");
    static_assert(offsetof(ClusterHeader, magic) == 0);
    static_assert(offsetof(ClusterHeader, cluster_count) == 8);
    static_assert(offsetof(ClusterHeader, max_depth) == 40);
    static_assert(offsetof(ClusterHeader, max_cluster_triangles) == 50);
    static_assert(offsetof(ClusterHeader, reserved0) == 52);

    struct ClusterRecord
    {
        uint32_t vertex_offset;    // 0  cluster_vertices 起点（单位 u32 元素）
        uint32_t triangle_offset;  // 4  cluster_triangles 起点（单位三角形）
        uint32_t bounds_index;     // 8  cluster_bounds 下标
        uint32_t owner_group;      // 12 所属 group，不得为哨兵
        int32_t refined_group;     // 16 生产本 cluster 的更细 group（其 error 即本 cluster 自身误差）；叶 = -1
        uint8_t vertex_count;      // 20 1..64
        uint8_t triangle_count;    // 21 1..124
        uint8_t depth;             // 22 == groups[owner_group].depth
        uint8_t reserved8;         // 23 必须 0
        uint16_t flags;            // 24 bit0 = leaf，其余必须 0
        uint16_t reserved16;       // 26 必须 0
        uint32_t reserved32;       // 28 必须 0
    };
    static_assert(sizeof(ClusterRecord) == 32, "ClusterRecord must be 32 bytes");
    static_assert(offsetof(ClusterRecord, owner_group) == 12);
    static_assert(offsetof(ClusterRecord, refined_group) == 16);
    static_assert(offsetof(ClusterRecord, vertex_count) == 20);
    static_assert(offsetof(ClusterRecord, depth) == 22);
    static_assert(offsetof(ClusterRecord, flags) == 24);
    static_assert(offsetof(ClusterRecord, reserved16) == 26);
    static_assert(offsetof(ClusterRecord, reserved32) == 28);

    // group 记录。误差字段沿用 meshoptimizer clodGroup::simplified 语义：
    // error = 由本组简化出的「更粗」cluster 的累计误差（不是本组自身 cluster 的误差）。
    // 因此 cluster x 的自身误差 = x.refined_group == -1 ? 0 : groups[x.refined_group].error。
    // 运行时剔除规则（唯一权威形式，见 doc/meshlet-lod-build-contract.md 第 2 节）：
    //   渲染 x ⟺ groups[x.owner_group].error > threshold
    //            ∧ (x.refined_group == none ∨ groups[x.refined_group].error <= threshold)
    // terminal 组（bit0）没有更粗替代，error 写 FLT_MAX，使该层恒被选中，避免 DAG 顶部出现空洞。
    struct ClusterGroupRecord
    {
        int32_t depth;             // 0  DAG 层号，0 = 最细
        uint32_t member_offset;    // 4  cluster_members 起点
        uint32_t member_count;     // 8  >= 1
        uint32_t flags;            // 12 bit0 = terminal（不可被更粗替代，error = FLT_MAX）
        float center[3];           // 16 粗替代物误差 sphere 中心（局部空间）
        float radius;              // 28 误差 sphere 半径
        float error;               // 32 更粗替代的累计误差，有限非负；terminal 写 FLT_MAX
        uint32_t cluster_first;    // 36 写出顺序提示（非权威）
        uint32_t cluster_limit;    // 40 写出顺序提示（非权威）
        uint32_t reserved32;       // 44 必须 0
    };
    static_assert(sizeof(ClusterGroupRecord) == 48, "ClusterGroupRecord must be 48 bytes");
    static_assert(offsetof(ClusterGroupRecord, member_offset) == 4);
    static_assert(offsetof(ClusterGroupRecord, member_count) == 8);
    static_assert(offsetof(ClusterGroupRecord, flags) == 12);
    static_assert(offsetof(ClusterGroupRecord, center) == 16);
    static_assert(offsetof(ClusterGroupRecord, radius) == 28);
    static_assert(offsetof(ClusterGroupRecord, error) == 32);
    static_assert(offsetof(ClusterGroupRecord, cluster_first) == 36);
    static_assert(offsetof(ClusterGroupRecord, cluster_limit) == 40);
    static_assert(offsetof(ClusterGroupRecord, reserved32) == 44);
#pragma pack(pop)

    // 构建参数（与 GLTFConvertOptions 的 lod_* 字段一一对应）。
    //
    // 深度语义（三端一致，0 与 -1 不可混用）：
    //   0  = 仅叶 Meshlet，不构建任何粗层（默认，输出仍然是合法 v2 叶集合）
    //  -1  = 不限深度，由误差/目标自然收敛（必须显式选择，不能由 0 代替）
    //  >0  = 允许的最大 group.depth
    //
    // 误差语义：> 0 = 局部空间绝对 cut 误差阈值；-2 = 显式"自动"（离线不裁剪，保留完整 DAG，
    // 不构成已验证的质量预算）；-1 = 未设置（启用粗层时由校验层拒绝，要求显式选择）。
    static constexpr int   kLodDepthUnlimited   = -1;
    static constexpr int   kLodDepthLeafOnly    = 0;
    static constexpr float kLodErrorAuto        = -2.0f;
    static constexpr float kLodErrorUnset       = -1.0f;

    struct ClusterLodParams
    {
        bool enabled = false;
        int max_depth = kLodDepthLeafOnly;
        float reduction = 0.5f;        // simplify_ratio，(0, 0.8)（上限受 simplify_threshold=0.85 停滞门限约束）
        float error = kLodErrorUnset;  // 见上：>0 阈值 / -2 显式自动 / -1 未设置
        int group_size = 32;           // partition_size，[1,1024]
        int target_triangles = 0;      // 0 = 未设置
        int min_triangles = 0;         // 0 = 用构建器默认
        bool strict_target = false;

        // 契约 §6.24 的边界链对拍失败时是否中止转换。默认 true（硬门禁）。
        // false 只用于「已知缺口尚未修好、但必须先出资产」：报告会输出 bmiss=<n>。
        bool boundary_check_strict = true;

        // 边界锁的强度（契约 §6.24）：
        //   false（默认）= 只锁边界边的端点（压缩率优先）。实测在本仓库全部回归资产上 bmiss=0。
        //   true         = 连含被锁边的三角形的第三角点一起锁 ⇒ 被锁边在每层都由构造成立，
        //                  但边界一环整体不可简化（实测 160×160 网格最粗层 160→386 三角形，
        //                  Roof_RoundTiles mesh#1 3152→4149），因此只作为 --lod-boundary-lock=triangles
        //                  的**按需加固**，用于 bmiss>0 的真实资产。
        bool boundary_lock_triangles = false;

        // DGF 离线烘焙模式：1 Cluster 必须能装入单个 128B DGF 块，因此离线聚簇上限同步收紧。
        // 由 GLTFConvertCore 根据 --dgf 设置；未开启时保持 Standard 的 64V/124T。
        bool dgf_mode = false;
        uint16_t dgf_cluster_max_vertices = 16;
        uint16_t dgf_cluster_max_triangles = 16;
    };
} // namespace pure
