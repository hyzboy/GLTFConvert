#include <vector>
#include <cstring>
#include <string>

#include "gltf/GLTFPrimitive.h"
#include "pure/Geometry.h"
#include "pure/GeometryIndicesMeta.h"
#include "gltf/convert/UniqueGeometryMapping.h"
#include "common/VertexCompression.h"
#include "gltf/ConvertSettings.h"
#include "lod/ClusterLodBuild.h"
#include <meshoptimizer.h>

namespace gltf
{
    static void OptimizeStaticMesh(pure::Geometry &pg)
    {
        if (!pg.positions || pg.positions->empty() || !pg.indicesData || !pg.indices)
            return;
        if (pg.primitiveType != PrimitiveType::Triangles || pg.indices->indexType != IndexType::U32)
            return;
        const size_t index_count = pg.indices->count;
        if (index_count == 0 || pg.indicesData->size() != index_count * sizeof(uint32_t))
            return;
        const size_t vertex_count = pg.positions->size();
        if (vertex_count == 0) return;

        uint32_t *indices = reinterpret_cast<uint32_t *>(pg.indicesData->data());
        float *positions = reinterpret_cast<float *>(pg.positions->data());
        meshopt_optimizeVertexCache(indices, indices, index_count, vertex_count);
        meshopt_optimizeOverdraw(indices, indices, index_count, positions, vertex_count, sizeof(glm::vec3), 1.05f);
        meshopt_optimizeVertexCache(indices, indices, index_count, vertex_count);

        std::vector<uint32_t> remap(vertex_count);
        const size_t used_vertices = meshopt_optimizeVertexFetchRemap(remap.data(), indices, index_count, vertex_count);
        // meshopt uses ~0u as the sentinel for unreferenced vertices; give them slots after the used ones.
        size_t next_slot = used_vertices;
        for (size_t i = 0; i < vertex_count; ++i)
            if (remap[i] == ~0u)
                remap[i] = static_cast<uint32_t>(next_slot++);
        for (size_t i = 0; i < index_count; ++i)
            indices[i] = remap[indices[i]];

        std::vector<glm::vec3> new_positions(vertex_count);
        for (size_t i = 0; i < vertex_count; ++i)
            new_positions[remap[i]] = (*pg.positions)[i];
        *pg.positions = std::move(new_positions);

        for (auto &attr : pg.attributes)
        {
            const uint32_t stride = GetStrideByFormat(attr.format);
            if (stride == 0 || attr.data.size() != stride * vertex_count)
                continue;
            std::vector<std::byte> reordered(attr.data.size());
            for (size_t i = 0; i < vertex_count; ++i)
                std::memcpy(reordered.data() + static_cast<size_t>(remap[i]) * stride,
                            attr.data.data() + i * stride, stride);
            attr.data = std::move(reordered);
        }

        // 顶点重排必须同样作用于蒙皮流与 Morph 目标，否则属性与位置索引错位。
        if (pg.skin)
        {
            pure::SkinStream &skin = *pg.skin;
            if (skin.vertex_count == vertex_count && skin.joints_per_vertex == 4
                && skin.joints.size() == vertex_count * 4
                && skin.weights.size() == vertex_count * 4)
            {
                std::vector<uint16_t> new_joints(skin.joints.size());
                std::vector<float> new_weights(skin.weights.size());
                for (size_t i = 0; i < vertex_count; ++i)
                {
                    const size_t dst = static_cast<size_t>(remap[i]) * 4;
                    const size_t src = i * 4;
                    for (size_t k = 0; k < 4; ++k)
                    {
                        new_joints[dst + k] = skin.joints[src + k];
                        new_weights[dst + k] = skin.weights[src + k];
                    }
                }
                skin.joints = std::move(new_joints);
                skin.weights = std::move(new_weights);
            }
        }
        for (auto &mt : pg.morph_targets)
        {
            auto remap_dense = [&](std::vector<float> &v, size_t stride)
            {
                if (v.size() != vertex_count * stride)
                    return;
                std::vector<float> reordered(v.size());
                for (size_t i = 0; i < vertex_count; ++i)
                    for (size_t k = 0; k < stride; ++k)
                        reordered[static_cast<size_t>(remap[i]) * stride + k] = v[i * stride + k];
                v = std::move(reordered);
            };
            remap_dense(mt.positions, 3);
            remap_dense(mt.normals, 3);
            remap_dense(mt.tangents, 3);
        }
    }

