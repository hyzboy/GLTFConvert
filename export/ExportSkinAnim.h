#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace pure { struct Model; }

namespace exporters
{
    struct ExportedSkeletonRef
    {
        std::string name;
        std::string file;
        int32_t skeletonRootNode = -1;
    };

    struct ExportedAnimationRef
    {
        std::string name;
        std::string file;
    };

    std::vector<ExportedSkeletonRef> ExportSkeletons(const pure::Model &model, const std::filesystem::path &targetDir);
    std::vector<ExportedAnimationRef> ExportAnimations(const pure::Model &model, const std::filesystem::path &targetDir);
}
