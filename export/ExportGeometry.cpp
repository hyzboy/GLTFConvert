#include "pure/Geometry.h"
#include "math/BoundingVolumes.h"
#include "mini_pack_builder.h"
#include "lod/ClusterLodValidate.h"
#include "dgf/DgfClusterCodec.h"
#include <cstring>
#include <fstream>
#include <iostream>
#include <vector>
#include <cstdint>
#include <sstream>
#include <limits>

namespace pure
{
#pragma pack(push,1)
    struct GeometryHeader
    {
        uint16_t version;        // 3 = 当前格式（cluster 段可选，由 flags 声明）
        uint8_t  primitiveType;  // PrimitiveType as uint8_t
        uint32_t vertexCount;    // Number of vertices (prefer positions.size if available)
        uint8_t  indexStride;    // 0 if no indices, otherwise 1,2,4
        uint32_t indexCount;     // Number of indices (0 if no indices)
        uint8_t  attributeCount; // Number of attributes
        uint8_t  texCoordCount;  // Number of TEXCOORD sets (attributes with names starting with "TEXCOORD")
        // R7：bit0 = 本文件带 cluster_* 八段（1）或不带（0）。
        // 声明与段必须双向一致：声明 1 缺段、声明 0 却出现 cluster 段都拒绝加载。
        uint8_t  flags;
    };
#pragma pack(pop)

    namespace
    {
        bool get_index_stride(const Geometry &geometry,uint8_t &index_stride,std::string &err)
        {
            index_stride=0;
            if(geometry.indices.has_value())
            {
                // 引擎统一 uint32 索引（U8/U16 已废弃）
                index_stride=4;
            }
            return true;
        }

        // 当前格式版本 v5：Standard / DGF 双模式 Cluster 布局（叶前置、局部偏移、行宽 16/32/48）。
        constexpr uint16_t kGeometryFormatVersion = 5;
        constexpr uint8_t kGeometryFlagHasCluster = 0x01;

        GeometryHeader make_header(const Geometry &geometry,uint8_t index_stride,bool cluster_dag)
        {
            GeometryHeader h{};
            h.version=kGeometryFormatVersion;
            h.flags=cluster_dag?kGeometryFlagHasCluster:0;
            h.primitiveType=static_cast<uint8_t>(geometry.primitiveType);
            // Prefer positions count if available; fallback to first attribute count; otherwise 0
            if(geometry.positions.has_value() && !geometry.positions->empty())
            {
                h.vertexCount=static_cast<uint32_t>(geometry.positions->size());
            }
            else if(!geometry.attributes.empty())
            {
                h.vertexCount=static_cast<uint32_t>(geometry.attributes[0].count);
            }
            else
            {
                h.vertexCount=0;
            }
            h.indexStride=index_stride;
            h.indexCount=static_cast<uint32_t>(geometry.indices.has_value()?geometry.indices->count:0);
            h.attributeCount=static_cast<uint8_t>(geometry.attributes.size());
        // Count TEXCOORD sets (names starting with "TEXCOORD")
        uint8_t texCount = 0;
        for (const auto &attr : geometry.attributes)
        {
            if (attr.name.size() >= 8 && attr.name.rfind("TEXCOORD", 0) == 0)
                ++texCount;
        }
        h.texCoordCount = texCount;
            return h;
        }

        bool build_attribute_meta(const Geometry &geometry,const GeometryHeader &header,std::vector<std::uint8_t> &out,std::string &err)
        {
            out.clear();
            const size_t attributeCount=geometry.attributes.size();
            if(attributeCount==0)
            {
                return true; // empty ok
            }
            if(attributeCount>255)
            {
                err="Too many attributes (max 255)";
                return false;
            }

            std::vector<uint8_t> attribute_format(attributeCount);
            std::vector<uint8_t> attribute_name_length(attributeCount);

            for(size_t i=0;i<attributeCount;++i)
            {
                attribute_format[i]=static_cast<uint8_t>(geometry.attributes[i].format);
                attribute_name_length[i]=static_cast<uint8_t>(geometry.attributes[i].name.size());

                if(geometry.attributes[i].count!=header.vertexCount)
                {
                    err=std::string("Attribute count mismatch in attribute ")+geometry.attributes[i].name;
                    return false;
                }
            }

            out.insert(out.end(),attribute_format.begin(),attribute_format.end());
            out.insert(out.end(),attribute_name_length.begin(),attribute_name_length.end());

            const uint8_t zero=0;
            for(size_t i=0;i<attributeCount;++i)
            {
                const std::string &nm=geometry.attributes[i].name;
                out.insert(out.end(),nm.begin(),nm.end());
                out.push_back(zero);
            }
            return true;
        }

