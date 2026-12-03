#include "pure/Geometry.h"
#include "math/BoundingVolumes.h"
#include "mini_pack_builder.h"
#include "lod/ClusterLodValidate.h"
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

        // 当前格式版本：R7 起只有一个版本，cluster 段是否存在由 header.flags bit0 声明。
        constexpr uint16_t kGeometryFormatVersion = 3;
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

        // ── Cluster DAG（GeometryHeader.version 2）段写出 ──────────────────────────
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

        bool add_cluster_entries(MiniPackBuilder &builder, const Geometry &geometry, const GeometryHeader &header, std::string &err)
        {
            if (!geometry.meshlets.has_value() || geometry.meshlets->descriptors.empty())
            {
                // 无 cluster 数据（非三角形图元或 --no-meshlet）：写当前版本 + flags=0，不写 cluster 段
                return true;
            }

            const MeshletData &md = *geometry.meshlets;

            // 写出前全量校验（contract §6）；旧 meshlet 段已废止，故这里是唯一的结构闸门
            lod::ClusterDagValidateOptions vopt;
            if (geometry.indices.has_value() && geometry.indicesData.has_value()
                && geometry.indices->count % 3 == 0 && geometry.indices->indexType == IndexType::U32)
            {
                vopt.source_indices = reinterpret_cast<const uint32_t *>(geometry.indicesData->data());
                vopt.source_triangle_count = geometry.indices->count / 3;
            }
            vopt.geometry_vertex_count = header.vertexCount;
            std::string verr;
            if (!lod::ValidateClusterDag(md, vopt, verr))
            {
                err = "Cluster DAG invalid: " + verr;
                return false;
            }

            uint32_t max_depth = 0;
            for (const ClusterGroupRecord &g : md.lod_groups)
            {
                if (static_cast<uint32_t>(g.depth) > max_depth)
                    max_depth = static_cast<uint32_t>(g.depth);
            }

            ClusterHeader ch{};
            ch.magic = kClusterHeaderMagic;
            ch.format_version = kClusterFormatVersion;
            ch.flags = 0;                     // 阶段 B 无 BVH 段
            ch.cluster_count = static_cast<uint32_t>(md.lod_clusters.size());
            ch.group_count = static_cast<uint32_t>(md.lod_groups.size());
            ch.member_total = static_cast<uint32_t>(md.lod_members.size());
            ch.leaf_count = static_cast<uint32_t>(md.lod_leaf_ids.size());
            ch.cluster_vertex_total = static_cast<uint32_t>(md.vertices.size());
            ch.cluster_triangle_total = static_cast<uint32_t>(md.triangles.size() / 3);
            ch.bvh_node_count = 0;
            ch.bvh_root_count = 0;
            ch.max_depth = static_cast<uint16_t>(max_depth);
            ch.cluster_record_size = kClusterRecordSize;
            ch.group_record_size = kClusterGroupRecordSize;
            ch.bounds_record_size = kClusterBoundsRecordSize;
            ch.max_cluster_vertices = kMaxClusterVertices;
            ch.max_cluster_triangles = kMaxClusterTriangles;
            ch.reserved0[0] = ch.reserved0[1] = ch.reserved0[2] = 0;

            if (ch.cluster_count > std::numeric_limits<uint32_t>::max() / kClusterRecordSize
                || ch.group_count > std::numeric_limits<uint32_t>::max() / kClusterGroupRecordSize)
            {
                err = "Cluster DAG too large to index";
                return false;
            }

            LeBuffer hdr;
            hdr.U32(ch.magic);
            hdr.U16(ch.format_version);
            hdr.U16(ch.flags);
            hdr.U32(ch.cluster_count);
            hdr.U32(ch.group_count);
            hdr.U32(ch.member_total);
            hdr.U32(ch.leaf_count);
            hdr.U32(ch.cluster_vertex_total);
            hdr.U32(ch.cluster_triangle_total);
            hdr.U32(ch.bvh_node_count);
            hdr.U32(ch.bvh_root_count);
            hdr.U16(ch.max_depth);
            hdr.U16(ch.cluster_record_size);
            hdr.U16(ch.group_record_size);
            hdr.U16(ch.bounds_record_size);
            hdr.U16(ch.max_cluster_vertices);
            hdr.U16(ch.max_cluster_triangles);
            for (int i = 0; i < 3; ++i) hdr.U32(ch.reserved0[i]);

            LeBuffer clusters;
            for (const ClusterRecord &c : md.lod_clusters) put_cluster(clusters, c);

            LeBuffer vertices;
            for (uint32_t v : md.vertices) vertices.U32(v);

            LeBuffer triangles;
            for (uint8_t t : md.triangles) triangles.U8(t);

            LeBuffer bounds;
            for (const MeshletBounds &b : md.bounds) put_bounds(bounds, b);

            LeBuffer groups;
            for (const ClusterGroupRecord &g : md.lod_groups) put_group(groups, g);

            LeBuffer members;
            for (uint32_t m : md.lod_members) members.U32(m);

            LeBuffer leaves;
            for (uint32_t l : md.lod_leaf_ids) leaves.U32(l);

            return add_entry(builder, "cluster_header", hdr, err)
                && add_entry(builder, "cluster_meshlets", clusters, err)
                && add_entry(builder, "cluster_vertices", vertices, err)
                && add_entry(builder, "cluster_triangles", triangles, err)
                && add_entry(builder, "cluster_bounds", bounds, err)
                && add_entry(builder, "cluster_groups", groups, err)
                && add_entry(builder, "cluster_members", members, err)
                && add_entry(builder, "cluster_leaf_ids", leaves, err);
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

    bool SaveGeometry(Geometry &geometry,const std::string &filename)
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
        if(!add_indices_entry(builder,geometry,index_stride,err))
        {
            std::cerr<<"Error: "<<err<<std::endl;
            return false;
        }
        if(!add_cluster_entries(builder,geometry,header,err))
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
