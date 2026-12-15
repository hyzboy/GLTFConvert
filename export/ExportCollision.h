#pragma once

#include <filesystem>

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

    void ExportCollision(const pure::Model &model, const std::filesystem::path &targetDir, int mode);
}
