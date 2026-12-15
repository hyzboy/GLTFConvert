#include "gltf/GLTFModel.h"
#include "gltf/GLTFTexture.h"
#include "pure/Model.h"
#include "gltf/convert/UniqueGeometryMapping.h"
#include "gltf/convert/ComputeMeshBounds.h"
#include "gltf/import/SamplerMapping.h"
#include "gltf/ConvertSettings.h"

namespace gltf
{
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
