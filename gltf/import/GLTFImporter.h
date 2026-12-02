#pragma once

#include <filesystem>
#include "gltf/GLTFModel.h"
#include "common/VertexCompression.h"
#include "pure/ClusterLod.h"

namespace gltf
{
    bool ImportFastGLTF(const std::filesystem::path &inputPath,GLTFModel &outModel,const char *&error);
    // Allow enabling uint8 index buffers when importing. Default is false.
    void SetAllowU8Indices(bool allow);
    bool GetAllowU8Indices();

    void SetNormalExportFormat(pure::NormalExportFormat fmt);
    pure::NormalExportFormat GetNormalExportFormat();

    void SetExportTangent(bool allow);
    bool GetExportTangent();

    void SetBuildMeshlets(bool enable);
    bool GetBuildMeshlets();

    // Cluster LOD (Meshlet 分层 DAG) 构建参数，默认关闭。
    void SetClusterLodParams(const pure::ClusterLodParams &params);
    const pure::ClusterLodParams &GetClusterLodParams();
}//namespace gltf