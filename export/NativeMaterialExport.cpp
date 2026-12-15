#include "NativeMaterialExport.h"

#include "pure/Model.h"
#include "pure/PBRMaterial.h"
#include "pure/Texture.h"
#include "pure/Image.h"
#include "ExportFileNames.h"
#include "ImageMime.h"
#include "SanitizeName.h"

#include <fstream>
#include <iostream>
#include <sstream>
#include <iomanip>

namespace exporters
{
    namespace
    {
        // 短小 TOML 浮点：固定 4 位小数并去掉多余尾零（保底一位小数，保证 x.y 形态）
        std::string FmtF(float v)
        {
            std::ostringstream os;
            os << std::fixed << std::setprecision(4) << v;
            std::string s = os.str();
            size_t dot = s.find('.');
            if (dot != std::string::npos)
            {
                size_t last = s.find_last_not_of('0');
                if (last == dot) ++last;
                if (last + 1 < s.size()) s.erase(last + 1);
            }
            return s;
        }

        // 配方只承载贴图槽位，因子走 material_data 行。
        void WriteTextureSlot(std::ofstream &ofs, const char *slotName, const std::string &asset)
        {
            ofs << "\n[[textures]]\n"
                << "name = \"" << slotName << "\"\n"
                << "asset = \"" << asset << "\"\n"
                << "auto_mipmaps = true\n";
        }
    }

    std::string MakeExportedImageFileName(const pure::Model &model,
                                          std::size_t imageIndex,
                                          const std::string &baseName,
                                          const std::vector<ImageUsage> &usages)
    {
        if (imageIndex >= model.images.size()) return std::string();
        const auto &img = model.images[imageIndex];
        const std::string ext = GuessImageExtension(img.mimeType);
        std::string fileName = MakeImageFileName(baseName, img.name, static_cast<int32_t>(imageIndex), ext);
        if (img.name.empty() && imageIndex < usages.size() && usages[imageIndex] != ImageUsage::Unknown)
        {
            // base.image.<idx>.<ext> -> base.image.<idx>.<usage>.<ext>
            size_t pos = fileName.rfind(ext);
            if (pos != std::string::npos)
                fileName.insert(pos, std::string(".") + ImageUsageToString(usages[imageIndex]));
        }
        return fileName;
    }

    std::string TextureImageStem(const pure::Model &model,
                                 std::size_t textureIndex,
                                 const std::string &baseName,
                                 const std::vector<ImageUsage> &usages)
    {
        if (textureIndex >= model.textures.size()) return std::string();
        std::size_t img = model.textures[textureIndex].image;
        if (img >= model.images.size()) return std::string();
        const std::string fileName = MakeExportedImageFileName(model, img, baseName, usages);
        if (fileName.empty()) return std::string();
        // 去掉源扩展名，Tex2D 名干与图片名干一致
        const std::string ext = GuessImageExtension(model.images[img].mimeType);
        size_t dot = fileName.rfind(ext);
        return (dot == std::string::npos) ? fileName : fileName.substr(0, dot);
    }

    std::string MakeNativeRecipeName(const pure::Model &model, std::size_t materialIndex)
    {
        if (materialIndex >= model.materials.size())
            return std::string();

        const std::string baseName = model.GetBaseName();
        std::vector<std::string> candidates(model.materials.size());
        for (std::size_t i = 0; i < model.materials.size(); ++i)
        {
            const pure::Material *m = model.materials[i].get();
            const std::string raw = (m && !m->name.empty()) ? SanitizeName(m->name) : std::string();
            if (raw.empty())
                candidates[i] = "GLTF." + baseName + ".mat" + std::to_string(i);
            else
            {
                int count = 0;
                for (const auto &other : model.materials)
                    if (other && !other->name.empty() && SanitizeName(other->name) == raw)
                        ++count;
                candidates[i] = "GLTF." + baseName + "." + raw;
                if (count > 1)
                    candidates[i] += ".mat" + std::to_string(i);
            }
        }

        // Resolve accidental collisions between unnamed/indexed and named forms deterministically.
        for (std::size_t i = 0; i < candidates.size(); ++i)
        {
            for (std::size_t j = 0; j < candidates.size(); ++j)
            {
                if (i == j || candidates[i] != candidates[j] || j < i)
                    continue;
                // Both colliding entries get their index; unique by construction.
                candidates[i] += ".idx" + std::to_string(i);
                candidates[j] += ".idx" + std::to_string(j);
                break;
            }
        }
        return candidates[materialIndex];
    }

