#pragma once
#include <filesystem>
#include <cstddef>

namespace exporters
{
    struct ModelExportData;
    struct ModelImportInfo;
    bool WriteModelToml(const ModelExportData &data, std::size_t sceneIndex,
                        const std::filesystem::path &filePath,
                        const ModelImportInfo &importInfo,
                        const std::vector<std::string> &collisionFiles);
}