        bool add_header_entry(MiniPackBuilder &builder,const GeometryHeader &header,std::string &err)
        {
            return builder.add_entry_from_buffer("GeometryHeader",&header,static_cast<std::uint32_t>(sizeof(GeometryHeader)),err);
        }

        bool add_attribute_meta_entry(MiniPackBuilder &builder,const std::vector<std::uint8_t> &attribute_meta,std::string &err)
        {
            if(!attribute_meta.empty())
            {
                if(attribute_meta.size()>std::numeric_limits<std::uint32_t>::max())
                {
                    err="AttributeMeta too large";
                    return false;
                }
                return builder.add_entry_from_buffer("AttributeMeta",attribute_meta.data(),static_cast<std::uint32_t>(attribute_meta.size()),err);
            }
            else
            {
                return builder.add_entry_from_buffer("AttributeMeta",nullptr,0,err);
            }
        }

        bool add_bounds_entry(MiniPackBuilder &builder,const BoundingVolumes &volumes,std::string &err)
        {
            PackedBounds pb;

            volumes.Pack(&pb);

            return builder.add_entry_from_buffer("BoundingVolumes",&pb,static_cast<std::uint32_t>(sizeof(PackedBounds)),err);
        }

        bool add_attributes_entries(MiniPackBuilder &builder,const Geometry &geometry,const GeometryHeader &header,std::string &err)
        {
            for(size_t i=0; i<geometry.attributes.size(); ++i)
            {
                const auto &attr=geometry.attributes[i];
                const uint32_t stride=GetStrideByFormat(attr.format);
                const size_t expectedSize=static_cast<size_t>(stride)*header.vertexCount;
                if(attr.data.size()!=expectedSize)
                {
                    err=std::string("Attribute data size mismatch in attribute ")+attr.name;
                    return false;
                }
                if(attr.data.size()>std::numeric_limits<std::uint32_t>::max())
                {
                    err=std::string("Attribute data too large in attribute ")+attr.name;
                    return false;
                }
                if(!builder.add_entry_from_buffer(attr.name,attr.data.data(),static_cast<std::uint32_t>(attr.data.size()),err))
                {
                    return false;
                }
            }
            return true;
        }

        bool add_indices_entry(MiniPackBuilder &builder,const Geometry &geometry,uint8_t index_stride,std::string &err)
        {
            if(!geometry.indices.has_value())
            {
                return true;
            }
            const auto count=geometry.indices->count;
            if(!geometry.indicesData.has_value())
            {
                err="Indices metadata present but indicesData missing";
                return false;
            }
            if(geometry.indicesData->size()!=static_cast<size_t>(count)*index_stride)
            {
                err="Index data size mismatch";
                return false;
            }
            if(geometry.indicesData->size()>std::numeric_limits<std::uint32_t>::max())
            {
                err="Index data too large";
                return false;
            }
            return builder.add_entry_from_buffer("indices",geometry.indicesData->data(),static_cast<std::uint32_t>(geometry.indicesData->size()),err);
        }

        // ── Cluster DAG（GeometryHeader.version 5，Standard / DGF 双模式）段写出 ──
        // contract §3.1.1：全部小端、逐字段序列化，不依赖结构体内存布局；
        // float 按位写出，terminal 组的 FLT_MAX 原样保留（读取端不得清洗）。
        class LeBuffer
        {
        public:
            void U8(uint8_t v) { m_bytes.push_back(v); }
            void U16(uint16_t v) { U8(static_cast<uint8_t>(v & 0xFFu)); U8(static_cast<uint8_t>((v >> 8) & 0xFFu)); }
            void U32(uint32_t v) { U16(static_cast<uint16_t>(v & 0xFFFFu)); U16(static_cast<uint16_t>((v >> 16) & 0xFFFFu)); }
            void I32(int32_t v) { U32(static_cast<uint32_t>(v)); }
            void F32(float v) { uint32_t u; std::memcpy(&u, &v, sizeof(u)); U32(u); }
            void Pad(uint32_t n) { for (uint32_t i = 0; i < n; ++i) U8(0); }

