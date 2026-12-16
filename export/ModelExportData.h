#pragma once

#include <filesystem>
#include <vector>
#include <string>
#include <optional>
#include <cstdint>
#include <glm/glm.hpp>
#include "math/BoundingVolumes.h"
#include "math/TRS.h"
#include "pure/Geometry.h"
#include "pure/Model.h"

namespace pure { struct Model; }

namespace exporters
{
    struct ModelNodeExport
    {
        int32_t originalIndex { -1 };
        int32_t nameIndex { -1 };
        int32_t trsIndex { -1 };                 // 局部变换的**唯一**表示（无 trs 行 = 单位变换）
        int32_t boundsIndex { -1 };
        std::vector<int32_t> primitives;   // remapped scene-local primitive indices
        std::vector<int32_t> children;     // remapped scene-local node indices
    };

    struct ModelPrimitiveExport
    {
        int32_t originalIndex { -1 };          // index in source model (primitive index)
        int32_t geometryIndex { -1 };          // remapped scene-local geometry index
        std::string geometryFile;              // baseName.<originalGeometryIndex>.geometry
        std::optional<int32_t> materialIndex;  // remapped scene-local material index
    };

    struct ModelMaterialExport
    {
        int32_t originalIndex { -1 };
        int32_t nameIndex { -1 };
        std::string file;       // explicit recipe path relative to model directory
        std::string dataFile;   // explicit material_data path, empty = none
        int32_t dataRow { -1 };
    };

    struct ModelGeometryExport
    {
        int32_t originalIndex { -1 };
        std::string file;
    };

    struct ModelSkeletonRefExport
    {
        std::string name;
        std::string file;
        int32_t skeletonRootNode { -1 };
    };

    struct ModelAnimationRefExport
    {
        std::string name;
        std::string file;
    };

    struct ModelExportData
    {
        std::vector<std::string> nameTable;
        int32_t modelNameIndex { -1 };

        std::vector<TRS>       trsTable;         // 唯一的变换表（局部 TRS）

        std::vector<BoundingVolumes> boundsTable;
        int32_t modelBoundsIndex { -1 };

        std::vector<int32_t>              rootNodes;   // scene-local indices of root nodes
        std::vector<ModelNodeExport>      nodes;
        std::vector<ModelPrimitiveExport> primitives;  // formerly subMeshes
        std::vector<ModelMaterialExport>  materials;
        std::vector<ModelGeometryExport>  geometries;
        std::vector<ModelSkeletonRefExport> skeletons;
        std::vector<ModelAnimationRefExport> animations;
    };

    /// [import] 元数据：原始 glTF/GLB 来源与关键导出参数，供未来 Re-import 使用。
    struct ModelImportInfo
    {
        std::string source;
        std::string source_absolute;
        std::string normal_format { "V2UN8" };
        bool export_images { true };
        bool export_tangent { false };
        bool build_meshlets { true };
        bool cluster_lod { false };
        int32_t lod_max_depth { 0 };
        float lod_reduction { 0.5f };
        float lod_error { -1.0f };
        int32_t lod_group_size { 32 };
        int32_t lod_target_triangles { 0 };
        int32_t lod_min_triangles { 0 };
        bool lod_strict_target { false };
        bool lod_boundary_check_strict { true };
        bool lod_boundary_lock_triangles { false };
        bool dgf_enabled { false };
        int32_t dgf_target_bits { 12 };
    };

    struct ExportOptions
    {
        ModelImportInfo import_info;
        pure::GeometryExportOptions geometry;
        bool write_stats_json = false;
        bool shadow_proxy = false;
        bool discrete_lod = false;
        int discrete_lod_levels = 3;
        int collision_mode = 0;
        bool with_skeleton = false;
        bool with_anim = false;
        bool pack_orm = false;
    };

    ModelExportData BuildModelExportData(const pure::Model &model,
                                         std::size_t sceneIndex,
                                         const std::string &geometryBaseName);

    bool WriteModelToml(const ModelExportData &data, std::size_t sceneIndex,
                        const std::filesystem::path &filePath,
                        const ModelImportInfo &importInfo,
                        const std::vector<std::string> &collisionFiles = {},
                        const std::vector<pure::SimpleCollider> &simpleColliders = {});
}
