#include <fastgltf/core.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

#include "gltf/GLTFModel.h"
#include "gltf/GLTFNode.h"
#include "pure/Model.h"

namespace gltf
{
    namespace
    {
        bool StartsWithCI(const std::string &s, const char *prefix)
        {
            size_t i = 0;
            for (; prefix[i] != '\0'; ++i)
            {
                if (i >= s.size()) return false;
                if (std::tolower(static_cast<unsigned char>(s[i])) != std::tolower(static_cast<unsigned char>(prefix[i])))
                    return false;
            }
            return true;
        }

        bool ReadAccessorBounds(const fastgltf::Accessor &acc, glm::vec3 &mn, glm::vec3 &mx)
        {
            if (!acc.min || !acc.max) return false;
            if (acc.min->size() < 3 || acc.max->size() < 3) return false;
            const double a0 = acc.min->get<double>(0), a1 = acc.min->get<double>(1), a2 = acc.min->get<double>(2);
            const double b0 = acc.max->get<double>(0), b1 = acc.max->get<double>(1), b2 = acc.max->get<double>(2);
            mn = glm::vec3(static_cast<float>(a0), static_cast<float>(a1), static_cast<float>(a2));
            mx = glm::vec3(static_cast<float>(b0), static_cast<float>(b1), static_cast<float>(b2));
            return true;
        }

        void ToJoltEulerXYZ(const glm::quat &q, glm::vec3 &out)
        {
            const glm::mat4 m = glm::mat4_cast(glm::normalize(q));
            // R = Rz * Ry * Rx
            const float sy = -m[0][2];
            out.y = std::asin(std::clamp(sy, -1.0f, 1.0f));
            if (std::abs(sy) < 0.999999f)
            {
                out.x = std::atan2(m[2][1], m[2][2]);
                out.z = std::atan2(m[1][0], m[0][0]);
            }
            else
            {
                out.x = std::atan2(-m[1][2], m[1][1]);
                out.z = 0.0f;
            }
        }

        bool MeshBounds(const fastgltf::Asset &asset, size_t meshIndex, glm::vec3 &mn, glm::vec3 &mx)
        {
            if (meshIndex >= asset.meshes.size()) return false;
            const auto &mesh = asset.meshes[meshIndex];
            bool any = false;
            for (const auto &prim : mesh.primitives)
            {
                for (const auto &attr : prim.attributes)
                {
                    if (attr.name != "POSITION") continue;
                    if (attr.accessorIndex >= asset.accessors.size()) continue;
                    glm::vec3 a, b;
                    if (!ReadAccessorBounds(asset.accessors[attr.accessorIndex], a, b)) continue;
                    if (!any) { mn = a; mx = b; any = true; }
                    else { mn = glm::min(mn, a); mx = glm::max(mx, b); }
                }
                // Mesh-level weights / morph targets can expand bounds slightly; use POSITION bounds.
            }
            return any;
        }
    }

    void ExtractSimpleColliders(const fastgltf::Asset &asset,
                                std::vector<GLTFNode> &nodes,
                                std::vector<pure::SimpleCollider> &outColliders,
                                std::vector<size_t> &excludedMeshes,
                                std::vector<size_t> &collisionNodes)
    {
        outColliders.clear();
        excludedMeshes.clear();
        collisionNodes.clear();

        for (size_t ni = 0; ni < nodes.size(); ++ni)
        {
            GLTFNode &node = nodes[ni];
            if (node.name.empty()) continue;
            int shape = -1;
            if (StartsWithCI(node.name, "UBX_")) shape = 0;
            else if (StartsWithCI(node.name, "USP_")) shape = 1;
            else if (StartsWithCI(node.name, "UCP_")) shape = 2;
            if (shape < 0) continue;

            collisionNodes.push_back(ni);
            if (!node.mesh)
                continue;
            const size_t meshIndex = *node.mesh;

            glm::vec3 mn, mx;
            if (!MeshBounds(asset, meshIndex, mn, mx))
            {
                node.mesh.reset();
                continue;
            }

            const glm::vec3 localCenter = (mn + mx) * 0.5f;
            const glm::vec3 localHalf = (mx - mn) * 0.5f;
            const glm::mat4 M = node.transform.trs.toMat4();
            const glm::vec3 scale = node.transform.trs.scale;
            const glm::vec3 absScale(std::abs(scale.x), std::abs(scale.y), std::abs(scale.z));
            const glm::vec3 worldCenter = glm::vec3(M * glm::vec4(localCenter, 1.0f));
            const glm::vec3 scaledHalf = localHalf * absScale;

            pure::SimpleCollider col;
            col.center = worldCenter;
            if (shape == 0)
            {
                col.shape = pure::SimpleColliderShape::Box;
                col.half_extents = scaledHalf;
                ToJoltEulerXYZ(node.transform.trs.rotation, col.rotation);
            }
            else if (shape == 1)
            {
                col.shape = pure::SimpleColliderShape::Sphere;
                col.radius = std::max(scaledHalf.x, std::max(scaledHalf.y, scaledHalf.z));
            }
            else
            {
                col.shape = pure::SimpleColliderShape::Capsule;
                // Capsule axis = local Z in engine (Z-up). Align from the longest local AABB axis.
                int axis = 0;
                if (scaledHalf.y > scaledHalf.x) axis = 1;
                if (scaledHalf.z > scaledHalf.x && scaledHalf.z > scaledHalf.y) axis = 2;
                float radius, halfHeight;
                glm::quat axisFix(1.0f, 0.0f, 0.0f, 0.0f);
                if (axis == 2)
                {
                    radius = std::max(scaledHalf.x, scaledHalf.y);
                    halfHeight = std::max(0.0f, scaledHalf.z - radius);
                }
                else if (axis == 1)
                {
                    radius = std::max(scaledHalf.x, scaledHalf.z);
                    halfHeight = std::max(0.0f, scaledHalf.y - radius);
                    axisFix = glm::angleAxis(glm::radians(-90.0f), glm::vec3(1.0f, 0.0f, 0.0f));
                }
                else
                {
                    radius = std::max(scaledHalf.y, scaledHalf.z);
                    halfHeight = std::max(0.0f, scaledHalf.x - radius);
                    axisFix = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
                }
                col.radius = radius;
                col.half_height = halfHeight;
                ToJoltEulerXYZ(node.transform.trs.rotation * axisFix, col.rotation);
            }
            outColliders.push_back(col);
            node.mesh.reset();
        }

        // Exclude meshes that are referenced ONLY by collision nodes.
        for (size_t meshIndex = 0; meshIndex < asset.meshes.size(); ++meshIndex)
        {
            bool referencedByCollision = false;
            bool referencedByRender = false;
            for (const auto &n : nodes)
            {
                if (!n.mesh || *n.mesh != meshIndex) continue;
                bool isCol = false;
                for (size_t c : collisionNodes) if (c == static_cast<size_t>(&n - nodes.data())) { isCol = true; break; }
                if (isCol) referencedByCollision = true; else referencedByRender = true;
            }
            if (referencedByCollision && !referencedByRender)
                excludedMeshes.push_back(meshIndex);
        }
    }
}