            const uint8_t* Data() const { return m_bytes.empty() ? nullptr : m_bytes.data(); }
            size_t Size() const { return m_bytes.size(); }

        private:
            std::vector<uint8_t> m_bytes;
        };

        bool add_entry(MiniPackBuilder &builder, const char *name, const LeBuffer &buf, std::string &err)
        {
            if (buf.Size() > std::numeric_limits<uint32_t>::max())
            {
                err = std::string("Cluster section too large: ") + name;
                return false;
            }
            return builder.add_entry_from_buffer(name, buf.Data(), static_cast<uint32_t>(buf.Size()), err);
        }

        void put_bounds(LeBuffer &b, const MeshletBounds &v)
        {
            for (int k = 0; k < 3; ++k) b.F32(v.center[k]);
            b.F32(v.radius);
            for (int k = 0; k < 3; ++k) b.F32(v.cone_apex[k]);
            for (int k = 0; k < 3; ++k) b.F32(v.cone_axis[k]);
            b.F32(v.cone_cutoff);
            for (int k = 0; k < 3; ++k) b.U8(static_cast<uint8_t>(v.cone_axis_s8[k]));
            b.U8(static_cast<uint8_t>(v.cone_cutoff_s8));
        }

        void put_cluster(LeBuffer &b, const ClusterRecord &c)
        {
            b.U32(c.vertex_offset);
            b.U32(c.triangle_offset);
            b.U32(c.bounds_index);
            b.U32(c.owner_group);
            b.I32(c.refined_group);          // 叶：文件里写 int32 -1
            b.U8(c.vertex_count);
            b.U8(c.triangle_count);
            b.U8(c.depth);
            b.U8(c.reserved8);
            b.U16(c.flags);
            b.U16(c.reserved16);
            b.U32(c.reserved32);
        }

        void put_group(LeBuffer &b, const ClusterGroupRecord &g)
        {
            b.I32(g.depth);
            b.U32(g.member_offset);
            b.U32(g.member_count);
            b.U32(g.flags);
            for (int k = 0; k < 3; ++k) b.F32(g.center[k]);
            b.F32(g.radius);
            b.F32(g.error);
            b.U32(g.cluster_first);
            b.U32(g.cluster_limit);
            b.U32(g.reserved32);
        }

