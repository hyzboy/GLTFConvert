#pragma once

#include <filesystem>
#include <fastgltf/core.hpp>
#include "gltf/GLTFModel.h"

namespace gltf
{
    bool ImportFastGLTF(const std::filesystem::path &inputPath,GLTFModel &outModel,const char *&error);
    bool ImportSkinAnimations(const fastgltf::Asset &asset, GLTFModel &model);
}//namespace gltf