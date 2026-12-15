#include "ExportCollision.h"

#include "pure/Model.h"
#include "pure/Geometry.h"
#include "mini_pack_builder.h"
#include <meshoptimizer.h>

#define ENABLE_VHACD_IMPLEMENTATION 1
#include <VHACD.h>

#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace exporters
{
    namespace
    {
        struct CollisionHeader
        {
            uint32_t magic;        // 'L','C','O','L'
            uint32_t version;      // 2 (adds optional CollisionHulls entry)
            uint32_t mode;         // 1=trimesh, 2=convex, 3=vhacd
            uint32_t hull_count;
            uint32_t vertex_count;
            uint32_t triangle_count;
        };

        struct CollisionHullInfo
        {
            uint32_t vertex_offset;
            uint32_t vertex_count;
            uint32_t index_offset;
            uint32_t index_count;
            float center[3];
        };

        struct HullBuild
        {
            std::vector<float> verts;
            std::vector<uint32_t> inds;
            CollisionHullInfo info{};
        };

        std::string CollisionBaseName(const std::string &baseName, size_t index, size_t total)
        {
            if (total == 1) return baseName;
            return baseName + "." + std::to_string(index);
        }

        bool BuildTriMesh(const pure::Geometry &g, std::vector<float> &verts, std::vector<uint32_t> &inds)
        {
            if (!g.positions || g.positions->empty() || !g.indicesData || !g.indices) return false;
            const size_t vc = g.positions->size();
            if (g.indices->indexType != IndexType::U32 || g.indicesData->size() != g.indices->count * 4) return false;
            const uint32_t *src_idx = reinterpret_cast<const uint32_t *>(g.indicesData->data());
            const size_t ic = g.indices->count;
            if (ic < 3 || ic % 3 != 0) return false;

            std::vector<uint32_t> simplified(ic);
            const size_t target = (ic / 4 / 3) * 3 > 0 ? (ic / 4 / 3) * 3 : 3;
            float err = 0;
            const size_t out = meshopt_simplify(simplified.data(), src_idx, ic,
                reinterpret_cast<const float *>(g.positions->data()), vc, sizeof(glm::vec3),
                target, 1.0f, 0, &err);
            if (out >= 3)
            {
                simplified.resize(out);
                inds = std::move(simplified);
            }
            else
            {
                inds.assign(src_idx, src_idx + ic);
            }
            verts.resize(vc * 3);
            for (size_t i = 0; i < vc; ++i)
            {
                const glm::vec3 &p = (*g.positions)[i];
                verts[i * 3 + 0] = p.x; verts[i * 3 + 1] = p.y; verts[i * 3 + 2] = p.z;
            }
            return true;
        }

        bool BuildVHACD(const pure::Geometry &g, bool single_hull, std::vector<float> &verts,
                        std::vector<uint32_t> &inds, uint32_t &hull_count,
                        std::vector<CollisionHullInfo> &hull_infos)
        {
            verts.clear(); inds.clear(); hull_count = 0; hull_infos.clear();
            if (!g.positions || g.positions->empty() || !g.indicesData || !g.indices) return false;
            const size_t vc = g.positions->size();
            if (g.indices->indexType != IndexType::U32 || g.indicesData->size() != g.indices->count * 4) return false;
            const uint32_t *src_idx = reinterpret_cast<const uint32_t *>(g.indicesData->data());
            const size_t tri_count = g.indices->count / 3;
            if (tri_count == 0) return false;

            std::vector<double> points(vc * 3);
            for (size_t i = 0; i < vc; ++i)
            {
                const glm::vec3 &p = (*g.positions)[i];
                points[i * 3 + 0] = p.x; points[i * 3 + 1] = p.y; points[i * 3 + 2] = p.z;
            }
            std::vector<uint32_t> tris(g.indices->count);
            for (size_t i = 0; i < g.indices->count; ++i)
            {
                if (src_idx[i] >= vc) return false;
                tris[i] = src_idx[i];
            }

            VHACD::IVHACD *vhacd = VHACD::CreateVHACD();
            if (!vhacd) return false;
            VHACD::IVHACD::Parameters params;
            params.m_maxConvexHulls = single_hull ? 1u : 16u;
            params.m_resolution = single_hull ? 100000u : 200000u;
            params.m_maxNumVerticesPerCH = 64u;
            // Deterministic single-threaded decomposition (no async scheduling variance).
            params.m_asyncACD = false;
            const bool ok = vhacd->Compute(points.data(), static_cast<uint32_t>(vc),
                                           tris.data(), static_cast<uint32_t>(tri_count), params);
            std::vector<HullBuild> builds;
            if (ok)
            {
                const uint32_t n = vhacd->GetNConvexHulls();
                for (uint32_t h = 0; h < n; ++h)
                {
                    VHACD::IVHACD::ConvexHull ch;
                    if (!vhacd->GetConvexHull(h, ch)) continue;
                    if (ch.m_points.empty() || ch.m_triangles.empty()) continue;
                    HullBuild hb;
                    for (const auto &pt : ch.m_points)
                    {
                        hb.verts.push_back(static_cast<float>(pt.mX));
                        hb.verts.push_back(static_cast<float>(pt.mY));
                        hb.verts.push_back(static_cast<float>(pt.mZ));
                    }
                    for (const auto &t : ch.m_triangles)
                    {
                        hb.inds.push_back(t.mI0);
                        hb.inds.push_back(t.mI1);
                        hb.inds.push_back(t.mI2);
                    }
                    hb.info.center[0] = static_cast<float>(ch.m_center.GetX());
                    hb.info.center[1] = static_cast<float>(ch.m_center.GetY());
                    hb.info.center[2] = static_cast<float>(ch.m_center.GetZ());
                    builds.push_back(std::move(hb));
                }
                // Stable order independent of internal multi-thread/store ordering.
                std::sort(builds.begin(), builds.end(), [](const HullBuild &a, const HullBuild &b)
                {
                    for (int k = 0; k < 3; ++k)
                        if (a.info.center[k] != b.info.center[k]) return a.info.center[k] < b.info.center[k];
                    if (a.verts.size() != b.verts.size()) return a.verts.size() < b.verts.size();
                    return a.verts < b.verts;
                });
                for (const auto &hb : builds)
                {
                    CollisionHullInfo info = hb.info;
                    info.vertex_offset = static_cast<uint32_t>(verts.size() / 3);
                    info.vertex_count = static_cast<uint32_t>(hb.verts.size() / 3);
                    info.index_offset = static_cast<uint32_t>(inds.size());
                    info.index_count = static_cast<uint32_t>(hb.inds.size());
                    const uint32_t base = info.vertex_offset;
                    verts.insert(verts.end(), hb.verts.begin(), hb.verts.end());
                    for (uint32_t idx : hb.inds) inds.push_back(base + idx);
                    hull_infos.push_back(info);
                }
                hull_count = static_cast<uint32_t>(hull_infos.size());
            }
            vhacd->Release();
            return ok && !verts.empty() && !inds.empty();
        }

        bool WriteCollisionFile(const std::filesystem::path &path, const CollisionHeader &hdr,
                                const std::vector<float> &verts, const std::vector<uint32_t> &inds,
                                const std::vector<CollisionHullInfo> &hull_infos)
        {
            MiniPackBuilder builder;
            std::string err;
            if (!builder.add_entry_from_buffer("CollisionHeader", &hdr, sizeof(hdr), err)) return false;
            if (!verts.empty() && !builder.add_entry_from_buffer("CollisionVertices", verts.data(),
                    static_cast<uint32_t>(verts.size() * sizeof(float)), err)) return false;
            if (!inds.empty() && !builder.add_entry_from_buffer("CollisionIndices", inds.data(),
                    static_cast<uint32_t>(inds.size() * sizeof(uint32_t)), err)) return false;
            if (!hull_infos.empty() && !builder.add_entry_from_buffer("CollisionHulls", hull_infos.data(),
                    static_cast<uint32_t>(hull_infos.size() * sizeof(CollisionHullInfo)), err)) return false;
            auto writer = create_file_writer(path.string());
            if (!writer) return false;
            MiniPackBuildResult result;
            return builder.build_pack(writer.get(), false, result, err);
        }
    }

    std::vector<std::string> ListCollisionFiles(const pure::Model &model)
    {
        std::vector<std::string> names;
        const std::string baseName = model.GetBaseName();
        const size_t total = model.geometry.size();
        for (size_t i = 0; i < total; ++i)
            if (model.geometry[i].primitiveType == PrimitiveType::Triangles)
                names.push_back(CollisionBaseName(baseName, i, total) + ".collision");
        return names;
    }

    void ExportCollision(const pure::Model &model, const std::filesystem::path &targetDir, int mode)
    {
        if (mode == CollisionNone) return;
        const std::string baseName = model.GetBaseName();
        const size_t total = model.geometry.size();
        for (size_t i = 0; i < total; ++i)
        {
            const pure::Geometry &g = model.geometry[i];
            if (g.primitiveType != PrimitiveType::Triangles) continue;
            std::vector<float> verts;
            std::vector<uint32_t> inds;
            std::vector<CollisionHullInfo> hull_infos;
            uint32_t hull_count = 0;
            bool ok = false;
            if (mode == CollisionTriMesh)
            {
                ok = BuildTriMesh(g, verts, inds);
                hull_count = 1;
                CollisionHullInfo info{};
                info.vertex_offset = 0;
                info.vertex_count = static_cast<uint32_t>(verts.size() / 3);
                info.index_offset = 0;
                info.index_count = static_cast<uint32_t>(inds.size());
                hull_infos.push_back(info);
            }
            else if (mode == CollisionConvex || mode == CollisionVHACD)
            {
                ok = BuildVHACD(g, mode == CollisionConvex, verts, inds, hull_count, hull_infos);
            }
            if (!ok)
            {
                std::cerr << "[Collision] Failed to generate collision for geometry " << i << "\n";
                continue;
            }
            CollisionHeader hdr{ 0x4C4F434Cu, 2u, static_cast<uint32_t>(mode), hull_count,
                                 static_cast<uint32_t>(verts.size() / 3), static_cast<uint32_t>(inds.size() / 3) };
            const std::filesystem::path p = targetDir / (CollisionBaseName(baseName, i, total) + ".collision");
            if (!WriteCollisionFile(p, hdr, verts, inds, hull_infos))
                std::cerr << "[Collision] Failed to write collision: " << p << "\n";
        }
    }
}
