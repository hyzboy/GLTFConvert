#include "dgf/DgfClusterCodec.h"

#include <DGF.h>
#include <DGFBaker.h>

#include <algorithm>
#include <cstring>

namespace dgf
{
    namespace
    {
        bool g_dgf_export_enabled = false;
        int  g_dgf_target_bits = 12;
    }

    void SetExportOptions(bool enabled, int target_bits)
    {
        g_dgf_export_enabled = enabled;
        g_dgf_target_bits = target_bits;
    }

    bool IsExportEnabled()
    {
        return g_dgf_export_enabled;
    }

    int GetTargetBits()
    {
        return g_dgf_target_bits;
    }

    bool BakeClusters(const std::vector<glm::vec3> &positions,
                      const std::vector<uint32_t> &meshlet_vertices,
                      const std::vector<uint8_t> &meshlet_triangles,
                      const std::vector<pure::ClusterRecord> &clusters,
                      int target_bits,
                      ClusterBakeResult &out,
                      std::string &err)
    {
        out = ClusterBakeResult{};
        err.clear();

        if (positions.empty())
        {
            err = "DGF export requires decoded POSITION data";
            return false;
        }
        if (clusters.empty())
        {
            err = "DGF export requires at least one cluster";
            return false;
        }
        if (target_bits < 10 || target_bits > 16)
        {
            err = "dgf_target_bits must be in [10, 16]";
            return false;
        }

        for (size_t i = 0; i < clusters.size(); ++i)
        {
            const pure::ClusterRecord &c = clusters[i];
            if (c.vertex_count == 0 || c.vertex_count > pure::kMaxClusterVertices)
            {
                err = "cluster " + std::to_string(i) + " vertex_count out of range";
                return false;
            }
            if (c.triangle_count == 0 || c.triangle_count > pure::kMaxClusterTriangles)
            {
                err = "cluster " + std::to_string(i) + " triangle_count out of range";
                return false;
            }
            if (size_t(c.vertex_offset) + c.vertex_count > meshlet_vertices.size())
            {
                err = "cluster " + std::to_string(i) + " vertex range exceeds meshlet_vertices";
                return false;
            }
            if ((size_t(c.triangle_offset) + c.triangle_count) * 3 > meshlet_triangles.size())
            {
                err = "cluster " + std::to_string(i) + " triangle range exceeds meshlet_triangles";
                return false;
            }
            for (uint32_t v = 0; v < c.vertex_count; ++v)
            {
                if (meshlet_vertices[size_t(c.vertex_offset) + v] >= positions.size())
                {
                    err = "cluster " + std::to_string(i) + " references vertex out of positions range";
                    return false;
                }
            }
            for (uint32_t t = 0; t < c.triangle_count; ++t)
            {
                const size_t base = (size_t(c.triangle_offset) + t) * 3;
                for (int k = 0; k < 3; ++k)
                {
                    if (meshlet_triangles[base + k] >= c.vertex_count)
                    {
                        err = "cluster " + std::to_string(i) + " local index out of cluster vertex range";
                        return false;
                    }
                }
            }
        }

        DGFBaker::Config config{};
        config.packer = DGFBaker::PackerMode::SAH;
        config.quantizationMode = DGFBaker::QuantizationMode::TARGET_BIT_WIDTH;
        config.targetBitWidth = static_cast<size_t>(target_bits);
        config.blockMaxTris = DGF::MAX_TRIS;
        config.blockMaxVerts = DGF::MAX_VERTS;
        config.generateVertexTable = true;
        config.generateTriangleRemap = false;
        config.weldVertices = false;
        config.postQuantizationWelding = false;
        config.quantizeForAnimation = false;
        config.enableUserData = false;
        config.allowInternalThreading = false;

        bool reader_ok = true;
        std::string reader_err;

        DGFBaker::ClusteredMesh mesh(
            clusters.size(),
            [&](size_t cluster_index, float *output, size_t max_verts) -> size_t
            {
                const pure::ClusterRecord &c = clusters[cluster_index];
                const size_t n = std::min<size_t>(c.vertex_count, max_verts);
                if (n != c.vertex_count)
                {
                    reader_ok = false;
                    reader_err = "DGF cluster vertex reader max_verts smaller than cluster vertex_count";
                    return 0;
                }
                for (size_t i = 0; i < n; ++i)
                {
                    const uint32_t gi = meshlet_vertices[size_t(c.vertex_offset) + i];
                    if (gi >= positions.size())
                    {
                        reader_ok = false;
                        reader_err = "DGF cluster vertex reader index out of range";
                        return 0;
                    }
                    const glm::vec3 &p = positions[gi];
                    output[3 * i + 0] = p.x;
                    output[3 * i + 1] = p.y;
                    output[3 * i + 2] = p.z;
                }
                return n;
            },
            [&](size_t cluster_index, uint8_t *output, size_t max_tris) -> size_t
            {
                const pure::ClusterRecord &c = clusters[cluster_index];
                const size_t n = std::min<size_t>(c.triangle_count, max_tris);
                if (n != c.triangle_count)
                {
                    reader_ok = false;
                    reader_err = "DGF cluster index reader max_tris smaller than cluster triangle_count";
                    return 0;
                }
                const size_t src_offset = size_t(c.triangle_offset) * 3;
                std::memcpy(output, meshlet_triangles.data() + src_offset, n * 3);
                return n;
            },
            [&](size_t cluster_index, DGFBaker::TriangleAttributes *output, size_t max_tris) -> size_t
            {
                const pure::ClusterRecord &c = clusters[cluster_index];
                const size_t n = std::min<size_t>(c.triangle_count, max_tris);
                if (n != c.triangle_count)
                {
                    reader_ok = false;
                    reader_err = "DGF cluster attribute reader max_tris smaller than cluster triangle_count";
                    return 0;
                }
                const DGFBaker::TriangleAttributes default_attribs{};
                for (size_t i = 0; i < n; ++i)
                    output[i] = default_attribs;
                return n;
            });

        DGFBaker::Baker baker(config);
        DGFBaker::BakerOutputPreclustered baked = baker.BakeDGFPreclustered(mesh);

        if (!reader_ok)
        {
            err = reader_err.empty() ? "DGF cluster reader failed" : reader_err;
            return false;
        }
        if (baked.clusters.size() != clusters.size())
        {
            err = "DGFBaker returned unexpected cluster count";
            return false;
        }

        out.dgf_blocks.reserve(clusters.size() * DGF::BLOCK_SIZE);
        out.vertex_offsets.reserve(clusters.size());
        out.triangle_offsets.reserve(clusters.size());
        out.vertex_counts.reserve(clusters.size());
        out.triangle_counts.reserve(clusters.size());

        for (size_t i = 0; i < clusters.size(); ++i)
        {
            const pure::ClusterRecord &c = clusters[i];
            const DGFBaker::BakerOutputPreclustered::OutputCluster &oc = baked.clusters[i];

            if (oc.dgfBlocks.size() != DGF::BLOCK_SIZE)
            {
                const size_t block_count = oc.dgfBlocks.size() / DGF::BLOCK_SIZE;
                DGF::MetaData m{};
                DGF::DecodeMetaData(&m, oc.dgfBlocks.data());
                err = "DGF cluster " + std::to_string(i) + " produced " + std::to_string(block_count)
                    + " block(s) (expected 1; verts=" + std::to_string(c.vertex_count)
                    + " tris=" + std::to_string(c.triangle_count)
                    + " first_block v=" + std::to_string(int(m.numVerts))
                    + " t=" + std::to_string(int(m.numTris))
                    + " bpp=(" + std::to_string(int(m.xBits)) + ","
                    + std::to_string(int(m.yBits)) + ","
                    + std::to_string(int(m.zBits)) + ")"
                    + " target_bits=" + std::to_string(target_bits)
                    + "); reduce DGF cluster triangle/vertex budget or target_bits";
                return false;
            }

            const uint8_t *block = oc.dgfBlocks.data();
            const size_t block_verts = DGF::DecodeVertexCount(block);
            const size_t block_tris = DGF::DecodeTriangleCount(block);
            if (block_verts == 0 || block_verts > DGF::MAX_VERTS)
            {
                err = "DGF cluster " + std::to_string(i) + " decoded vertex count out of range";
                return false;
            }
            if (block_tris == 0 || block_tris > DGF::MAX_TRIS)
            {
                err = "DGF cluster " + std::to_string(i) + " decoded triangle count out of range";
                return false;
            }
            if (block_tris != c.triangle_count)
            {
                err = "DGF cluster " + std::to_string(i) + " decoded triangle count mismatch (degenerate triangles are not supported in DGF mode)";
                return false;
            }
            if (oc.vertexTable.size() != block_verts)
            {
                err = "DGF cluster " + std::to_string(i) + " vertex table size mismatch";
                return false;
            }

            out.vertex_offsets.push_back(static_cast<uint32_t>(out.vertex_table.size()));
            out.triangle_offsets.push_back(0u);
            out.vertex_counts.push_back(static_cast<uint8_t>(block_verts));
            out.triangle_counts.push_back(static_cast<uint8_t>(block_tris));

            for (size_t v = 0; v < block_verts; ++v)
            {
                const uint8_t local = oc.vertexTable[v];
                if (local >= c.vertex_count)
                {
                    err = "DGF cluster " + std::to_string(i) + " vertex table entry out of cluster range";
                    return false;
                }
                const uint32_t gi = meshlet_vertices[size_t(c.vertex_offset) + local];
                if (gi >= positions.size())
                {
                    err = "DGF cluster " + std::to_string(i) + " mapped vertex index out of range";
                    return false;
                }
                out.vertex_table.push_back(gi);
            }

            out.dgf_blocks.insert(out.dgf_blocks.end(), block, block + DGF::BLOCK_SIZE);
        }

        return true;
    }
} // namespace dgf
