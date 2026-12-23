#include "CollisionPluginApi.h"
#include <hgl/plugin/PlugInInterface.h>
#include <hgl/platform/Platform.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <vector>

#define ENABLE_VHACD_IMPLEMENTATION 1
#include <VHACD.h>

namespace
{
    struct HullBuild
    {
        std::vector<float> verts;
        std::vector<uint32_t> inds;
        float center[3] = { 0.0f, 0.0f, 0.0f };
    };

    int DecomposeConvex(const float *positions, uint32_t vertex_count,
                        const uint32_t *indices, uint32_t triangle_count,
                        const GLTFConvertConvexDecomposeParams *params,
                        GLTFConvertConvexDecomposeResult *out_result)
    {
        if (!out_result) return -1;
        out_result->hulls = nullptr;
        out_result->hull_count = 0;
        if (!positions || vertex_count == 0 || !indices || triangle_count == 0 || !params)
            return -1;
        if (params->reserved != 0) return -1;
        if (params->max_hulls == 0 || params->max_vertices_per_hull == 0)
            return -1;

        const uint32_t index_count = triangle_count * 3u;
        for (uint32_t i = 0; i < index_count; ++i)
        {
            if (indices[i] >= vertex_count) return -1;
        }

        std::vector<double> points(static_cast<size_t>(vertex_count) * 3);
        for (size_t i = 0; i < static_cast<size_t>(vertex_count) * 3; ++i)
            points[i] = static_cast<double>(positions[i]);

        VHACD::IVHACD *vhacd = VHACD::CreateVHACD();
        if (!vhacd) return -1;

        VHACD::IVHACD::Parameters vp;
        vp.m_maxConvexHulls = params->max_hulls;
        vp.m_resolution = params->resolution;
        vp.m_maxNumVerticesPerCH = params->max_vertices_per_hull;
        // Deterministic single-threaded decomposition (no async scheduling variance).
        vp.m_asyncACD = false;

        const bool ok = vhacd->Compute(points.data(), vertex_count, indices, triangle_count, vp);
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
                hb.verts.reserve(ch.m_points.size() * 3);
                for (const auto &pt : ch.m_points)
                {
                    hb.verts.push_back(static_cast<float>(pt.mX));
                    hb.verts.push_back(static_cast<float>(pt.mY));
                    hb.verts.push_back(static_cast<float>(pt.mZ));
                }
                hb.inds.reserve(ch.m_triangles.size() * 3);
                for (const auto &t : ch.m_triangles)
                {
                    hb.inds.push_back(t.mI0);
                    hb.inds.push_back(t.mI1);
                    hb.inds.push_back(t.mI2);
                }
                hb.center[0] = static_cast<float>(ch.m_center.GetX());
                hb.center[1] = static_cast<float>(ch.m_center.GetY());
                hb.center[2] = static_cast<float>(ch.m_center.GetZ());
                builds.push_back(std::move(hb));
            }
            // Stable order independent of internal multi-thread/store ordering.
            std::sort(builds.begin(), builds.end(), [](const HullBuild &a, const HullBuild &b)
            {
                for (int k = 0; k < 3; ++k)
                    if (a.center[k] != b.center[k]) return a.center[k] < b.center[k];
                if (a.verts.size() != b.verts.size()) return a.verts.size() < b.verts.size();
                return a.verts < b.verts;
            });
        }
        vhacd->Release();

        if (!ok || builds.empty())
            return -1;

        GLTFConvertConvexHull *hulls = static_cast<GLTFConvertConvexHull *>(
            std::malloc(sizeof(GLTFConvertConvexHull) * builds.size()));
        if (!hulls) return -1;
        std::memset(hulls, 0, sizeof(GLTFConvertConvexHull) * builds.size());

        for (size_t i = 0; i < builds.size(); ++i)
        {
            const HullBuild &hb = builds[i];
            GLTFConvertConvexHull &dst = hulls[i];
            dst.vertex_count = static_cast<uint32_t>(hb.verts.size() / 3);
            dst.index_count = static_cast<uint32_t>(hb.inds.size());
            dst.vertices = static_cast<float *>(std::malloc(sizeof(float) * hb.verts.size()));
            dst.indices = static_cast<uint32_t *>(std::malloc(sizeof(uint32_t) * hb.inds.size()));
            if (!dst.vertices || !dst.indices)
            {
                for (size_t j = 0; j <= i; ++j)
                {
                    std::free(hulls[j].vertices);
                    std::free(hulls[j].indices);
                }
                std::free(hulls);
                return -1;
            }
            std::memcpy(dst.vertices, hb.verts.data(), sizeof(float) * hb.verts.size());
            std::memcpy(dst.indices, hb.inds.data(), sizeof(uint32_t) * hb.inds.size());
            dst.center[0] = hb.center[0];
            dst.center[1] = hb.center[1];
            dst.center[2] = hb.center[2];
        }

        out_result->hulls = hulls;
        out_result->hull_count = static_cast<uint32_t>(builds.size());
        return 0;
    }

    void FreeResult(GLTFConvertConvexDecomposeResult *result)
    {
        if (!result) return;
        if (result->hulls)
        {
            for (uint32_t i = 0; i < result->hull_count; ++i)
            {
                std::free(result->hulls[i].vertices);
                std::free(result->hulls[i].indices);
            }
            std::free(result->hulls);
        }
        result->hulls = nullptr;
        result->hull_count = 0;
    }

    const GLTFConvertCollisionProvider g_provider = {
        GLTFCONV_COLLISION_ABI_VERSION,
        "VHACD",
        "vhacd",
        DecomposeConvex,
        FreeResult
    };

    hgl::uint32 PluginVersion() { return GLTFCONV_COLLISION_ABI_VERSION; }

    u16char *GetIntro()
    {
        static u16char intro[] = U16_TEXT("VHACD collision decomposition");
        return intro;
    }

    bool GetInterface(hgl::uint32 version, void *data)
    {
        if (version != GLTFCONV_COLLISION_ABI_VERSION || !data)
            return false;
        *static_cast<const GLTFConvertCollisionProvider **>(data) = &g_provider;
        return true;
    }

    hgl::PlugInInterface pluginInterface = { nullptr, PluginVersion, GetIntro, GetInterface, nullptr };
}

HGL_PLUGIN_FUNC hgl::PlugInInterface *InitPlugIn()
{
    return &pluginInterface;
}
