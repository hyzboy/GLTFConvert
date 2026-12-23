#include <filesystem>
#include <algorithm>
#include <string>
#include <vector>
#include <fstream>
#include <iostream>
#include <unordered_set>

#include "NativeMaterialExport.h"
#include "pure/Model.h"
#include "ModelExportData.h"
#include "ModelExportCollect.h"
#include "ModelExportCollectTextures.h"
#include "ExportImages.h"
#include "MeshExporter.h" // added
#include "ExportFileNames.h"
#include "ModelExportToml.h"
#include "ExportProxies.h"
#include "ExportCollision.h"
#include "ExportSkinAnim.h"
#include <nlohmann/json.hpp>
#include <glm/glm.hpp>

namespace exporters
{
    static void WriteStatsJson(const pure::Model &sm, const std::filesystem::path &targetDir, const std::string &baseName,
                               bool dgf_enabled)
    {
        nlohmann::json j;
        j["schema"] = 1;
        j["source"] = sm.model_source;
        j["counts"]["scenes"] = sm.scenes.size();
        j["counts"]["nodes"] = sm.nodes.size();
        j["counts"]["meshes"] = sm.meshes.size();
        j["counts"]["primitives"] = sm.primitives.size();
        j["counts"]["geometries"] = sm.geometry.size();
        j["counts"]["materials"] = sm.materials.size();
        j["counts"]["images"] = sm.images.size();
        j["counts"]["textures"] = sm.textures.size();

        size_t totalVertices = 0, totalTriangles = 0, totalClusters = 0, totalGroups = 0;
        for (const auto &g : sm.geometry)
        {
            const size_t vc = g.positions ? g.positions->size() : (g.attributes.empty() ? 0 : g.attributes[0].count);
            totalVertices += vc;
            if (g.indices) totalTriangles += g.indices->count / 3;
            if (g.meshlets)
            {
                totalClusters += g.meshlets->descriptors.size();
                totalGroups += g.meshlets->lod_groups.size();
            }
        }
        j["geometry"]["vertices"] = totalVertices;
        j["geometry"]["triangles"] = totalTriangles;
        j["geometry"]["clusters"] = totalClusters;
        j["geometry"]["lod_groups"] = totalGroups;
        j["geometry"]["dgf_enabled"] = dgf_enabled;

        bool first = true;
        glm::vec3 bmin(0), bmax(0);
        for (const auto &g : sm.geometry)
        {
            const auto &aabb = g.bounding_volume.aabb;
            if (first) { bmin = aabb.min; bmax = aabb.max; first = false; }
            else { bmin = glm::min(bmin, aabb.min); bmax = glm::max(bmax, aabb.max); }
        }
        if (!first)
        {
            j["bounds"]["aabb_min"] = { bmin.x, bmin.y, bmin.z };
            j["bounds"]["aabb_max"] = { bmax.x, bmax.y, bmax.z };
            j["bounds"]["size"] = { bmax.x - bmin.x, bmax.y - bmin.y, bmax.z - bmin.z };
        }
        const std::filesystem::path path = targetDir / (baseName + ".stats.json");
        std::ofstream ofs(path, std::ios::binary);
        if (ofs) ofs << j.dump(2);
    }
    void ExportGeometries(pure::Model *model,const std::filesystem::path &targetDir,
                          const pure::GeometryExportOptions &options);

    static std::string stem_noext(const std::filesystem::path &p)
    {
        return p.stem().string();
    }

    /// 选择要导出的场景：优先用 glTF 的默认场景（`scene` 字段，规范要求客户端优先使用它）。
    /// 此前写死 0 ⇒ 多场景资产导出的是**非默认场景**（实测 `MultipleScenes`：`scene=1`，
    /// 却导出了 scene 0 的节点/网格）。越界或未设置时回落到 0。
    static std::size_t SelectDefaultScene(const pure::Model &model)
    {
        if (model.scenes.empty())
            return 0;
        const int32_t ds = model.defaultScene;
        if (ds < 0 || ds >= static_cast<int32_t>(model.scenes.size()))
            return 0;
        return static_cast<std::size_t>(ds);
    }

