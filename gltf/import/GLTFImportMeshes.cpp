#include <fastgltf/core.hpp>
#include <vector>
#include <algorithm>
#include "gltf/GLTFMesh.h"

namespace gltf
{
    void ImportMeshes(const fastgltf::Asset &asset,std::vector<GLTFMesh> &meshes,
                      const std::vector<size_t> &excludedMeshes)
    {
        std::size_t primCursor=0;
        meshes.clear();
        meshes.reserve(asset.meshes.size());
        for(size_t mesh_i=0; mesh_i<asset.meshes.size(); ++mesh_i)
        {
            const bool excluded=std::find(excludedMeshes.begin(),excludedMeshes.end(),mesh_i)!=excludedMeshes.end();
            const auto &mesh=asset.meshes[mesh_i];
            GLTFMesh m{};
            if(!mesh.name.empty()) m.name.assign(mesh.name.begin(),mesh.name.end());
            if(!excluded)
                for(std::size_t i=0; i<mesh.primitives.size(); ++i) m.primitives.push_back(primCursor++);
            meshes.emplace_back(std::move(m));
        }
    }
} // namespace gltf
