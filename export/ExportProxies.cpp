#include "ExportProxies.h"

#include "pure/Model.h"
#include "pure/Geometry.h"
#include "common/VertexCompression.h"
#include <meshoptimizer.h>

#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace exporters
{
    namespace
    {
        std::string ProxyBaseName(const std::string &baseName, size_t index, size_t total)
        {
            if (total == 1) return baseName;
            return baseName + "." + std::to_string(index);
        }

        bool BuildSimplifiedGeometry(const pure::Geometry &src, float ratio, bool position_only,
                                     pure::Geometry &dst)
        {
            if (!src.positions || src.positions->empty() || !src.indicesData || !src.indices)
                return false;
            const size_t vertex_count = src.positions->size();
            if (src.indices->indexType != IndexType::U32 || src.indicesData->size() != src.indices->count * sizeof(uint32_t))
                return false;
            const size_t index_count = src.indices->count;
            if (index_count < 3 || index_count % 3 != 0) return false;

            const uint32_t *src_indices = reinterpret_cast<const uint32_t *>(src.indicesData->data());
            size_t target_index_count = static_cast<size_t>(static_cast<double>(index_count) * ratio);
            target_index_count = (target_index_count / 3) * 3;
            if (target_index_count < 3) target_index_count = 3;
            if (target_index_count >= index_count) return false;

            std::vector<uint32_t> simplified(index_count);
            float result_error = 0.0f;
            const size_t out_count = meshopt_simplify(
                simplified.data(), src_indices, index_count,
                reinterpret_cast<const float *>(src.positions->data()), vertex_count,
                sizeof(glm::vec3), target_index_count, 1.0f, 0, &result_error);
            if (out_count == 0 || out_count >= index_count) return false;
            simplified.resize(out_count);

            std::vector<uint32_t> remap(vertex_count, ~0u);
            uint32_t next = 0;
            for (uint32_t &idx : simplified)
            {
                if (idx >= vertex_count) return false;
                if (remap[idx] == ~0u) remap[idx] = next++;
                idx = remap[idx];
            }

            dst = pure::Geometry{};
            dst.primitiveType = PrimitiveType::Triangles;
            dst.positions.emplace(next);
            for (size_t i = 0; i < vertex_count; ++i)
                if (remap[i] != ~0u)
                    (*dst.positions)[remap[i]] = (*src.positions)[i];

            if (position_only)
            {
                GeometryAttribute pos{};
                pos.name = "POSITION";
                pos.count = next;
                pos.format = VK_FORMAT_R32G32B32_SFLOAT;
                pos.data.resize(static_cast<size_t>(next) * 3 * sizeof(float));
                for (uint32_t i = 0; i < next; ++i)
                {
                    const glm::vec3 &p = (*dst.positions)[i];
                    std::memcpy(pos.data.data() + static_cast<size_t>(i) * 12, &p.x, 12);
                }
                dst.attributes.push_back(std::move(pos));
            }
            else
            {
                dst.attributes.reserve(src.attributes.size());
                for (const auto &attr : src.attributes)
                {
                    const uint32_t stride = GetStrideByFormat(attr.format);
                    if (stride == 0 || attr.data.size() != static_cast<size_t>(stride) * vertex_count)
                        continue;
                    GeometryAttribute out = attr;
                    out.count = next;
                    out.data.resize(static_cast<size_t>(next) * stride);
                    for (size_t i = 0; i < vertex_count; ++i)
                        if (remap[i] != ~0u)
                            std::memcpy(out.data.data() + static_cast<size_t>(remap[i]) * stride,
                                        attr.data.data() + i * stride, stride);
                    dst.attributes.push_back(std::move(out));
                }
            }

            dst.indicesData = std::vector<std::byte>(
                reinterpret_cast<const std::byte *>(simplified.data()),
                reinterpret_cast<const std::byte *>(simplified.data()) + simplified.size() * sizeof(uint32_t));
            dst.indices = pure::GeometryIndicesMeta{ simplified.size(), IndexType::U32 };
            return true;
        }
    }

    void ExportProxies(const pure::Model &model, const std::filesystem::path &targetDir,
                       const ProxyExportOptions &options)
    {
        if (!options.shadow_proxy && !options.discrete_lod) return;
        const std::string baseName = model.GetBaseName();
        pure::GeometryExportOptions go{};
        const size_t total = model.geometry.size();

        for (size_t i = 0; i < total; ++i)
        {
            const pure::Geometry &g = model.geometry[i];
            if (g.primitiveType != PrimitiveType::Triangles) continue;
            const std::string proxyBase = ProxyBaseName(baseName, i, total);

            if (options.shadow_proxy)
            {
                pure::Geometry proxy;
                if (BuildSimplifiedGeometry(g, 0.25f, true, proxy))
                {
                    const std::filesystem::path p = targetDir / (proxyBase + ".shadow.geometry");
                    if (!pure::SaveGeometry(proxy, p.string(), go))
                        std::cerr << "[Export] Failed to write shadow proxy: " << p << "\n";
                }
            }

            if (options.discrete_lod)
            {
                int levels = options.discrete_lod_levels;
                if (levels < 1) levels = 1;
                if (levels > 8) levels = 8;
                float ratio = 0.5f;
                for (int level = 1; level <= levels; ++level)
                {
                    pure::Geometry lod;
                    if (BuildSimplifiedGeometry(g, ratio, false, lod))
                    {
                        const std::filesystem::path p = targetDir / (proxyBase + ".lod" + std::to_string(level) + ".geometry");
                        if (!pure::SaveGeometry(lod, p.string(), go))
                            std::cerr << "[Export] Failed to write discrete LOD: " << p << "\n";
                    }
                    ratio *= 0.5f;
                }
            }
        }
    }
}