        bool add_cluster_entries(MiniPackBuilder &builder, const Geometry &geometry, const GeometryHeader &header,
                                 const GeometryExportOptions &options, std::string &err)
        {
            if (!geometry.meshlets.has_value() || geometry.meshlets->descriptors.empty())
            {
                // 无 cluster 数据（非三角形图元或 --no-meshlet）：写当前版本 + flags=0，不写 cluster 段
                return true;
            }

            const MeshletData &src = *geometry.meshlets;

            // 写出前全量结构校验（contract §6）；此后仅做语义等价的 ID 重排与 GPU-Native 序列化。
            lod::ClusterDagValidateOptions vopt;
            if (geometry.indices.has_value() && geometry.indicesData.has_value()
                && geometry.indices->count % 3 == 0 && geometry.indices->indexType == IndexType::U32)
            {
                vopt.source_indices = reinterpret_cast<const uint32_t *>(geometry.indicesData->data());
                vopt.source_triangle_count = geometry.indices->count / 3;
            }
            vopt.geometry_vertex_count = header.vertexCount;
            std::string verr;
            if (!lod::ValidateClusterDag(src, vopt, verr))
            {
                err = "Cluster DAG invalid: " + verr;
                return false;
            }

            const uint32_t cluster_count = static_cast<uint32_t>(src.lod_clusters.size());
            const uint32_t group_count = static_cast<uint32_t>(src.lod_groups.size());
            const uint32_t member_total = static_cast<uint32_t>(src.lod_members.size());
            uint32_t vertex_total = static_cast<uint32_t>(src.vertices.size());
            uint32_t triangle_total = static_cast<uint32_t>(src.triangles.size() / 3u);

            // ── 叶子前置稳定重排：[0, leaf_count) 为全部 refined_group == -1 的 cluster ──
            std::vector<uint32_t> order;
            order.reserve(cluster_count);
            uint32_t leaf_count = 0;
            for (uint32_t i = 0; i < cluster_count; ++i)
            {
                if (src.lod_clusters[i].refined_group == pure::kClusterGroupNoneFile)
                {
                    order.push_back(i);
                    ++leaf_count;
                }
            }
            if (leaf_count == 0)
            {
                err = "Cluster DAG has no leaf clusters";
                return false;
            }
            for (uint32_t i = 0; i < cluster_count; ++i)
            {
                if (src.lod_clusters[i].refined_group != pure::kClusterGroupNoneFile)
                    order.push_back(i);
            }

            std::vector<uint32_t> remap(cluster_count, 0u);
            for (uint32_t ni = 0; ni < cluster_count; ++ni)
                remap[order[ni]] = ni;

            std::vector<ClusterRecord> clusters(cluster_count);
            std::vector<MeshletBounds> bounds(cluster_count);
            for (uint32_t ni = 0; ni < cluster_count; ++ni)
            {
                const ClusterRecord &old_c = src.lod_clusters[order[ni]];
                if (old_c.bounds_index >= src.bounds.size())
                {
                    err = "Cluster DAG bounds_index out of range";
                    return false;
                }
                clusters[ni] = old_c;
                // GPU-Native：bounds_index 为几何内 0 基局部下标（= 重排后的 cluster 下标）。
                clusters[ni].bounds_index = ni;
                bounds[ni] = src.bounds[old_c.bounds_index];
            }

            std::vector<uint32_t> members(member_total);
            for (uint32_t k = 0; k < member_total; ++k)
            {
                const uint32_t old_id = src.lod_members[k];
                if (old_id >= cluster_count)
                {
                    err = "Cluster DAG member cluster index out of range";
                    return false;
                }
                members[k] = remap[old_id];
            }

            uint32_t max_depth = 0;
            for (const ClusterGroupRecord &g : src.lod_groups)
            {
                if (g.depth < 0)
                {
                    err = "Cluster DAG group depth negative";
                    return false;
                }
                if (static_cast<uint32_t>(g.depth) > max_depth)
                    max_depth = static_cast<uint32_t>(g.depth);
            }

            // ── 可选：离线 DGF 烘焙（1 Cluster = 1 个 128B 块）──
            bool use_dgf = options.dgf_enabled;
            dgf::ClusterBakeResult dgf_bake;
            if (use_dgf)
            {
                if (!geometry.positions.has_value() || geometry.positions->empty())
                {
                    err = "DGF export requires geometry.positions";
                    return false;
                }
                uint32_t dgf_triangle_total = 0;
                std::string dgf_err;
                if (!dgf::BakeClusters(*geometry.positions, src.vertices, src.triangles,
                                       clusters, options.dgf_target_bits, dgf_bake, dgf_err))
                {
                    if (!dgf_bake.quantization_loss)
                    {
                        err = "DGF bake failed: " + dgf_err;
                        return false;
                    }

                    std::cerr << "[DGF] " << dgf_err
                              << "; falling back to Standard geometry for this mesh\n";
                    use_dgf = false;
                    dgf_bake = dgf::ClusterBakeResult{};
                }
                else
                {
                    for (uint8_t t : dgf_bake.triangle_counts)
                        dgf_triangle_total += t;
                    vertex_total = static_cast<uint32_t>(dgf_bake.vertex_table.size());
                    triangle_total = dgf_triangle_total;
                }
            }

            ClusterHeader ch{};
            ch.magic = kClusterHeaderMagic;
            ch.format_version = kClusterFormatVersion;
            ch.flags = use_dgf ? kClusterHeaderFlagDgf : 0u;
            ch.cluster_count = cluster_count;
            ch.group_count = group_count;
            ch.member_total = member_total;
            ch.leaf_count = leaf_count;
            ch.cluster_vertex_total = vertex_total;
            ch.cluster_triangle_total = triangle_total;
            ch.bvh_node_count = 0;
            ch.bvh_root_count = 0;
            ch.max_depth = static_cast<uint16_t>(max_depth);
            // GPU-Native 段行宽：descriptor 16B / group 48B / bounds 32B。
            ch.cluster_record_size = 16u;
            ch.group_record_size = 48u;
            ch.bounds_record_size = 32u;
            ch.max_cluster_vertices = kMaxClusterVertices;
            ch.max_cluster_triangles = use_dgf ? kMaxDgfClusterTriangles : kMaxClusterTriangles;
            ch.reserved0[0] = ch.reserved0[1] = ch.reserved0[2] = 0;

            LeBuffer hdrBuf;
            hdrBuf.U32(ch.magic);
            hdrBuf.U16(ch.format_version);
            hdrBuf.U16(ch.flags);
            hdrBuf.U32(ch.cluster_count);
            hdrBuf.U32(ch.group_count);
            hdrBuf.U32(ch.member_total);
            hdrBuf.U32(ch.leaf_count);
            hdrBuf.U32(ch.cluster_vertex_total);
            hdrBuf.U32(ch.cluster_triangle_total);
            hdrBuf.U32(ch.bvh_node_count);
            hdrBuf.U32(ch.bvh_root_count);
            hdrBuf.U16(ch.max_depth);
            hdrBuf.U16(ch.cluster_record_size);
            hdrBuf.U16(ch.group_record_size);
            hdrBuf.U16(ch.bounds_record_size);
            hdrBuf.U16(ch.max_cluster_vertices);
            hdrBuf.U16(ch.max_cluster_triangles);
            for (int i = 0; i < 3; ++i) hdrBuf.U32(ch.reserved0[i]);

            // cluster_metas: ClusterMetaRow[cluster_count]（16B，与 GPU ABI 同布局）
            LeBuffer metas;
            for (uint32_t i = 0; i < cluster_count; ++i)
            {
                const ClusterRecord &c = clusters[i];
                metas.U32(c.owner_group);
                metas.U32(c.refined_group == pure::kClusterGroupNoneFile
                              ? 0xFFFFFFFFu
                              : static_cast<uint32_t>(c.refined_group));
                metas.U32((static_cast<uint32_t>(c.depth) & 0xFFu)
                          | ((static_cast<uint32_t>(c.flags) & 0xFFu) << 8u));
                metas.U32(0u);
            }

            // cluster_descriptors: MeshletDescriptorRow[cluster_count]（16B，几何内 0 基局部偏移）
            LeBuffer descriptors;
            for (uint32_t i = 0; i < cluster_count; ++i)
            {
                if (!use_dgf)
                {
                    const ClusterRecord &c = clusters[i];
                    descriptors.U32(c.vertex_offset);
                    descriptors.U32(c.triangle_offset);
                    descriptors.U32(c.bounds_index);
                    descriptors.U32(static_cast<uint32_t>(c.vertex_count)
                                    | (static_cast<uint32_t>(c.triangle_count) << 8u));
                }
                else
                {
                    // DGF: geometry_format = 1 (MESHLET_FORMAT_DGF), triangle_offset 不使用恒 0
                    const uint32_t packed = static_cast<uint32_t>(dgf_bake.vertex_counts[i])
                                          | (static_cast<uint32_t>(dgf_bake.triangle_counts[i]) << 8u)
                                          | (1u << 16u);
                    descriptors.U32(dgf_bake.vertex_offsets[i]);
                    descriptors.U32(dgf_bake.triangle_offsets[i]);
                    descriptors.U32(clusters[i].bounds_index);
                    descriptors.U32(packed);
                }
            }

            // cluster_bounds: MeshletBoundsRow[cluster_count]（32B，离线完成压缩编码）
            LeBuffer boundsBuf;
            for (uint32_t i = 0; i < cluster_count; ++i)
            {
                const MeshletBounds &b = bounds[i];
                for (int k = 0; k < 3; ++k) boundsBuf.F32(b.center[k]);
                boundsBuf.F32(b.radius);
                for (int k = 0; k < 3; ++k) boundsBuf.F32(b.cone_apex[k]);
                const uint32_t packed =
                    (uint32_t(static_cast<uint8_t>(b.cone_axis_s8[0])))
                    | (uint32_t(static_cast<uint8_t>(b.cone_axis_s8[1])) << 8u)
                    | (uint32_t(static_cast<uint8_t>(b.cone_axis_s8[2])) << 16u)
                    | (uint32_t(static_cast<uint8_t>(b.cone_cutoff_s8)) << 24u);
                boundsBuf.U32(packed);
            }

            // cluster_groups: ClusterGroupRow[group_count]（48B）
            LeBuffer groups;
            for (const ClusterGroupRecord &g : src.lod_groups)
            {
                for (int k = 0; k < 3; ++k) groups.F32(g.center[k]);
                groups.F32(g.radius);
                groups.F32(g.error);
                groups.F32(0.0f);
                groups.F32(0.0f);
                groups.F32(0.0f);
                groups.I32(g.depth);
                groups.U32(g.member_offset);
                groups.U32(g.member_count);
                groups.U32(g.flags);
            }

            LeBuffer memberBuf;
            for (uint32_t m : members) memberBuf.U32(m);

            LeBuffer vertexBuf;
            if (!use_dgf)
            {
                for (uint32_t v : src.vertices) vertexBuf.U32(v);
            }
            else
            {
                for (uint32_t v : dgf_bake.vertex_table) vertexBuf.U32(v);
            }

            if (!add_entry(builder, "cluster_header", hdrBuf, err)
                || !add_entry(builder, "cluster_metas", metas, err)
                || !add_entry(builder, "cluster_descriptors", descriptors, err)
                || !add_entry(builder, "cluster_bounds", boundsBuf, err)
                || !add_entry(builder, "cluster_groups", groups, err)
                || !add_entry(builder, "cluster_members", memberBuf, err)
                || !add_entry(builder, "cluster_vertices", vertexBuf, err))
            {
                return false;
            }

            if (use_dgf)
            {
                if (dgf_bake.dgf_blocks.size() != static_cast<size_t>(cluster_count) * 128u)
                {
                    err = "DGF block buffer size mismatch";
                    return false;
                }
                return builder.add_entry_from_buffer("cluster_dgf_blocks",
                    dgf_bake.dgf_blocks.data(),
                    static_cast<uint32_t>(dgf_bake.dgf_blocks.size()), err);
            }

            LeBuffer triangleBuf;
            for (uint32_t t = 0; t < triangle_total; ++t)
            {
                const uint32_t b0 = static_cast<uint8_t>(src.triangles[t * 3u + 0u]);
                const uint32_t b1 = static_cast<uint8_t>(src.triangles[t * 3u + 1u]);
                const uint32_t b2 = static_cast<uint8_t>(src.triangles[t * 3u + 2u]);
                triangleBuf.U32(b0 | (b1 << 8u) | (b2 << 16u));
            }
            return add_entry(builder, "cluster_triangles", triangleBuf, err);
        }

