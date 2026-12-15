#include <fastgltf/core.hpp>
#include <fastgltf/tools.hpp>
#include <iostream>
#include <vector>

#include "gltf/GLTFMaterial.h"
#include "gltf/GLTFPrimitive.h"
#include "gltf/GLTFMesh.h"
#include "gltf/GLTFNode.h"
#include "gltf/GLTFScene.h"
#include "gltf/GLTFModel.h"
#include <algorithm>
#include "gltf/import/GLTFExtensions.h"
#include "gltf/import/GLTFImporter.h"

namespace gltf
{
    // Forward declarations (headers removed)
    void ImportMaterials(const fastgltf::Asset &asset,std::vector<GLTFMaterial> &materials);
    bool ImportPrimitives(const fastgltf::Asset &asset,std::vector<GLTFPrimitive> &primitives,const char *&error,
                          const std::vector<size_t> &excludedMeshes);
    void ImportMeshes(const fastgltf::Asset &asset,std::vector<GLTFMesh> &meshes,
                      const std::vector<size_t> &excludedMeshes);
    bool ImportNodes(const fastgltf::Asset &asset,std::vector<GLTFNode> &nodes);
    void ImportScenes(const fastgltf::Asset &asset,std::vector<GLTFScene> &scenes);
    void RotatePrimitivesYUpToZUp(std::vector<GLTFPrimitive> &primitives);
    void ImportImages(const fastgltf::Asset &asset,std::vector<GLTFImage> &images);
    void ImportTextures(const fastgltf::Asset &asset,std::vector<GLTFTexture> &textures);
    void ImportSamplers(const fastgltf::Asset &asset,std::vector<GLTFSampler> &samplers);

    bool ImportFastGLTF(const std::filesystem::path &inputPath,GLTFModel &outModel,const char *&error)
    {
        // 先自己预筛必需扩展：fastgltf 的"必需扩展未启用"失败路径在本项目里不干净
        // （实测：打一行错误后进程挂住 >120s 或被 abort、rc=3，且不打印主程序的
        // `[Error] Conversion failed:`）⇒ 这类输入绝不交给它。
        // 启用/拒绝清单见 gltf/import/GLTFExtensions.cpp；"能解析但效果未实现"的给明确告警（不静默降级）。
        const ExtensionCheck extCheck=CheckRequiredExtensions(inputPath);
        if(!extCheck.ok)
        {
            std::cerr<<"[Import] 错误：源文件要求的扩展无法转换 —— "<<extCheck.error
                     <<"；请在 DCC 中关闭该扩展（或预处理）后重新导出\n";
            return false;
        }
        for(const auto &name:extCheck.unhandled)
        {
            std::cerr<<"[Import] 警告：源文件要求扩展 "<<name
                     <<"，转换器已启用解析但**未实现其效果**，导出结果不含该效果\n";
        }

        fastgltf::Parser parser{EnabledExtensions()};
        auto dataRes=fastgltf::GltfDataBuffer::FromPath(inputPath);

        if(dataRes.error()!=fastgltf::Error::None)
        {
            std::cerr<<"[Import] Read failed: "<<fastgltf::getErrorMessage(dataRes.error())<<"\n";
            return false;
        }

        auto data=std::move(dataRes.get());

        constexpr fastgltf::Options options=fastgltf::Options::LoadExternalBuffers
            |fastgltf::Options::LoadGLBBuffers
            |fastgltf::Options::GenerateMeshIndices;

        auto parent=inputPath.parent_path();
        auto assetRes=parser.loadGltf(data,parent,options);

        if(assetRes.error()!=fastgltf::Error::None)
        {
            std::cerr<<"[Import] Parse failed: "<<fastgltf::getErrorMessage(assetRes.error())<<"\n";
            return false;
        }

        fastgltf::Asset asset=std::move(assetRes.get());

        outModel.source=std::filesystem::absolute(inputPath).string();

        ImportMaterials(asset,outModel.materials);
        if(!ImportNodes(asset,outModel.nodes))
        {
            std::cerr<<"[Import] 转换中止：节点局部变换无法用 TRS 表示（原因见上），已放弃本次转换\n";
            return false;
        }
        std::vector<size_t> excludedMeshes;
        std::vector<size_t> collisionNodes;
        ExtractSimpleColliders(asset,outModel.nodes,outModel.simple_colliders,excludedMeshes,collisionNodes);
        outModel.primitives.clear();
        outModel.primitives.reserve([&] { std::size_t c=0; for(auto &m:asset.meshes) c+=m.primitives.size(); return c; }());
        if(!ImportPrimitives(asset,outModel.primitives,error,excludedMeshes))
            return false;
        ImportMeshes(asset,outModel.meshes,excludedMeshes);
        ImportScenes(asset,outModel.scenes);
        // Remove collision helper nodes from scene hierarchy.
        for(auto &n:outModel.nodes)
            n.children.erase(std::remove_if(n.children.begin(),n.children.end(),
                [&](size_t c){ return std::find(collisionNodes.begin(),collisionNodes.end(),c)!=collisionNodes.end(); }),
                n.children.end());
        for(auto &s:outModel.scenes)
            s.nodes.erase(std::remove_if(s.nodes.begin(),s.nodes.end(),
                [&](size_t c){ return std::find(collisionNodes.begin(),collisionNodes.end(),c)!=collisionNodes.end(); }),
                s.nodes.end());
        outModel.default_scene=static_cast<int32_t>(asset.defaultScene.value_or(0));
        ImportImages(asset,outModel.images);
        ImportTextures(asset,outModel.textures);
        ImportSamplers(asset,outModel.samplers);
        ImportSkinAnimations(asset,outModel);

        // 节点局部变换的 Y-up→Z-up 转换与镜像感知分解在 ToNodeTransform() 内完成
        // （见 gltf/ToNodeTransform.cpp）；这里只转换图元顶点。
        RotatePrimitivesYUpToZUp(outModel.primitives);
        return true;
    }
} // namespace gltf
