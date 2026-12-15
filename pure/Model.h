#pragma once
#include <string>
#include <vector>
#include <memory>
#include <filesystem>
#include "pure/Material.h"
#include "pure/Scene.h"
#include "pure/Geometry.h"
#include "pure/Primitive.h" // now defines Primitive
#include "pure/Image.h"
#include "pure/Texture.h"
#include "pure/Sampler.h"
#include "pure/Mesh.h"
#include "pure/Node.h"

namespace pure
{
    struct SkinAsset
    {
        std::string name;
        int32_t skeleton_root = -1;
        std::vector<int32_t> joint_nodes;
        std::vector<std::string> joint_names;
        std::vector<int32_t> joint_parents;
        std::vector<TRS> bind_pose;
        std::vector<float> inverse_bind_matrices; // 16 floats per joint
    };

    struct AnimChannelAsset
    {
        int32_t node = -1;
        uint32_t path = 0;          // 0=T 1=R 2=S 3=weights
        uint32_t interpolation = 0; // 0=Linear 1=Step 2=CubicSpline
        uint32_t target_count = 0;  // Weights path: number of morph targets per keyframe
        uint32_t value_stride = 0;  // floats per keyframe (CubicSpline = 3x components)
        std::vector<float> times;
        std::vector<float> values;
    };

    struct AnimAsset
    {
        std::string name;
        std::vector<AnimChannelAsset> channels;
    };

    enum class SimpleColliderShape : uint8_t
    {
        Box = 0,
        Sphere = 1,
        Capsule = 2
    };

    // Simple collision primitive exported into .model.toml [[collision_primitives]],
    // later baked into the .model MiniPack SimpleColliderTable.
    struct SimpleCollider
    {
        SimpleColliderShape shape = SimpleColliderShape::Box;
        glm::vec3 center{ 0.0f };
        glm::vec3 half_extents{ 0.0f };
        glm::vec3 rotation{ 0.0f }; // euler XYZ radians (Jolt sEulerAngles convention)
        float radius = 0.0f;
        float half_height = 0.0f;
    };

    struct Model
    {
        std::string model_source;
        std::vector<std::unique_ptr<Material>> materials;
        std::vector<Scene> scenes;
        int32_t defaultScene { 0 };     // glTF 的 `scene` 字段：导出时优先取它，而不是写死 0
        std::vector<Node> nodes;        // nodes
        std::vector<Mesh> meshes;       // meshes (list of primitive indices)
        std::vector<Geometry> geometry; // unique geometry buffers
        std::vector<Primitive> primitives; // formerly subMeshes
        std::vector<Image> images;
        std::vector<Texture> textures;
        std::vector<Sampler> samplers;
        std::vector<SkinAsset> skins;
        std::vector<AnimAsset> animations;
        std::vector<SimpleCollider> simple_colliders;

        std::string GetBaseName() const
        {
            if (model_source.empty()) return std::string("scene");
            return std::filesystem::path(model_source).stem().string();
        }
    };
}
