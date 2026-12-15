#pragma once

#include <filesystem>

namespace pure { struct Model; }

namespace exporters
{
    void ExportSkeletons(const pure::Model &model, const std::filesystem::path &targetDir);
    void ExportAnimations(const pure::Model &model, const std::filesystem::path &targetDir);
}
