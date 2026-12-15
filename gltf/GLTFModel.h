#pragma once

#include <string>
#include <vector>
#include <cstddef>
#include "gltf/GLTFPrimitive.h"
#include "gltf/GLTFMesh.h"
#include "gltf/GLTFNode.h"
#include "gltf/GLTFScene.h"
#include "gltf/GLTFMaterial.h"
#include "gltf/GLTFImage.h"
#include "gltf/GLTFTexture.h"
#include "gltf/GLTFSampler.h"
#include "pure/Model.h"

struct GLTFSkin
{
    std::string name;
    int32_t skeleton = -1;
    std::vector<size_t> joints;
    std::vector<float> inverseBindMatrices; // 16 floats per joint, column-major
};

struct GLTFAnimChannelData
{
    size_t nodeIndex = SIZE_MAX;
    int path = 0;          // 0=T 1=R 2=S 3=weights
    int interpolation = 0; // 0=Linear 1=Step 2=CubicSpline
    std::vector<float> times;
    std::vector<float> values; // vec3/vec4 per keyframe, or weights per keyframe
};

struct GLTFAnimation
{
    std::string name;
    std::vector<GLTFAnimChannelData> channels;
};

struct GLTFSkinMorphData
{
    std::vector<GLTFSkin> skins;
    std::vector<GLTFAnimation> animations;
};

struct GLTFModel
{
    std::string source;

    std::vector<GLTFPrimitive> primitives;
    std::vector<GLTFMesh> meshes;
    std::vector<GLTFNode> nodes;
    std::vector<GLTFScene> scenes;
    int32_t default_scene { 0 };      // glTF 的 `scene` 字段（默认场景索引）
    std::vector<GLTFMaterial> materials;
    std::vector<GLTFImage> images; // imported images
    std::vector<GLTFTexture> textures; // imported texture infos (texture to image mapping)
    std::vector<GLTFSampler> samplers; // imported samplers
    std::vector<GLTFSkin> skins;
    std::vector<GLTFAnimation> animations;
    std::vector<pure::SimpleCollider> simple_colliders;
};
