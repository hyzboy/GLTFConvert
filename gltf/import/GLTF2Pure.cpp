#include "gltf/GLTFModel.h"
#include "gltf/GLTFTexture.h"
#include "pure/Model.h"
#include "gltf/convert/UniqueGeometryMapping.h"
#include "gltf/convert/ComputeMeshBounds.h"
#include "gltf/import/SamplerMapping.h"
#include "gltf/ConvertSettings.h"
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <unordered_map>

namespace gltf
{
    static void CopySkins(const GLTFModel &src, pure::Model &dst)
    {
        glm::mat4 R = glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(1, 0, 0));
        glm::mat4 Rt = glm::transpose(R);
        std::unordered_map<int32_t, int32_t> nodeParent;
        for (size_t i = 0; i < src.nodes.size(); ++i)
            for (int32_t c : src.nodes[i].children)
                nodeParent[c] = static_cast<int32_t>(i);

        for (const auto &skin : src.skins)
        {
            pure::SkinAsset out;
            out.name = skin.name;
            out.skeleton_root = skin.skeleton;
            std::unordered_map<int32_t, int32_t> jointIndex;
            for (size_t j = 0; j < skin.joints.size(); ++j)
                jointIndex[static_cast<int32_t>(skin.joints[j])] = static_cast<int32_t>(j);
            for (size_t j = 0; j < skin.joints.size(); ++j)
            {
                const int32_t nodeIdx = static_cast<int32_t>(skin.joints[j]);
                out.joint_nodes.push_back(nodeIdx);
                if (nodeIdx >= 0 && nodeIdx < static_cast<int32_t>(src.nodes.size()))
                {
                    out.joint_names.push_back(src.nodes[nodeIdx].name);
                    out.bind_pose.push_back(src.nodes[nodeIdx].transform.trs);
                }
                else
                {
                    out.joint_names.push_back(std::string());
                    out.bind_pose.push_back(TRS{});
                }
                int32_t parentJoint = -1;
                auto pit = nodeParent.find(nodeIdx);
                if (pit != nodeParent.end())
                {
                    auto jit = jointIndex.find(pit->second);
                    if (jit != jointIndex.end()) parentJoint = jit->second;
                }
                out.joint_parents.push_back(parentJoint);
            }
            for (size_t j = 0; j < skin.joints.size(); ++j)
            {
                glm::mat4 m(1.0f);
                if (j * 16 + 15 < skin.inverseBindMatrices.size())
                {
                    m = glm::make_mat4(&skin.inverseBindMatrices[j * 16]);
                    m = R * m * Rt;
                }
                const float *p = glm::value_ptr(m);
                out.inverse_bind_matrices.insert(out.inverse_bind_matrices.end(), p, p + 16);
            }
            dst.skins.push_back(std::move(out));
        }
    }

    static void CopyAnimations(const GLTFModel &src, pure::Model &dst)
    {
        glm::quat r = glm::angleAxis(glm::radians(90.0f), glm::vec3(1, 0, 0));
        glm::quat rInv = glm::inverse(r);
        for (const auto &anim : src.animations)
        {
            pure::AnimAsset out;
            out.name = anim.name;
            for (const auto &ch : anim.channels)
            {
                pure::AnimChannelAsset ac;
                ac.node = ch.nodeIndex == SIZE_MAX ? -1 : static_cast<int32_t>(ch.nodeIndex);
                ac.path = static_cast<uint32_t>(ch.path);
                ac.interpolation = static_cast<uint32_t>(ch.interpolation);
                ac.times = ch.times;
                ac.values = ch.values;
                const size_t time_count = ac.times.size();
                const size_t per_key = time_count > 0 ? (ac.values.size() / time_count) : 0;
                ac.value_stride = static_cast<uint32_t>(per_key);
                if (ch.path == 3)
                {
                    ac.target_count = static_cast<uint32_t>(ch.interpolation == 2 ? (per_key / 3) : per_key);
                }
                if (ch.path == 0) // T: (x,y,z) -> (x,-z,y)
                {
                    for (size_t i = 0; i + 2 < ac.values.size(); i += 3)
                    {
                        const float x = ac.values[i], y = ac.values[i + 1], z = ac.values[i + 2];
                        ac.values[i] = x; ac.values[i + 1] = -z; ac.values[i + 2] = y;
                    }
                }
                else if (ch.path == 2) // S: 轴向缩放在 R·diag(s)·R⁻¹ 下为 (x,z,y)，不能带入负号
                {
                    for (size_t i = 0; i + 2 < ac.values.size(); i += 3)
                    {
                        const float x = ac.values[i], y = ac.values[i + 1], z = ac.values[i + 2];
                        ac.values[i] = x; ac.values[i + 1] = z; ac.values[i + 2] = y;
                    }
                }
                else if (ch.path == 1) // R: quaternion (x,y,z,w)
                {
                    for (size_t i = 0; i + 3 < ac.values.size(); i += 4)
                    {
                        glm::quat q(ac.values[i + 3], ac.values[i], ac.values[i + 1], ac.values[i + 2]);
                        glm::quat q2 = r * q * rInv;
                        ac.values[i] = q2.x; ac.values[i + 1] = q2.y; ac.values[i + 2] = q2.z; ac.values[i + 3] = q2.w;
                    }
                }
                out.channels.push_back(std::move(ac));
            }
            dst.animations.push_back(std::move(out));
        }
    }

    void                    CopyMaterials(                      std::vector<std::unique_ptr<pure::Material>> &     dstMaterials,   const std::vector<GLTFMaterial> &   srcMaterials, const pure::Model &model);
    void                    CopyScenes(                         std::vector<pure::Scene> &        dstScenes,      const std::vector<GLTFScene> &      srcScenes);
    void                    CopyNodes(                          std::vector<pure::Node> &         dstNodes,       const std::vector<GLTFNode> &       srcNodes);
    void                    CopySamplers(                       std::vector<pure::Sampler> &      dstSamplers,    const std::vector<GLTFSampler> &    srcSamplers);
    void                    CopyImages(                         std::vector<pure::Image> &        dstImages,      const std::vector<GLTFImage> &      srcImages);
    void                    CopyTextures(                       std::vector<pure::Texture> &      dstTextures,    const std::vector<GLTFTexture> &    srcTextures);
    UniqueGeometryMapping   BuildUniqueGeometryMapping(const    std::vector<GLTFPrimitive> &prims);
    bool                    CreateUniqueGeometryEntries(        std::vector<pure::Geometry> &     dstGeometry,    const std::vector<GLTFPrimitive> &  prims,      const gltf::UniqueGeometryMapping &map, const ConvertSettings &settings, std::vector<std::string> &build_reports, std::string &error);
    void                    BuildPrimitives(                    std::vector<pure::Primitive> &    dst,            const std::vector<GLTFPrimitive> &  prims,      const gltf::UniqueGeometryMapping &map);
    void                    BuildMeshes(                        std::vector<pure::Mesh> &         dstMeshes,      const std::vector<GLTFMesh> &       srcMeshes);

    bool ConvertFromGLTF(const GLTFModel &src, pure::Model &dst, const ConvertSettings &settings, std::vector<std::string> &build_reports, std::string &error)
    {
        dst.model_source = src.source;

        // we need images/textures/samplers before collecting references in materials
        gltf::CopyImages(dst.images, src.images);
        gltf::CopyTextures(dst.textures, src.textures);
        gltf::CopySamplers(dst.samplers, src.samplers);

        gltf::CopyMaterials(dst.materials, src.materials, dst);
        gltf::CopyScenes(dst.scenes, src.scenes);
        dst.defaultScene = src.default_scene;
        gltf::CopyNodes(dst.nodes, src.nodes);

        auto uniqueMap = gltf::BuildUniqueGeometryMapping(src.primitives);
        if (!gltf::CreateUniqueGeometryEntries(dst.geometry, src.primitives, uniqueMap, settings, build_reports, error))
            return false;
        gltf::BuildPrimitives(dst.primitives, src.primitives, uniqueMap);
        gltf::BuildMeshes(dst.meshes, src.meshes);
        CopySkins(src, dst);
        CopyAnimations(src, dst);
        dst.simple_colliders = src.simple_colliders;

        // compute mesh-level bounds from geometry positions
        convert::ComputeMeshBounds(dst);

        return true;
    }

    void CopySamplers(std::vector<pure::Sampler> &dstSamplers, const std::vector<GLTFSampler> &srcSamplers)
    {
        dstSamplers.reserve(srcSamplers.size());
        for (const auto &s : srcSamplers)
        {
            pure::Sampler ps;
            ps.wrapS = MapWrapModeFromGLTF(s.wrapS);
            ps.wrapT = MapWrapModeFromGLTF(s.wrapT);
            ps.magFilter = MapFilterModeFromGLTF(s.magFilter);
            ps.minFilter = MapFilterModeFromGLTF(s.minFilter);
            dstSamplers.push_back(std::move(ps));
        }
    }

    void CopyImages(std::vector<pure::Image> &dstImages, const std::vector<GLTFImage> &srcImages)
    {
        dstImages.reserve(srcImages.size());
        for (const auto &i : srcImages)
        {
            pure::Image pi;
            pi.name = i.name;
            pi.mimeType = i.mimeType;
            pi.data = i.data;
            pi.uri = i.uri;
            dstImages.push_back(std::move(pi));
        }
    }

    void CopyTextures(std::vector<pure::Texture> &dstTextures, const std::vector<GLTFTexture> &srcTextures)
    {
        dstTextures.reserve(srcTextures.size());
        for (const auto &t : srcTextures)
        {
            pure::Texture pt;
            pt.sampler = t.sampler;
            // Assuming image is always present as per GLTF spec
            if (t.image) {
                pt.image = *t.image;
            } else {
                // Handle missing image, perhaps set to 0 or throw error
                pt.image = 0; // Default or error
            }
            dstTextures.push_back(std::move(pt));
        }
    }
} // namespace gltf
