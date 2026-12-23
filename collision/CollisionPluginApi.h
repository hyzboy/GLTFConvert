#pragma once
// 碰撞凸包分解插件 ABI。
//
// 每个后端 DLL(如 GLTFConvertCollisionVHACD.dll)导出唯一入口:
//     const GLTFConvertCollisionProvider *GLTFConvert_GetCollisionProvider(void);
// GLTFConvertCore 在运行时按 "GLTFConvertCollision*.dll" 扫描自身/可执行文件
// 所在目录并加载,不做链接期依赖。
//
// ABI 规则:
//   * 全 C ABI;插件与宿主不交换 CRT 堆所有权。
//   * 输出结果由插件自己的分配器分配,调用方复制后通过 FreeResult 释放。
//   * 插件内部负责结果排序,保证同一输入的输出确定性。

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GLTFCONV_COLLISION_ABI_VERSION 1u

typedef struct GLTFConvertConvexDecomposeParams
{
    uint32_t max_hulls;             // 最大凸包数(1 = 单凸包)
    uint32_t resolution;            // 体素化分辨率
    uint32_t max_vertices_per_hull; // 每个凸包的顶点上限
    uint32_t reserved;              // 必须为 0
} GLTFConvertConvexDecomposeParams;

#pragma pack(push, 1)
typedef struct GLTFConvertConvexHull
{
    float    *vertices;      // vertex_count * 3 floats (xyz)
    uint32_t  vertex_count;
    uint32_t *indices;       // index_count 个 uint32 (3 的倍数)
    uint32_t  index_count;
    float     center[3];     // 凸包中心(局部空间)
} GLTFConvertConvexHull;

typedef struct GLTFConvertConvexDecomposeResult
{
    GLTFConvertConvexHull *hulls;
    uint32_t               hull_count;
} GLTFConvertConvexDecomposeResult;
#pragma pack(pop)

typedef struct GLTFConvertCollisionProvider
{
    uint32_t abi_version;   // 必须 = GLTFCONV_COLLISION_ABI_VERSION
    const char *name;       // 显示名,如 "VHACD"
    const char *short_name; // CLI/配置用名,如 "vhacd"

    // 对输入三角形网格做凸包分解。成功返回 0 并写出 out_result;
    // 失败返回非 0。out_result 由插件分配,调用方用 FreeResult 释放。
    int (*DecomposeConvex)(const float *positions, uint32_t vertex_count,
                           const uint32_t *indices, uint32_t triangle_count,
                           const GLTFConvertConvexDecomposeParams *params,
                           GLTFConvertConvexDecomposeResult *out_result);

    void (*FreeResult)(GLTFConvertConvexDecomposeResult *result);
} GLTFConvertCollisionProvider;

#if defined(_WIN32)
    #define GLTFCONV_COLLISION_EXPORT __declspec(dllexport)
#else
    #define GLTFCONV_COLLISION_EXPORT __attribute__((visibility("default")))
#endif

typedef const GLTFConvertCollisionProvider *(*GLTFConvertGetCollisionProviderFn)(void);

#ifdef __cplusplus
}
#endif