    // New extended version with flags
    bool ExportPureModel(pure::Model &sm,const std::filesystem::path &outDir,bool exportImagesFlag,bool imagesOnly,
                         const ExportOptions &exportOptions)
    {
        std::filesystem::path baseDir=outDir.empty()
            ?std::filesystem::path(sm.model_source).parent_path()
            :outDir;

        std::error_code ec;
        std::filesystem::create_directories(baseDir,ec);

        const std::string baseName=stem_noext(sm.model_source);
        std::filesystem::path targetDir=baseDir/(baseName+".ModelAsset");
        std::filesystem::create_directories(targetDir,ec);

        const std::size_t sceneIndex = SelectDefaultScene(sm);

        // 场景集合：多场景时**全部**导出（A4），所以图像过滤要取**所有场景**的并集 ——
        // 否则"只被非默认场景引用的贴图"会被漏掉，那个场景的产物就会缺贴图。
        CollectedIndices collected;
        if (!sm.scenes.empty())
        {
            auto merge=[&](std::vector<int32_t> &dst, const std::vector<int32_t> &src)
            {
                dst.insert(dst.end(), src.begin(), src.end());
                std::sort(dst.begin(), dst.end());
                dst.erase(std::unique(dst.begin(), dst.end()), dst.end());
            };
            for (const auto &scene : sm.scenes)
            {
                const CollectedIndices one = CollectSceneIndices(sm, scene);
                merge(collected.nodes, one.nodes);
                merge(collected.primitives, one.primitives);
                merge(collected.materials, one.materials);
                merge(collected.geometries, one.geometries);
            }
        }

        // Gather used texture / image / sampler indices (still needed for image export filtering)
        std::vector<std::size_t> usedTextures; // unused now after removal of textures list export
        std::vector<std::size_t> usedImages;
        std::vector<std::size_t> usedSamplers; // unused now
        CollectUsedTextures(sm,collected,usedTextures,usedImages,usedSamplers);

        if(imagesOnly)
        {
            if(exportImagesFlag)
            {
                std::cout << "[Export] Images-only mode: exporting images...\n";
                ExportImages(sm,targetDir,&usedImages,exportOptions.pack_orm);
            }
            else
            {
                std::cout << "[Export] Images-only mode but exportImagesFlag==false (nothing to do).\n";
            }
            return true; // done
        }

        // 阶段四：废弃 .material JSON 逐材质落盘，改为原生 recipe.toml + material_data.toml。
        // .model MaterialTable(tag 9) 仍写 .material 文件名字符串 —— 引擎靠它承载材质名。
        if(!ExportNativeMaterials(sm,targetDir,exportOptions.pack_orm)) return false;
        ExportGeometries(&sm,targetDir,exportOptions.geometry);
        {
            ProxyExportOptions proxyOptions;
            proxyOptions.shadow_proxy = exportOptions.shadow_proxy;
            proxyOptions.discrete_lod = exportOptions.discrete_lod;
            proxyOptions.discrete_lod_levels = exportOptions.discrete_lod_levels;
            ExportProxies(sm, targetDir, proxyOptions);
            if (!ExportCollision(sm, targetDir, exportOptions.collision_mode)) return false;
        }
        std::vector<ExportedSkeletonRef> exportedSkeletons;
        std::vector<ExportedAnimationRef> exportedAnimations;
        if (exportOptions.with_skeleton)
            exportedSkeletons = ExportSkeletons(sm, targetDir);
        if (exportOptions.with_anim)
            exportedAnimations = ExportAnimations(sm, targetDir);
        const std::vector<std::string> collisionFiles =
            (exportOptions.collision_mode != 0) ? ListCollisionFiles(sm) : std::vector<std::string>{};
        if(!ExportMeshes(sm,targetDir)) return false;
        if(exportOptions.write_stats_json)
            WriteStatsJson(sm,targetDir,baseName,exportOptions.geometry.dgf_enabled);

        if(exportImagesFlag)
        {
            ExportImages(sm,targetDir,&usedImages,exportOptions.pack_orm);
        }
        else
        {
            std::cout << "[Export] Image export disabled by command line flag.\n";
        }

        if(!sm.scenes.empty())
        {
            // 多场景：逐个导出作者态 `<base>.sceneN.model.toml`；
            // 单场景：`<base>.model.toml`。二进制 `.model` 只由 AssetBakeTool 生成。
            const bool multiScene = sm.scenes.size() > 1;
            for(std::size_t si=0; si<sm.scenes.size(); ++si)
            {
                const std::string sceneName = multiScene
                                            ? ("scene" + std::to_string(si))
                                            : std::string();

                auto data=BuildModelExportData(sm,si,baseName);
                for (const auto &s : exportedSkeletons)
                    data.skeletons.push_back({ s.name, s.file, s.skeletonRootNode });
                for (const auto &a : exportedAnimations)
                    data.animations.push_back({ a.name, a.file });

                auto tomlPath=targetDir/MakeModelTomlFileName(baseName,sceneName);
                if(!WriteModelToml(data,si,tomlPath,exportOptions.import_info,collisionFiles,sm.simple_colliders)) return false;
            }
        }

        return true;
    }

    // Backward compatible wrapper (default: export images, not images-only)
    bool ExportPureModel(pure::Model &sm,const std::filesystem::path &outDir)
    {
        const ExportOptions defaultOptions;
        return ExportPureModel(sm,outDir,true,false,defaultOptions);
    }
}
