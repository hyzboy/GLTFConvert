#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace pure { struct Model; }

namespace exporters
{
    enum CollisionMode
    {
        CollisionNone = 0,
        CollisionTriMesh = 1,
        CollisionConvex = 2,
        CollisionVHACD = 3
    };

    // Relative file names (no directory) of .collision files produced for a model.
    std::vector<std::string> ListCollisionFiles(const pure::Model &model);

    void ExportCollision(const pure::Model &model, const std::filesystem::path &targetDir, int mode);
}
