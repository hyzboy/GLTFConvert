#pragma once

#include <filesystem>
#include <vector>
#include <fastgltf/core.hpp>
#include "gltf/GLTFModel.h"
#include "gltf/GLTFNode.h"
#include "pure/Model.h"

namespace gltf
{
    bool ImportFastGLTF(const std::filesystem::path &inputPath,GLTFModel &outModel,const char *&error);
    bool ImportSkinAnimations(const fastgltf::Asset &asset, GLTFModel &model);
    void ExtractSimpleColliders(const fastgltf::Asset &asset, std::vector<GLTFNode> &nodes,
                                std::vector<pure::SimpleCollider> &outColliders,
                                std::vector<size_t> &excludedMeshes,
                                std::vector<size_t> &collisionNodes);
}//namespace gltf