#pragma once

#if defined(_WIN32)
    #if defined(GLTFCONVERT_EXPORTS)
        #define GLTFCONVERT_API __declspec(dllexport)
    #else
        #define GLTFCONVERT_API __declspec(dllimport)
    #endif
#else
    #define GLTFCONVERT_API __attribute__((visibility("default")))
#endif

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GLTFLogLevel
{
    GLTF_LOG_VERBOSE = 0,
    GLTF_LOG_DEBUG   = 1,
    GLTF_LOG_INFO    = 2,
    GLTF_LOG_WARN    = 3,
    GLTF_LOG_ERROR   = 4
} GLTFLogLevel;

typedef enum GLTFNormalFormat
{
    GLTF_NORMAL_V2UN8 = 0, // 2分量 UNorm8 (默认)
    GLTF_NORMAL_V2HF  = 1, // 2分量 Half float
    GLTF_NORMAL_V3F   = 2  // 3分量 Float
} GLTFNormalFormat;

typedef void (*GLTFLogCallback)(GLTFLogLevel level, const char *msg, void *user_data);
typedef void (*GLTFProgressCallback)(float percentage, const char *step_name, void *user_data);

typedef struct GLTFConvertOptions
{
    const char *input_path;          // 必填：输入文件路径 (.gltf/.glb)
    const char *output_dir;          // 可选：输出目录，NULL 或 "" 表示与输入同目录
    const char *config_file;         // 可选：指定的 .ini 配置文件路径，NULL 则自动探测

    bool export_images;              // 是否导出并转换纹理 (默认 true)
    bool images_only;                // 是否仅导出纹理 (默认 false)
    bool stats_json;                 // 是否输出 <base>.stats.json 统计报告 (默认 false)
    bool shadow_proxy;               // 是否导出位置-only 阴影代理 .shadow.geometry (默认 false)
    bool discrete_lod;               // 是否导出传统离散 LOD .lodN.geometry (默认 false)
    int  discrete_lod_levels;        // 离散 LOD 级数 (默认 3)
    int  collision_mode;             // 0=none 1=trimesh 2=convex 3=vhacd (默认 0)
    bool with_skin;                  // 导出蒙皮流为 .geometry 独立块 (默认 false)
    bool with_morph;                 // 导出 Morph Target 为 .geometry 独立块 (默认 false)
    bool with_skeleton;              // 导出独立 .skeleton 文件 (默认 false)
    bool with_anim;                  // 导出独立 .anim 动画文件 (默认 false)
    bool pack_orm;                   // 自动合并分离的 occlusion 与 metallicRoughness 为 ORM (默认 false)

    GLTFNormalFormat normal_format;  // 法线导出格式 (默认 GLTF_NORMAL_V2UN8)
    bool export_tangent;             // 是否导出切线 (默认 false)
    bool build_meshlets;             // 是否构建 Meshlets (默认 true)

    // ---- Cluster LOD (Meshlet 分层 DAG) 参数块，默认全部关闭 ----
    // 契约见 doc/meshlet-lod-build-contract.md 第 5 节。
    bool cluster_lod;                // 是否构建 Cluster LOD DAG (默认 false)
                                   // false 时写出 leaf-only DAG，渲染行为与旧版等价
    int lod_max_depth;               // 深度上限: 0 或 -1 = 不限 (默认 0)
                                   // >0 表示允许的最大 group.depth，必须 >=1
    float lod_reduction;             // 每组简化比例，必须 0 < r < 0.8 (默认 0.5)
    float lod_error;                 // 局部空间绝对 cut 误差；<=0 = 自动（离线不裁剪，默认 -1）
                                   // 开启 cluster_lod 时必填
    int lod_group_size;              // partition_size，1..1024 (默认 32)
    int lod_target_triangles;        // 最粗层完整表示的目标三角形数，0 = 未设置 (默认 0)
    int lod_min_triangles;           // 每 cluster 最小三角形数，0 = 用构建器默认 (默认 0)
    bool lod_strict_target;          // 最粗层超出 lod_target_triangles 时判定失败 (默认 false)
    bool lod_boundary_check_strict;  // 边界链对拍（契约 §6.24）失败时是否中止转换 (默认 true)
                                   // false = 只告警：报告出现 bmiss=<n>，转换继续（可能带裂缝）
    bool lod_boundary_lock_triangles; // 边界锁强度 (默认 false)：true = 连三角形角点一起锁
                                   //   ⇒ 6.24 由构造成立，代价是边界一环不可简化（按需加固）

    // ---- AMD DGF（Dense Geometry Format）离线烘焙参数 ----
    bool dgf_enabled;                // 是否将 cluster 烘焙为 1 Cluster = 1 个 128B DGF 块（默认 false）
    int  dgf_target_bits;            // 顶点量化目标位宽，10..16（默认 12）

    GLTFLogCallback      log_cb;     // 日志回调函数 (可选，为 NULL 时输出到标准控制台)
    GLTFProgressCallback progress_cb;// 进度回调函数 (可选，为 NULL 时忽略)
    void                *user_data;  // 用户自定义上下文指针，会传递给回调
} GLTFConvertOptions;

// 初始化为默认配置
GLTFCONVERT_API void GLTFConvert_InitDefaultOptions(GLTFConvertOptions *options);

// 检测并获取 TexConv 状态与路径
GLTFCONVERT_API bool GLTFConvert_GetTexConvInfo(bool *out_available, char *out_path, size_t max_path_len);

// 执行模型转换流程
GLTFCONVERT_API bool GLTFConvert_Process(const GLTFConvertOptions *options, char *err_buf, size_t err_buf_len);

#ifdef __cplusplus
}
#endif
