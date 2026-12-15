#pragma once
#include <filesystem>
#include <cstddef>

namespace exporters
{
    struct ModelExportData;
    bool WriteModelToml(const ModelExportData &data, std::size_t sceneIndex,
                        const std::filesystem::path &filePath);
}