        bool add_skin_entries(MiniPackBuilder &builder, const Geometry &geometry, std::string &err)
        {
            if (!geometry.skin.has_value()) return true;
            const SkinStream &s = *geometry.skin;
            LeBuffer meta;
            meta.U32(s.vertex_count);
            meta.U32(s.joints_per_vertex);
            meta.U32(0u); // weight format: 0 = float32
            if (!add_entry(builder, "skin_meta", meta, err)) return false;

            LeBuffer joints;
            for (uint16_t j : s.joints) joints.U16(j);
            if (!add_entry(builder, "skin_joints", joints, err)) return false;

            LeBuffer weights;
            for (float w : s.weights) weights.F32(w);
            if (!add_entry(builder, "skin_weights", weights, err)) return false;
            return true;
        }

        bool add_morph_entries(MiniPackBuilder &builder, const Geometry &geometry, std::string &err)
        {
            if (geometry.morph_targets.empty()) return true;
            uint32_t vertex_count = 0;
            if (geometry.positions) vertex_count = static_cast<uint32_t>(geometry.positions->size());
            else if (!geometry.attributes.empty()) vertex_count = geometry.attributes[0].count;

            LeBuffer meta;
            meta.U32(static_cast<uint32_t>(geometry.morph_targets.size()));
            meta.U32(vertex_count);
            for (size_t i = 0; i < geometry.morph_targets.size(); ++i)
            {
                const auto &t = geometry.morph_targets[i];
                uint8_t flags = (t.has_position ? 1u : 0u) | (t.has_normal ? 2u : 0u) | (t.has_tangent ? 4u : 0u);
                meta.U8(flags);
                meta.U32(static_cast<uint32_t>(t.positions.size()));
                meta.U32(static_cast<uint32_t>(t.normals.size()));
                meta.U32(static_cast<uint32_t>(t.tangents.size()));
                meta.F32(t.weight);
            }
            if (!add_entry(builder, "morph_meta", meta, err)) return false;

            for (size_t i = 0; i < geometry.morph_targets.size(); ++i)
            {
                const auto &t = geometry.morph_targets[i];
                const std::string prefix = "morph_target_" + std::to_string(i);
                if (!t.positions.empty())
                {
                    LeBuffer b;
                    for (float v : t.positions) b.F32(v);
                    if (!add_entry(builder, (prefix + "_positions").c_str(), b, err)) return false;
                }
                if (!t.normals.empty())
                {
                    LeBuffer b;
                    for (float v : t.normals) b.F32(v);
                    if (!add_entry(builder, (prefix + "_normals").c_str(), b, err)) return false;
                }
                if (!t.tangents.empty())
                {
                    LeBuffer b;
                    for (float v : t.tangents) b.F32(v);
                    if (!add_entry(builder, (prefix + "_tangents").c_str(), b, err)) return false;
                }
            }
            return true;
        }

