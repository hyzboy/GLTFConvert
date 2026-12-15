#pragma once

#include <filesystem>
#include <vector>
#include <string>
#include <optional>
#include <cstdint>
#include <glm/glm.hpp>
#include "math/BoundingVolumes.h"
#include "math/TRS.h"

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
    };

    ModelExportData BuildModelExportData(const pure::Model &model,
                                         std::size_t sceneIndex,
                                         const std::string &geometryBaseName);

    bool WriteModelJson(const ModelExportData &data, const std::filesystem::path &filePath);
    bool WriteModelPack(const ModelExportData &data, const std::filesystem::path &filePath);
}
