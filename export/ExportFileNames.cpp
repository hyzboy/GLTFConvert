#include "ExportFileNames.h"

namespace exporters
{
    // ------------------------------------------------------------
    // File name builders
    // ------------------------------------------------------------
    std::string MakeGeometryFileName(const std::string &baseName, int32_t geometryIndex, int32_t totalGeometryCount /* = -1 */)
    {
        if (totalGeometryCount == 1)
            return baseName + ".geometry";
        return baseName + "." + std::to_string(geometryIndex) + ".geometry";
    }

    std::string MakeMaterialFileName(const std::string &baseName, const std::string &matName, int32_t materialIndex, int32_t totalMaterialCount /* = -1 */)
    {
        if (totalMaterialCount == 1)
        {
            if (!matName.empty())
                return baseName + "." + SanitizeName(matName) + ".material";
            return baseName + ".material";
        }

        std::string front = baseName + "." + std::to_string(materialIndex) + ".";

        if (!matName.empty())
            return front + SanitizeName(matName) + ".material";

        return front + ".material";
    }

    std::string MakeImageFileName(const std::string &baseName, const std::string &imageName, int32_t imageIndex, const std::string &ext)
    {
        if (!imageName.empty())
            return baseName + "." + SanitizeName(imageName) + ext;
        return baseName + ".image." + std::to_string(imageIndex) + ext;
    }

    std::string MakeTexturesJsonFileName(const std::string &baseName, const std::string &sceneName)
    {
        return baseName + "." + sceneName + ".textures";
    }

    std::string MakeModelJsonFileName(const std::string &baseName, const std::string &sceneName)
    {
        // sceneName 为空 ⇒ 单场景：`<base>.json`；多场景：`<base>.sceneN.json`。
        if (sceneName.empty())
            return baseName + ".json";
        return baseName + "." + sceneName + ".json";
    }

    std::string MakeModelPackFileName(const std::string &baseName, const std::string &sceneName)
    {
        // sceneName 为空 ⇒ 单场景：`<base>.model`；多场景：`<base>.sceneN.model`。
        if (sceneName.empty())
            return baseName + ".model";
        return baseName + "." + sceneName + ".model";
    }

    std::string MakeMeshFileName(const std::string &baseName, const std::string &meshName, int32_t meshIndex, int32_t totalMeshCount /* = -1 */)
    {
        if (totalMeshCount == 1)
        {
            if (!meshName.empty())
                return baseName + "." + SanitizeName(meshName) + ".mesh";
            return baseName + ".mesh";
        }

        std::string front = baseName + "." + std::to_string(meshIndex) + ".";
        if (!meshName.empty())
            return front + SanitizeName(meshName) + ".mesh";
        return front + ".mesh"; // results in baseName.index..mesh when unnamed (keeps previous behavior)
    }
}