    std::string MakeNativeRecipeFileName(const pure::Model &model, std::size_t materialIndex)
    {
        const std::string name = MakeNativeRecipeName(model, materialIndex);
        return name.empty() ? std::string() : (name + ".recipe.toml");
    }

    std::string MakeNativeMaterialDataFileName(const pure::Model &model)
    {
        return model.GetBaseName() + ".material_data.toml";
    }

    bool ExportNativeMaterials(const pure::Model &model, const std::filesystem::path &targetDir, bool pack_orm)
    {
        if (model.materials.empty()) return true;

        std::error_code ec;
        std::filesystem::create_directories(targetDir, ec);

        std::vector<ImageUsage> usages;
        BuildImageUsage(model, usages);
        const std::string baseName = model.GetBaseName();

        // ---- 1. 逐材质配方 ----
        for (std::size_t i = 0; i < model.materials.size(); ++i)
        {
            const pure::PBRMaterial *mat = dynamic_cast<const pure::PBRMaterial*>(model.materials[i].get());
            const std::string recipeName = MakeNativeRecipeName(model, i);
            const std::string recipeFile = recipeName + ".recipe.toml";
            const auto recipePath = targetDir / recipeFile;

            if (!mat)
            {
                // The model pack still carries the explicit recipe identity. The file stays
                // absent so runtime reports an actionable material fallback instead of guessing.
                std::cerr << "[Recipe] Material " << i << " is not PBR; expected recipe not emitted: "
                          << recipePath.string() << "\n";
                continue;
            }
            if (model.materials[i]->name.empty())
                std::cerr << "[Recipe] Material " << i << " is unnamed; using deterministic identity "
                          << recipeName << "\n";

            // Existing assets are authored/patched material sources (e.g. hand-packed ORM):
            // never overwrite them implicitly. The pack explicitly references this exact path.
            if (std::filesystem::exists(recipePath, ec))
            {
                std::cout << "[Recipe] Preserving existing recipe: " << recipePath.string() << "\n";
                continue;
            }

            std::ofstream ofs(recipePath, std::ios::binary);
            if (!ofs)
            {
                std::cerr << "[Recipe] Cannot write: " << recipePath << "\n";
                return false;
            }

            ofs << "# Generated by GLTFConvert (source material index " << i
                << ", glTF name \"" << model.materials[i]->name << "\").\n";
            if (mat->alphaMode != pure::AlphaMode::Opaque)
                ofs << "# NOTE: source alphaMode is Mask/Blend; emitted as StandardOpaque.\n"
                       "#       Transparency requires manual recipe/render-state adjustment.\n";
            ofs << "schema = 1\n"
                << "name = \"" << recipeName << "\"\n"
                << "domain = \"StandardOpaque\"\n";

            auto refAsset = [&](const pure::TextureRef &ref) -> std::string
            {
                if (!ref.index) return std::string();
                const std::string stem = TextureImageStem(model, *ref.index, baseName, usages);
                if (stem.empty()) return std::string();
                return stem + ".Tex2D";
            };

            const std::string baseColor = refAsset(mat->pbr.baseColorTexture);
            if (!baseColor.empty()) WriteTextureSlot(ofs, "base_color", baseColor);

            if (mat->normalTexture)
            {
                const std::string asset = refAsset(*mat->normalTexture);
                if (!asset.empty()) WriteTextureSlot(ofs, "normal", asset);
            }

            // orm：引擎按 R=AO G=rough B=metal 解包，与 glTF 独立 occlusion 贴图不兼容。
            if (mat->pbr.metallicRoughnessTexture.index)
            {
                const bool differentOcclusion = mat->occlusionTexture && mat->occlusionTexture->index &&
                    *mat->occlusionTexture->index != *mat->pbr.metallicRoughnessTexture.index;
                if (differentOcclusion && pack_orm)
                {
                    const std::string asset = baseName + ".ORM." + std::to_string(i) + ".Tex2D";
                    WriteTextureSlot(ofs, "orm", asset);
                }
                else
                {
                    const std::string asset = refAsset(mat->pbr.metallicRoughnessTexture);
                    if (!asset.empty())
                    {
                        if (differentOcclusion)
                        {
                            ofs << "\n# WARNING: source occlusion and metallicRoughness are different images.\n"
                                   "#          This orm slot is wired to metallicRoughness only (R channel has\n"
                                   "#          no AO). Composite a real ORM offline (DamagedHelmet scheme) and\n"
                                   "#          point this slot at the new Tex2D.\n";
                            std::cerr << "[Recipe] Material " << i
                                      << ": occlusion image differs from metallicRoughness; ORM needs offline repack.\n";
                        }
                        WriteTextureSlot(ofs, "orm", asset);
                    }
                }
            }

            if (mat->emissiveTexture)
            {
                const std::string asset = refAsset(*mat->emissiveTexture);
                if (!asset.empty()) WriteTextureSlot(ofs, "emissive", asset);
            }

            ofs.close();
            std::cout << "[Recipe] Wrote " << recipePath << "\n";
        }

        // ---- 2. 材质数据块（行序 = glTF 材质下标）----
        {
            const std::string blockName = MakeNativeMaterialDataFileName(model);
            const auto blockPath = targetDir / blockName;
            if (std::filesystem::exists(blockPath, ec))
            {
                std::cout << "[MaterialData] Preserving existing block: " << blockPath.string() << "\n";
                return true;
            }
            std::ofstream ofs(blockPath, std::ios::binary);
            if (!ofs)
            {
                std::cerr << "[MaterialData] Cannot write: " << (targetDir / blockName) << "\n";
                return false;
            }
            ofs << "# Generated by GLTFConvert: PBRSurface factor block, one row per glTF "
                   "material index.\n";
            // 块名 = 文件名主干（与手写块同约定：TestExampleMaterialDataBlocks 校验 块名==stem）
            ofs << "schema = 1\n"
                << "name = \"" << baseName << "\"\n"
                << "target = \"PBRSurface\"\n";

            for (std::size_t i = 0; i < model.materials.size(); ++i)
            {
                const pure::PBRMaterial *mat = dynamic_cast<const pure::PBRMaterial*>(model.materials[i].get());
                float bc[4] = {1.f, 1.f, 1.f, 1.f};
                float metallic = 1.f, roughness = 1.f, normalScale = 1.f;
                if (mat)
                {
                    for (int c = 0; c < 4; ++c) bc[c] = mat->pbr.baseColorFactor[c];
                    metallic  = mat->pbr.metallicFactor;
                    roughness = mat->pbr.roughnessFactor;
                    if (mat->normalTexture) normalScale = mat->normalTexture->scale;
                }
                ofs << "\n[[rows]]\n"
                    << "base_color = [" << FmtF(bc[0]) << ", " << FmtF(bc[1]) << ", "
                    << FmtF(bc[2]) << ", " << FmtF(bc[3]) << "]\n"
                    << "metallic = " << FmtF(metallic) << "\n"
                    << "roughness = " << FmtF(roughness) << "\n"
                    << "normal_scale = " << FmtF(normalScale) << "\n";
            }
            ofs.close();
            std::cout << "[MaterialData] Wrote " << (targetDir / blockName) << "\n";
        }

        return true;
    }
}
