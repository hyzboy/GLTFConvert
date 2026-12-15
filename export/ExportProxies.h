#pragma once

#include <filesystem>

namespace pure { struct Model; }

namespace exporters
{
    struct ProxyExportOptions
    {
        bool shadow_proxy = false;
        bool discrete_lod = false;
        int discrete_lod_levels = 3;
    };

    void ExportProxies(const pure::Model &model, const std::filesystem::path &targetDir,
                       const ProxyExportOptions &options);
}
