#include "ExportImages.h"
#include "pure/Model.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unordered_set>
#include <cstdlib>
#include "ExportFileNames.h"
#include "NativeMaterialExport.h" // shared image naming with recipe writer
#include "ImageMime.h" // added
#include "ImageUsage.h" // new usage inference
#include "TexConv.h" // texconv availability
#include "pure/PBRMaterial.h"
#include <cstdlib>
#include <string>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace exporters
{
    namespace
    {
        struct DecodedImage
        {
            int w = 0, h = 0, comp = 0;
            unsigned char *pixels = nullptr;
            ~DecodedImage() { if (pixels) stbi_image_free(pixels); }
        };

        static bool DecodeImage(const pure::Image &img, const pure::Model &model, DecodedImage &out)
        {
            if (img.data && !img.data->empty())
            {
                out.pixels = stbi_load_from_memory(reinterpret_cast<const stbi_uc *>(img.data->data()),
                    static_cast<int>(img.data->size()), &out.w, &out.h, &out.comp, 0);
                return out.pixels != nullptr;
            }
            if (img.uri && !img.uri->empty())
            {
                const std::filesystem::path p = std::filesystem::path(model.model_source).parent_path() / *img.uri;
                out.pixels = stbi_load(p.string().c_str(), &out.w, &out.h, &out.comp, 0);
                return out.pixels != nullptr;
            }
            return false;
        }

        static unsigned char SampleChannel(const DecodedImage &img, int x, int y, int ch)
        {
            if (x < 0) x = 0; if (x >= img.w) x = img.w - 1;
            if (y < 0) y = 0; if (y >= img.h) y = img.h - 1;
            const int c = (img.comp < 3) ? 0 : ch;
            return img.pixels[(y * img.w + x) * img.comp + c];
        }

        static void ExportOrmPackages(const pure::Model &model, const std::filesystem::path &targetDir,
                                      const std::vector<ImageUsage> &usages,
                                      std::vector<std::size_t> &skipImages)
        {
            (void)usages;
            const std::string baseName = model.GetBaseName();
            for (std::size_t mi = 0; mi < model.materials.size(); ++mi)
            {
                const auto *mat = dynamic_cast<const pure::PBRMaterial *>(model.materials[mi].get());
                if (!mat) continue;
                if (!mat->occlusionTexture || !mat->occlusionTexture->index) continue;
                if (!mat->pbr.metallicRoughnessTexture.index) continue;
                const std::size_t occTex = *mat->occlusionTexture->index;
                const std::size_t mrTex = *mat->pbr.metallicRoughnessTexture.index;
                if (occTex == mrTex) continue;
                if (occTex >= model.textures.size() || mrTex >= model.textures.size()) continue;
                const std::size_t occImg = model.textures[occTex].image;
                const std::size_t mrImg = model.textures[mrTex].image;
                if (occImg >= model.images.size() || mrImg >= model.images.size()) continue;

                DecodedImage occ, mr;
                if (!DecodeImage(model.images[occImg], model, occ)) continue;
                if (!DecodeImage(model.images[mrImg], model, mr)) continue;
                if (occ.w <= 0 || occ.h <= 0 || mr.w <= 0 || mr.h <= 0) continue;

                std::vector<unsigned char> orm(static_cast<size_t>(occ.w) * occ.h * 3);
                for (int y = 0; y < occ.h; ++y)
                {
                    for (int x = 0; x < occ.w; ++x)
                    {
                        const int mx = x * mr.w / occ.w;
                        const int my = y * mr.h / occ.h;
                        orm[(y * occ.w + x) * 3 + 0] = SampleChannel(occ, x, y, 0);
                        orm[(y * occ.w + x) * 3 + 1] = SampleChannel(mr, mx, my, 1);
                        orm[(y * occ.w + x) * 3 + 2] = SampleChannel(mr, mx, my, 2);
                    }
                }
                const std::filesystem::path ormPng = targetDir / (baseName + ".ORM." + std::to_string(mi) + ".png");
                if (!stbi_write_png(ormPng.string().c_str(), occ.w, occ.h, 3, orm.data(), occ.w * 3))
                    continue;
                texconv::ConvertOptions opts;
                std::error_code ec;
                if (!texconv::Convert(ormPng, ormPng, opts))
                    std::cerr << "[Export] ORM TexConv conversion failed: " << ormPng.string() << "\n";
                else
                    std::filesystem::remove(ormPng, ec);
                skipImages.push_back(occImg);
            }
        }
    }
    // Helper: copy or convert external image file with usage info
    static bool CopyImageFileWithUsage(const std::filesystem::path &srcPath,
                                       const std::filesystem::path &dstPath,
                                       ImageUsage usage)
    {
        texconv::ConvertOptions opts;
        if(usage == ImageUsage::Normal || usage == ImageUsage::ClearcoatNormal)
            opts.normal_map = true;

        // Try TexConv convert first
        if(texconv::Convert(srcPath, dstPath, opts))
        {
            return true;
        }

        // Fallback to plain file copy
        std::error_code ec;
        std::filesystem::copy_file(srcPath, dstPath, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec)
        {
            std::cerr << "[Export] Copy image failed: " << srcPath << " -> " << dstPath << " : " << ec.message() << "\n";
            return false;
        }
        std::cout << "[Export] Copied external image: " << srcPath << " -> " << dstPath << " (" << ImageUsageToString(usage) << ")\n";
        return true;
    }

    bool ExportImages(const pure::Model &model,const std::filesystem::path &targetDir,const std::vector<std::size_t> *allowedImageIndices, bool pack_orm)
    {
        if (model.images.empty()) return true;

        std::unordered_set<std::size_t> allowed;
        if (allowedImageIndices)
            allowed.insert(allowedImageIndices->begin(), allowedImageIndices->end());

        const std::string baseName = model.GetBaseName();

        // precompute usage classification
        std::vector<ImageUsage> usages; BuildImageUsage(model, usages);
        std::vector<std::size_t> ormSkip;
        if (pack_orm)
            ExportOrmPackages(model, targetDir, usages, ormSkip);

        for (std::size_t i = 0; i < model.images.size(); ++i)
        {
            if (allowedImageIndices && !allowed.count(i))
                continue;
            bool skip = false;
            for (std::size_t s : ormSkip) if (s == i) { skip = true; break; }
            if (skip) continue;

            const auto &img = model.images[i];
            const std::string fileName = MakeExportedImageFileName(model, i, baseName, usages);
            auto outPath = targetDir / fileName;

            // Preserve hand-edited/converted textures: if the converted asset already
            // exists, the explicit recipe keeps referencing it and we do not overwrite it.
            std::filesystem::path produced = outPath;
            produced.replace_extension();
            produced += ".Tex2D";
            std::error_code exists_ec;
            if (std::filesystem::exists(produced, exists_ec))
            {
                std::cout << "[Export] Preserving existing texture: " << produced.string() << "\n";
                continue;
            }

            if (img.data && !img.data->empty())
            {
                // embedded image data
                std::ofstream ofs(outPath, std::ios::binary);
                if (!ofs)
                {
                    std::cerr << "[Export] Failed to write image: " << outPath << "\n";
                    return false;
                }
                ofs.write(reinterpret_cast<const char *>(img.data->data()), static_cast<std::streamsize>(img.data->size()));
                ofs.close();
                std::cout << "[Export] Wrote embedded image: " << outPath << " (" << ImageUsageToString(usages[i]) << ")\n";
                // 内嵌贴图也走 TexConv 直出 .Tex2D（配方引用的是 .Tex2D 资产名）
                texconv::ConvertOptions opts;
                if(usages[i] == ImageUsage::Normal || usages[i] == ImageUsage::ClearcoatNormal)
                    opts.normal_map = true;
                if (texconv::Convert(outPath, outPath, opts))
                {
                    // 与外部 URI 分支口径一致：成功转换后不留中间原图
                    std::error_code tec;
                    std::filesystem::remove(outPath, tec);
                }
                else
                    std::cout << "[Export] TexConv unavailable/failed; embedded image kept as-is (run TexConv manually).\n";
                continue;
            }
            else if (img.uri && !img.uri->empty())
            {
                // external image URI - copy from source directory
                std::filesystem::path srcDir = std::filesystem::path(model.model_source).parent_path();
                std::filesystem::path srcPath = srcDir / *img.uri;
                if(!CopyImageFileWithUsage(srcPath, outPath, usages[i]))
                    return false;
                continue;
            }
            std::cout << "[Export] Skipped image index " << i << " (no data, no uri, usage=" << ImageUsageToString(usages[i]) << ").\n";
        }
        return true;
    }
}