        bool write_pack(MiniPackBuilder &builder,const std::string &filename,std::string &err)
        {
            auto writer=create_file_writer(filename);
            if(!writer)
            {
                err=std::string("Cannot open file for writing: ")+filename;
                return false;
            }
            MiniPackBuildResult result;
            if(!builder.build_pack(writer.get(), /*index_only*/false,result,err))
            {
                return false;
            }
            return true;
        }
    }

    bool SaveGeometry(Geometry &geometry,const std::string &filename,const GeometryExportOptions &options)
    {
        // Recalculate bounding volumes from positions if available
        if(geometry.positions.has_value() && !geometry.positions->empty())
        {
            geometry.bounding_volume.fromPoints(*geometry.positions);
        }

        uint8_t index_stride=0;
        std::string err;
        if(!get_index_stride(geometry,index_stride,err))
        {
            std::cerr<<"Error: "<<err<<std::endl;
            return false;
        }

        GeometryHeader header=make_header(geometry,index_stride,
            geometry.meshlets.has_value()&&!geometry.meshlets->descriptors.empty());

        std::vector<std::uint8_t> attribute_meta;
        if(!build_attribute_meta(geometry,header,attribute_meta,err))
        {
            std::cerr<<"Error: "<<err<<std::endl;
            return false;
        }

        MiniPackBuilder builder;
        if(!add_header_entry(builder,header,err))
        {
            std::cerr<<"Error: "<<err<<std::endl;
            return false;
        }
        if(!add_attribute_meta_entry(builder,attribute_meta,err))
        {
            std::cerr<<"Error: "<<err<<std::endl;
            return false;
        }
        if(!add_bounds_entry(builder,geometry.bounding_volume,err))
        {
            std::cerr<<"Error: "<<err<<std::endl;
            return false;
        }
        if(!add_attributes_entries(builder,geometry,header,err))
        {
            std::cerr<<"Error: "<<err<<std::endl;
            return false;
        }
        if(!add_skin_entries(builder,geometry,err))
        {
            std::cerr<<"Error: "<<err<<std::endl;
            return false;
        }
        if(!add_morph_entries(builder,geometry,err))
        {
            std::cerr<<"Error: "<<err<<std::endl;
            return false;
        }
        if(!add_indices_entry(builder,geometry,index_stride,err))
        {
            std::cerr<<"Error: "<<err<<std::endl;
            return false;
        }
        if(!add_cluster_entries(builder,geometry,header,options,err))
        {
            std::cerr<<"Error: "<<err<<std::endl;
            return false;
        }

        if(!write_pack(builder,filename,err))
        {
            std::cerr<<"Error: "<<err<<std::endl;
            return false;
        }

        return true;
    }
}//namespace pure