    bool CreateUniqueGeometryEntries(std::vector<pure::Geometry> &dstGeometry, const std::vector<GLTFPrimitive> &prims, const UniqueGeometryMapping &map, const ConvertSettings &settings, std::vector<std::string> &build_reports, std::string &error)
    {
        dstGeometry.reserve(map.uniqueRepGeomPrimIdx.size());
        for (int32_t u = 0; u < static_cast<int32_t>(map.uniqueRepGeomPrimIdx.size()); ++u)
        {
            int32_t i = map.uniqueRepGeomPrimIdx[static_cast<size_t>(u)];
            const auto &g = prims[static_cast<size_t>(i)].geometry;
            const bool build_meshlets = settings.build_meshlets
                && (g.primitiveType == PrimitiveType::Triangles
                 || g.primitiveType == PrimitiveType::TriangleStrip
                 || g.primitiveType == PrimitiveType::Fan);
            const auto fail = [&](const char *message)
            {
                error = message;
                return false;
            };

            pure::Geometry pg;
            pg.primitiveType = g.primitiveType;

            GeometryAttribute joint_attr{}, weight_attr{};
            bool has_joint_attr = false, has_weight_attr = false;
            if (!g.attributes.empty())
            {
                pg.attributes.reserve(g.attributes.size());

                for(const auto &ga : g.attributes)
                {
                    if(ga.name == "POSITION")
                    {
                        if (build_meshlets)
                        {
                            const size_t stride = ga.format == VK_FORMAT_R32G32B32_SFLOAT ? sizeof(float) * 3
                                                : ga.format == VK_FORMAT_R32G32B32A32_SFLOAT ? sizeof(float) * 4 : 0;
                            if (!stride || ga.data.size() % stride != 0 || ga.data.size() / stride != ga.count)
                                return fail("invalid or unsupported POSITION data for meshlets");
                        }
                        if(!ga.data.empty())
                        {
                            if(ga.format == VK_FORMAT_R32G32B32_SFLOAT)
                            {
                                const size_t count = ga.data.size() / (sizeof(float) * 3);
                                pg.positions = std::vector<glm::vec3>(count);
                                const float *sp = reinterpret_cast<const float*>(ga.data.data());
                                glm::vec3 *tp = pg.positions->data();
                                for(size_t v = 0; v < count; ++v)
                                {
                                    tp[v].x = sp[v * 3 + 0];
                                    tp[v].y = sp[v * 3 + 1];
                                    tp[v].z = sp[v * 3 + 2];
                                }
                            }
                            else if(ga.format == VK_FORMAT_R32G32B32A32_SFLOAT)
                            {
                                const size_t count = ga.data.size() / (sizeof(float) * 4);
                                pg.positions = std::vector<glm::vec3>(count);
                                const float *sp = reinterpret_cast<const float*>(ga.data.data());
                                glm::vec3 *tp = pg.positions->data();
                                for(size_t v = 0; v < count; ++v)
                                {
                                    tp[v].x = sp[v * 4 + 0];
                                    tp[v].y = sp[v * 4 + 1];
                                    tp[v].z = sp[v * 4 + 2];
                                }
                            }
                            else
                            {
                                pg.positions = std::nullopt;
                            }
                        }
                        pg.attributes.push_back(ga);
                    }
                    else if(ga.name == "NORMAL")
                    {
                        const auto norm_fmt = settings.normal_format;
                        if(norm_fmt == pure::NormalExportFormat::V2UN8 && ga.format == VK_FORMAT_R32G32B32_SFLOAT)
                        {
                            GeometryAttribute compressed_normal{};
                            compressed_normal.name = "NORMAL";
                            compressed_normal.count = ga.count;
                            compressed_normal.format = VK_FORMAT_R8G8_UNORM;
                            compressed_normal.data.resize(ga.count * 2);
                            const float *src = reinterpret_cast<const float*>(ga.data.data());
                            uint8_t *dst = reinterpret_cast<uint8_t*>(compressed_normal.data.data());
                            for(size_t v = 0; v < ga.count; ++v)
                            {
                                float p, q;
                                pure::EncodeOctahedralNormal(src[v*3+0], src[v*3+1], src[v*3+2], p, q);
                                dst[v*2+0] = pure::QuantizeU8(p);
                                dst[v*2+1] = pure::QuantizeU8(q);
                            }
                            pg.attributes.push_back(std::move(compressed_normal));
                        }
                        else if(norm_fmt == pure::NormalExportFormat::V2HF && ga.format == VK_FORMAT_R32G32B32_SFLOAT)
                        {
                            GeometryAttribute compressed_normal{};
                            compressed_normal.name = "NORMAL";
                            compressed_normal.count = ga.count;
                            compressed_normal.format = VK_FORMAT_R16G16_SFLOAT;
                            compressed_normal.data.resize(ga.count * 4);
                            const float *src = reinterpret_cast<const float*>(ga.data.data());
                            uint16_t *dst = reinterpret_cast<uint16_t*>(compressed_normal.data.data());
                            for(size_t v = 0; v < ga.count; ++v)
                            {
                                float p, q;
                                pure::EncodeOctahedralNormal(src[v*3+0], src[v*3+1], src[v*3+2], p, q);
                                dst[v*2+0] = pure::FloatToHalf(p);
                                dst[v*2+1] = pure::FloatToHalf(q);
                            }
                            pg.attributes.push_back(std::move(compressed_normal));
                        }
                        else
                        {
                            pg.attributes.push_back(ga);
                        }
                    }
                    else if(ga.name.rfind("TEXCOORD", 0) == 0)
                    {
                        if(ga.format == VK_FORMAT_R32G32_SFLOAT)
                        {
                            GeometryAttribute compressed_uv{};
                            compressed_uv.name = ga.name;
                            compressed_uv.count = ga.count;
                            compressed_uv.format = VK_FORMAT_R16G16_SFLOAT;
                            compressed_uv.data.resize(ga.count * 4);
                            const float *src = reinterpret_cast<const float*>(ga.data.data());
                            uint16_t *dst = reinterpret_cast<uint16_t*>(compressed_uv.data.data());
                            for(size_t v = 0; v < ga.count; ++v)
                            {
                                dst[v*2+0] = pure::FloatToHalf(src[v*2+0]);
                                dst[v*2+1] = pure::FloatToHalf(src[v*2+1]);
                            }
                            pg.attributes.push_back(std::move(compressed_uv));
                        }
                        else
                        {
                            pg.attributes.push_back(ga);
                        }
                    }
                    else if(ga.name == "TANGENT")
                    {
                        if(settings.export_tangent)
                        {
                            pg.attributes.push_back(ga);
                        }
                        // Default: omitted
                    }
                    else if((ga.name == "JOINTS_0" || ga.name == "WEIGHTS_0") && settings.with_skin)
                    {
                        if(ga.name == "JOINTS_0") { joint_attr = ga; has_joint_attr = true; }
                        else { weight_attr = ga; has_weight_attr = true; }
                    }
                    else
                    {
                        pg.attributes.push_back(ga);
                    }
                }
            }

            if(settings.with_skin && has_joint_attr && has_weight_attr && pg.positions)
            {
                const size_t vc = pg.positions->size();
                if(joint_attr.count == vc && weight_attr.count == vc)
                {
                    pure::SkinStream skin;
                    skin.vertex_count = static_cast<uint32_t>(vc);
                    skin.joints_per_vertex = 4;
                    skin.joints.resize(vc * 4, 0);
                    skin.weights.resize(vc * 4, 0.0f);
                    bool ok = true;
                    // joints: U8x4 or U16x4
                    if(joint_attr.format == VK_FORMAT_R8G8B8A8_UINT && joint_attr.data.size() >= vc * 4)
                    {
                        for(size_t v=0; v<vc; ++v)
                            for(int k=0;k<4;++k)
                                skin.joints[v*4+k] = static_cast<uint16_t>(joint_attr.data[v*4+k]);
                    }
                    else if(joint_attr.format == VK_FORMAT_R16G16B16A16_UINT && joint_attr.data.size() >= vc * 8)
                    {
                        const uint16_t *p = reinterpret_cast<const uint16_t*>(joint_attr.data.data());
                        for(size_t v=0; v<vc; ++v)
                            for(int k=0;k<4;++k)
                                skin.joints[v*4+k] = p[v*4+k];
                    }
                    else ok = false;

                    auto read_w = [&](size_t idx)->float
                    {
                        if(weight_attr.format == VK_FORMAT_R8G8B8A8_UNORM)
                            return static_cast<float>(weight_attr.data[idx]) / 255.0f;
                        if(weight_attr.format == VK_FORMAT_R16G16B16A16_UNORM)
                        {
                            uint16_t u; std::memcpy(&u, weight_attr.data.data() + idx * 2, 2);
                            return static_cast<float>(u) / 65535.0f;
                        }
                        if(weight_attr.format == VK_FORMAT_R32G32B32A32_SFLOAT)
                        {
                            float f; std::memcpy(&f, weight_attr.data.data() + idx * 4, 4);
                            return f;
                        }
                        return 0.0f;
                    };
                    if(ok)
                    {
                        const size_t wbytes = weight_attr.format == VK_FORMAT_R8G8B8A8_UNORM ? 1
                                            : weight_attr.format == VK_FORMAT_R16G16B16A16_UNORM ? 2
                                            : weight_attr.format == VK_FORMAT_R32G32B32A32_SFLOAT ? 4 : 0;
                        if(wbytes == 0 || weight_attr.data.size() < vc * 4 * wbytes) ok = false;
                        else
                        {
                            for(size_t v=0; v<vc; ++v)
                            {
                                float sum = 0.0f;
                                for(int k=0;k<4;++k)
                                {
                                    const float w = read_w(v*4+k);
                                    skin.weights[v*4+k] = w;
                                    sum += w;
                                }
                                if(sum > 1e-8f)
                                    for(int k=0;k<4;++k)
                                        skin.weights[v*4+k] /= sum;
                            }
                        }
                    }
                    if(ok) pg.skin = std::move(skin);
                }
            }

            if(settings.with_morph && !g.morphTargets.empty())
            {
                pg.morph_targets.reserve(g.morphTargets.size());
                for(size_t ti=0; ti<g.morphTargets.size(); ++ti)
                {
                    const auto &mt = g.morphTargets[ti];
                    pure::MorphTargetDeltas out;
                    out.has_position = mt.has_position;
                    out.has_normal = mt.has_normal;
                    out.has_tangent = mt.has_tangent;
                    out.weight = ti < g.morphWeights.size() ? g.morphWeights[ti] : 0.0f;
                    out.positions = mt.positions;
                    out.normals = mt.normals;
                    out.tangents = mt.tangents;
                    pg.morph_targets.push_back(std::move(out));
                }
                pg.morph_weights = g.morphWeights;
            }

            if (g.indices)
                pg.indicesData = *g.indices;
            if (g.indexCount && g.indexType != IndexType::ERR)
            {
                pg.indices = pure::GeometryIndicesMeta{ *g.indexCount, g.indexType };
            }

            if (build_meshlets)
            {
                if (!pg.positions || pg.positions->empty() || pg.positions->size() > UINT32_MAX)
                    return fail("missing or too many positions for meshlets");
                const size_t vertex_count = pg.positions->size();
                for (const auto &position : *pg.positions)
                {
                    for (int component = 0; component < 3; ++component)
                    {
                        uint32_t bits;
                        std::memcpy(&bits, &position[component], sizeof(bits));
                        if ((bits & 0x7f800000u) == 0x7f800000u)
                            return fail("non-finite POSITION for meshlets");
                    }
                }
                size_t source_count = vertex_count;
                size_t width = 0;
                if (g.indices || g.indexCount || g.indicesAccessorIndex)
                {
                    if (!g.indices || !g.indexCount)
                        return fail("incomplete index data");
                    width = g.indexType == IndexType::U8 ? 1
                          : g.indexType == IndexType::U16 ? 2
                          : g.indexType == IndexType::U32 ? 4 : 0;
                    if (!width || g.indices->size() % width != 0
                     || g.indices->size() / width != *g.indexCount)
                        return fail("invalid index data");
                    source_count = *g.indexCount;
                }
                const auto read_index = [&](const size_t j) -> uint32_t
                {
                    if (!width)
                        return static_cast<uint32_t>(j);
                    if (width == 1)
                    {
                        uint8_t value;
                        std::memcpy(&value, g.indices->data() + j, 1);
                        return value;
                    }
                    if (width == 2)
                    {
                        uint16_t value;
                        std::memcpy(&value, g.indices->data() + j * 2, 2);
                        return value;
                    }
                    uint32_t value;
                    std::memcpy(&value, g.indices->data() + j * 4, 4);
                    return value;
                };
                for (size_t j = 0; j < source_count; ++j)
                    if (read_index(j) >= vertex_count)
                        return fail("index exceeds POSITION count");
                if (source_count < 3)
                    return fail("triangle geometry has fewer than three indices");
                size_t index_count;
                if (g.primitiveType == PrimitiveType::Triangles)
                {
                    if (source_count % 3 != 0)
                        return fail("triangle index count is not divisible by three");
                    index_count = source_count;
                }
                else
                {
                    if (source_count - 2 > SIZE_MAX / 3)
                        return fail("triangle index count overflows");
                    index_count = (source_count - 2) * 3;
                }
                if (index_count > UINT32_MAX / sizeof(uint32_t)
                    || index_count > SIZE_MAX / sizeof(uint32_t))
                    return fail("too many triangle indices for meshlets");
                pg.primitiveType = PrimitiveType::Triangles;
                pg.indices = pure::GeometryIndicesMeta{index_count, IndexType::U32};
                pg.indicesData.emplace();
                pg.indicesData->resize(index_count * sizeof(uint32_t));
                const auto write_index = [&](const size_t j, const uint32_t value)
                {
                    std::memcpy(pg.indicesData->data() + j * sizeof(value), &value, sizeof(value));
                };
                if (g.primitiveType == PrimitiveType::Triangles)
                {
                    for (size_t j = 0; j < index_count; ++j)
                        write_index(j, read_index(j));
                }
                else
                {
                    for (size_t j = 2; j < source_count; ++j)
                    {
                        const size_t offset = (j - 2) * 3;
                        write_index(offset, read_index(g.primitiveType == PrimitiveType::Fan
                            ? 0 : j - (j % 2 ? 1 : 2)));
                        write_index(offset + 1, read_index(g.primitiveType == PrimitiveType::Fan
                            ? j - 1 : j - (j % 2 ? 2 : 1)));
                        write_index(offset + 2, read_index(j));
                    }
                }

                {
                    const uint32_t *indices = reinterpret_cast<const uint32_t*>(pg.indicesData->data());
                    const float *positions = reinterpret_cast<const float*>(pg.positions->data());
                    const uint32_t vertex_count_u32 = static_cast<uint32_t>(vertex_count);
                    const uint32_t triangle_count_u32 = static_cast<uint32_t>(index_count / 3);

                    const pure::ClusterLodParams &lod_params = settings.cluster_lod;

                    if (lod_params.enabled && lod_params.max_depth != pure::kLodDepthLeafOnly)
                    {
                        // 分层 Meshlet DAG：叶子层与所有粗层都由 clodBuild 生成
                        // （max_depth == 0 表示「仅叶」，走下面的单层 meshlet + SynthesizeLeafOnlyDag 路径）
                        // 传入 pg.attributes（已按导出格式量化）而非源属性，使误差度量与实际渲染数据一致
                        pure::MeshletData md;
                        lod::ClusterLodStats stats;
                        std::string lod_error;

                        if (index_count % 3 != 0)
                            return fail("expanded index count is not a multiple of 3");

                        if (!lod::BuildClusterDag(positions, vertex_count_u32, sizeof(glm::vec3), indices, triangle_count_u32,
                                &pg.attributes, lod_params, md, stats, lod_error,
                                pg.skin ? &*pg.skin : nullptr))
                            return fail(lod_error.c_str());

                        build_reports.push_back(lod::FormatBuildReport(static_cast<uint32_t>(u), stats));
                        if (stats.degenerate_triangles)
                        {
                            // 退化三角形（任两角点同位置）不参与加锁与 §6.24 对拍，但它们仍被导出。
                            // 只会浪费索引、渲染不出面，属于资产问题，提示一次即可。
                            // 前缀刻意写成 [ClusterLOD.warn]，不与报告行（含 "[ClusterLOD]"）混淆。
                            build_reports.push_back("[ClusterLOD.warn] mesh#" + std::to_string(u) +
                                " degenerate_triangles=" + std::to_string(stats.degenerate_triangles) +
                                "（任两角点同位置：已排除在边界加锁与链对拍之外，建议在 DCC 侧清理）");
                        }
                        if (!stats.oracle.empty())
                            build_reports.push_back(stats.oracle);   // cut oracle 自检行（独立口径）
                        pg.meshlets = std::move(md);
                    }
                    else
                    {
                    const size_t max_vertices = lod_params.dgf_mode
                        ? std::min<size_t>(64, lod_params.dgf_cluster_max_vertices) : 64;
                    const size_t max_triangles = lod_params.dgf_mode
                        ? std::min<size_t>(124, lod_params.dgf_cluster_max_triangles) : 124;
                    constexpr float cone_weight = 0.5f;

                    const size_t max_meshlets = meshopt_buildMeshletsBound(index_count, max_vertices, max_triangles);

                    std::vector<meshopt_Meshlet> opt_meshlets(max_meshlets);
                    std::vector<unsigned int> meshlet_vertices(index_count);
                    std::vector<unsigned char> meshlet_triangles(index_count);

                    const size_t meshlet_count = meshopt_buildMeshlets(
                        opt_meshlets.data(),
                        meshlet_vertices.data(),
                        meshlet_triangles.data(),
                        indices,
                        index_count,
                        positions,
                        vertex_count,
                        sizeof(glm::vec3),
                        max_vertices,
                        max_triangles,
                        cone_weight);

                    if (meshlet_count > 0)
                    {
                        pure::MeshletData md;
                        md.descriptors.reserve(meshlet_count);
                        md.bounds.reserve(meshlet_count);

                        const auto &last_meshlet = opt_meshlets[meshlet_count - 1];
                        const size_t total_meshlet_vertices = last_meshlet.vertex_offset + last_meshlet.vertex_count;
                        md.vertices.assign(meshlet_vertices.begin(), meshlet_vertices.begin() + total_meshlet_vertices);
                        md.triangles.reserve(index_count);

                        for (size_t mi = 0; mi < meshlet_count; ++mi)
                        {
                            const auto &om = opt_meshlets[mi];
                            pure::MeshletDescriptor desc{};
                            desc.vertex_offset = om.vertex_offset;
                            desc.triangle_offset = static_cast<uint32_t>(md.triangles.size() / 3);
                            desc.vertex_count = static_cast<uint8_t>(om.vertex_count);
                            desc.triangle_count = static_cast<uint8_t>(om.triangle_count);
                            desc.reserved16 = 0;
                            desc.reserved32 = 0;
                            md.descriptors.push_back(desc);
                            md.triangles.insert(md.triangles.end(),
                                meshlet_triangles.begin() + om.triangle_offset,
                                meshlet_triangles.begin() + om.triangle_offset + om.triangle_count * 3);

                            meshopt_Bounds b = meshopt_computeMeshletBounds(
                                &meshlet_vertices[om.vertex_offset],
                                &meshlet_triangles[om.triangle_offset],
                                om.triangle_count,
                                positions,
                                vertex_count,
                                sizeof(glm::vec3));

                            pure::MeshletBounds mb{};
                            mb.center[0] = b.center[0];
                            mb.center[1] = b.center[1];
                            mb.center[2] = b.center[2];
                            mb.radius = b.radius;
                            mb.cone_apex[0] = b.cone_apex[0];
                            mb.cone_apex[1] = b.cone_apex[1];
                            mb.cone_apex[2] = b.cone_apex[2];
                            mb.cone_axis[0] = b.cone_axis[0];
                            mb.cone_axis[1] = b.cone_axis[1];
                            mb.cone_axis[2] = b.cone_axis[2];
                            mb.cone_cutoff = b.cone_cutoff;
                            mb.cone_axis_s8[0] = b.cone_axis_s8[0];
                            mb.cone_axis_s8[1] = b.cone_axis_s8[1];
                            mb.cone_axis_s8[2] = b.cone_axis_s8[2];
                            mb.cone_cutoff_s8 = b.cone_cutoff_s8;
                            md.bounds.push_back(mb);
                        }

                        std::string lod_error;
                        if (!lod::SynthesizeLeafOnlyDag(md, lod_error))
                            return fail(lod_error.c_str());

                        pg.meshlets = std::move(md);
                    }
                    else
                        return fail("meshlet generation produced no meshlets");
                    }
                }
            }
            else
            {
                OptimizeStaticMesh(pg);
            }

                dstGeometry.push_back(std::move(pg));
        }
        return true;
    }
} // namespace gltf
