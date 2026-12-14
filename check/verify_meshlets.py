#!/usr/bin/env python3
"""Exercise glTF conversion and inspect the resulting Geometry MiniPack."""

import argparse
import base64
import collections
import json
import math
import os
import pathlib
import struct
import subprocess
import tempfile

CLUSTER_SECTIONS_STANDARD = ("cluster_header", "cluster_metas", "cluster_descriptors",
                             "cluster_bounds", "cluster_groups", "cluster_members",
                             "cluster_vertices", "cluster_triangles")
CLUSTER_SECTIONS_DGF = ("cluster_header", "cluster_metas", "cluster_descriptors",
                        "cluster_bounds", "cluster_groups", "cluster_members",
                        "cluster_vertices", "cluster_dgf_blocks")
CLUSTER_SECTIONS = CLUSTER_SECTIONS_STANDARD + ("cluster_dgf_blocks",)
LEGACY_SECTIONS = ("meshlets", "meshlet_vertices", "meshlet_triangles", "meshlet_bounds")
FLT_MAX = 3.4028234663852886e+38


def pack_entries(path):
    data = path.read_bytes()
    assert data[:8] == b"MiniPack"
    info_size, version, count = struct.unpack_from("<III", data, 8)
    assert version == 1
    pos = 20
    lengths = data[pos:pos + count]
    pos += count
    names = []
    for length in lengths:
        names.append(data[pos:pos + length].decode("utf-8"))
        pos += length
        assert data[pos] == 0
        pos += 1
    offsets = struct.unpack_from(f"<{count}I", data, pos)
    sizes = struct.unpack_from(f"<{count}I", data, pos + count * 4)
    start = 12 + info_size
    return {name: data[start + offset:start + offset + size]
            for name, offset, size in zip(names, offsets, sizes)}


def write_gltf(path, vertices, indices, component, mode):
    positions = b"".join(struct.pack("<3f", *v) for v in vertices)
    normals = struct.pack("<3f", 0, 0, 1) * len(vertices)
    texcoords = struct.pack("<2f", 0, 0) * len(vertices)
    encoded = b"" if indices is None else struct.pack(
        f"<{len(indices)}{ {5121: 'B', 5123: 'H', 5125: 'I'}[component]}", *indices)
    raw = positions + normals + texcoords + encoded
    primitive = {"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2},
                 "mode": mode, "material": 0}
    doc = {
        "asset": {"version": "2.0"},
        "scene": 0, "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0}], "meshes": [{"primitives": [primitive]}],
        "materials": [{"pbrMetallicRoughness": {"baseColorFactor": [1, 1, 1, 1]}}],
        "buffers": [{"byteLength": len(raw), "uri":
                     "data:application/octet-stream;base64," + base64.b64encode(raw).decode()}],
        "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": len(positions)},
                        {"buffer": 0, "byteOffset": len(positions), "byteLength": len(normals)},
                        {"buffer": 0, "byteOffset": len(positions) + len(normals),
                         "byteLength": len(texcoords)}],
        "accessors": [{"bufferView": 0, "componentType": 5126, "count": len(vertices),
                       "type": "VEC3", "min": [0, 0, 0], "max": [255, 2, 1]},
                      {"bufferView": 1, "componentType": 5126, "count": len(vertices), "type": "VEC3"},
                      {"bufferView": 2, "componentType": 5126, "count": len(vertices), "type": "VEC2"}],
    }
    if indices is not None:
        primitive["indices"] = 3
        doc["bufferViews"].append({"buffer": 0, "byteOffset": len(positions) + len(normals) + len(texcoords),
                                   "byteLength": len(encoded)})
        doc["accessors"].append({"bufferView": 3, "componentType": component,
                                 "count": len(indices), "type": "SCALAR"})
    path.write_text(json.dumps(doc), encoding="utf-8")


def verify_geometry(entries, expected, meshlets, topology):
    version, primitive, vertices, stride, count, _, _, flags = struct.unpack("<HBIBIBBB", entries["GeometryHeader"])
    assert primitive == topology
    # 当前版本 v5；cluster 段由 flags bit0 声明，声明与段必须双向一致
    assert version == 5, f"geometry must be the current version 5, got {version}"
    assert (flags & ~1) == 0, f"GeometryHeader.flags 含未定义位: {flags}"
    if expected is not None:
        assert stride == 4 and count == len(expected)
        assert list(struct.unpack(f"<{count}I", entries["indices"])) == expected
    if not meshlets:
        # 声明无 cluster：不得出现 cluster 段，也不得残留旧版段
        assert flags == 0, f"flags {flags} 但未生成 cluster 数据"
        assert not set(CLUSTER_SECTIONS).intersection(entries)
        assert not set(LEGACY_SECTIONS).intersection(entries)
        return
    assert flags == 1, f"声明带 cluster 时 flags 必须为 1，实际 {flags}"
    assert not set(LEGACY_SECTIONS).intersection(entries), "旧版 meshlet* 段不应再写出"
    hdr = parse_cluster_header(entries["cluster_header"])
    assert (hdr["flags"] & ~1) == 0, f"cluster_header.flags 含未定义位: {hdr['flags']}"
    is_dgf = bool(hdr["flags"] & 1)
    required = CLUSTER_SECTIONS_DGF if is_dgf else CLUSTER_SECTIONS_STANDARD
    forbidden = "cluster_triangles" if is_dgf else "cluster_dgf_blocks"
    assert set(required).issubset(entries), sorted(required)
    assert forbidden not in entries, f"{'DGF' if is_dgf else 'Standard'} 模式禁止写出 {forbidden}"
    verify_cluster_dag(entries, vertices, expected)


def parse_cluster_header(raw):
    assert len(raw) == 64, len(raw)
    (magic, fmt, flags, cluster_count, group_count, member_total, leaf_count,
     vertex_total, triangle_total, bvh_nodes, bvh_roots, max_depth,
     cluster_rs, group_rs, bounds_rs, max_vertices, max_triangles,
     res0, res1, res2) = struct.unpack("<IHHIIIIIIIIHHHHHHIII", raw)
    return {
        "magic": magic, "format_version": fmt, "flags": flags,
        "cluster_count": cluster_count, "group_count": group_count,
        "member_total": member_total, "leaf_count": leaf_count,
        "vertex_total": vertex_total, "triangle_total": triangle_total,
        "bvh_node_count": bvh_nodes, "bvh_root_count": bvh_roots,
        "max_depth": max_depth, "cluster_record_size": cluster_rs,
        "group_record_size": group_rs, "bounds_record_size": bounds_rs,
        "max_cluster_vertices": max_vertices, "max_cluster_triangles": max_triangles,
        "reserved": (res0, res1, res2),
    }


def parse_dgf_block_header(block):
    """解析 128B DGF 块前 20B 头（与 DGFLib/DGFDecompression.hlsl 位域一致）。"""
    h0, h1, h2, h3, h4, h5 = struct.unpack_from("<6I", block, 0)
    num_triangles = ((h0 >> 16) & 0x3F) + 1
    num_verts = ((h0 >> 10) & 0x3F) + 1
    bits_per_index = ((h0 >> 8) & 3) + 3
    bits_per_component = ((h2 & 0xF) + 1, ((h2 >> 4) & 0xF) + 1, (h3 & 0xF) + 1)
    anchor = (
        (h1 if h1 < 0x80000000 else h1 - 0x100000000) >> 8,
        (h2 if h2 < 0x80000000 else h2 - 0x100000000) >> 8,
        (h3 if h3 < 0x80000000 else h3 - 0x100000000) >> 8,
    )
    scale_bits = (h1 & 0xFF) << 23
    scale = struct.unpack("<f", struct.pack("<I", scale_bits))[0]
    have_user_data = (h4 >> 29) & 1
    bit_size = 32 * (5 + have_user_data)
    return {
        "num_triangles": num_triangles,
        "num_verts": num_verts,
        "bits_per_index": bits_per_index,
        "bits_per_component": bits_per_component,
        "anchor": anchor,
        "scale": scale,
        "have_user_data": have_user_data,
        "bit_size": bit_size,
    }


def verify_cluster_dag(entries, vertex_count, expected, *, check_bounds=False):
    """Geometry v5 GPU-Native：Standard / DGF 双模式文件级 + 结构自检"""
    h = parse_cluster_header(entries["cluster_header"])
    assert h["magic"] == 0x444F4C43, hex(h["magic"])          # 'CLOD'
    assert h["format_version"] == 3
    assert h["cluster_record_size"] == 16
    assert h["group_record_size"] == 48
    assert h["bounds_record_size"] == 32
    assert h["max_cluster_vertices"] == 64
    assert (h["flags"] & ~1) == 0, f"cluster_header.flags 含未定义位: {h['flags']}"
    is_dgf = bool(h["flags"] & 1)
    assert h["max_cluster_triangles"] == (64 if is_dgf else 124), h["max_cluster_triangles"]
    assert h["reserved"] == (0, 0, 0)
    assert h["bvh_node_count"] == 0 and h["bvh_root_count"] == 0
    assert h["member_total"] == h["cluster_count"]

    metas_raw = entries["cluster_metas"]
    desc_raw = entries["cluster_descriptors"]
    bounds_raw = entries["cluster_bounds"]
    groups_raw = entries["cluster_groups"]
    members_raw = entries["cluster_members"]
    vert_raw = entries["cluster_vertices"]
    dgf_raw = entries.get("cluster_dgf_blocks")
    tri_raw = entries.get("cluster_triangles")
    cc, gc, mc, lc = (h["cluster_count"], h["group_count"], h["member_total"], h["leaf_count"])
    assert cc > 0 and gc > 0 and 0 < lc <= cc
    assert len(metas_raw) == cc * 16
    assert len(desc_raw) == cc * 16
    assert len(bounds_raw) == cc * 32
    assert len(groups_raw) == gc * 48
    assert len(members_raw) == mc * 4
    assert len(vert_raw) == h["vertex_total"] * 4
    if is_dgf:
        assert tri_raw is None, "DGF 模式禁止 cluster_triangles"
        assert dgf_raw is not None and len(dgf_raw) == cc * 128
        tpacked = ()
        tpool = []
    else:
        assert dgf_raw is None, "Standard 模式禁止 cluster_dgf_blocks"
        assert tri_raw is not None and len(tri_raw) == h["triangle_total"] * 4
        tpacked = struct.unpack(f"<{len(tri_raw) // 4}I", tri_raw)
        tpool = [((p & 0xFF), ((p >> 8) & 0xFF), ((p >> 16) & 0xFF)) for p in tpacked]
        assert all((p >> 24) == 0 for p in tpacked)

    metas = [struct.unpack_from("<IIII", metas_raw, o) for o in range(0, len(metas_raw), 16)]
    descs = [struct.unpack_from("<IIII", desc_raw, o) for o in range(0, len(desc_raw), 16)]
    bounds = [struct.unpack_from("<4f3fI", bounds_raw, o) for o in range(0, len(bounds_raw), 32)]
    grps = []
    for o in range(0, len(groups_raw), 48):
        g = struct.unpack_from("<4f4fiIII", groups_raw, o)
        grps.append((g[0:4], g[4:8], g[8], g[9], g[10], g[11]))
    members = struct.unpack(f"<{len(members_raw) // 4}I", members_raw)
    vpool = struct.unpack(f"<{len(vert_raw) // 4}I", vert_raw)
    if check_bounds:
        position_stride = len(entries["POSITION"]) // vertex_count
        assert position_stride in (12, 16)
    assert len(bounds) == cc and len(metas) == cc and len(descs) == cc
    block_headers = []
    if is_dgf:
        for cid in range(cc):
            bh = parse_dgf_block_header(dgf_raw[cid * 128:(cid + 1) * 128])
            assert 1 <= bh["num_verts"] <= 64 and 1 <= bh["num_triangles"] <= 64, (cid, bh)
            assert bh["scale"] > 0.0 and math.isfinite(bh["scale"]), (cid, bh)
            assert bh["have_user_data"] == 0, (cid, bh)
            block_headers.append(bh)
    else:
        assert len(tpacked) == h["triangle_total"]

    for gid, (cr, ee, depth, moff, mcnt, gflags) in enumerate(grps):
        cx, cy, cz, radius = cr
        error = ee[0]
        assert mcnt >= 1 and moff + mcnt <= len(members), gid
        assert 0 <= depth <= h["max_depth"], (gid, depth)
        assert (gflags & ~1) == 0, (gid, gflags)
        assert math.isfinite(cx) and math.isfinite(cy) and math.isfinite(cz)
        assert math.isfinite(radius) and radius >= 0.0, gid
        terminal = (gflags & 1) != 0
        assert terminal == (error == FLT_MAX), (gid, error, gflags)
        assert terminal or (math.isfinite(error) and error >= 0.0), (gid, error)
        referenced = any(m[1] == gid for m in metas)
        assert terminal == (not referenced), gid

    vertex_sum = triangle_sum = 0
    leaf_set = []
    owner_members = collections.defaultdict(set)
    for cid, ((owner, refined, depth_flags, mres), (vo, to, bidx, packed)) in enumerate(zip(metas, descs)):
        assert mres == 0 and bidx == cid, cid
        depth = depth_flags & 0xFF
        cflags = (depth_flags >> 8) & 0xFF
        assert (depth_flags >> 16) == 0, cid
        vcnt = packed & 0xFF
        tcnt = (packed >> 8) & 0xFF
        fmt = (packed >> 16) & 0xFF
        dflags = (packed >> 24) & 0xFF
        assert fmt == (1 if is_dgf else 0) and dflags == 0, cid
        if is_dgf:
            assert to == 0, cid
            bh = block_headers[cid]
            assert vcnt == bh["num_verts"] and tcnt == bh["num_triangles"], (cid, vcnt, tcnt)
            assert 0 < vcnt <= 64 and 0 < tcnt <= 64, cid
        else:
            assert 0 < vcnt <= 64 and 0 < tcnt <= 124, cid
        assert 0 <= depth <= h["max_depth"], (cid, depth)
        assert owner < gc, cid
        assert refined == 0xFFFFFFFF or refined < gc, cid
        leaf = refined == 0xFFFFFFFF
        assert leaf == (cid < lc), (cid, refined, lc)
        assert (cflags & 1) == (1 if leaf else 0), cid
        assert (cflags & ~1) == 0 and depth == grps[owner][2], (cid, depth, grps[owner][2])
        assert vo + vcnt <= len(vpool), cid
        if not is_dgf:
            assert to + tcnt <= len(tpool), cid
        cr = bounds[cid]
        assert math.isfinite(cr[3]) and cr[3] >= 0.0, cid
        assert all(math.isfinite(v) for v in cr[:3]), cid
        # meshoptimizer 忽略退化三角形，仅在非退化网格上逐顶点检查包围球。
        if check_bounds:
            for vertex in vpool[vo:vo + vcnt]:
                point = struct.unpack_from("<3f", entries["POSITION"], vertex * position_stride)
                assert math.dist(point, cr[:3]) <= cr[3] + 1e-5 * max(1.0, cr[3]), (cid, vertex, point, cr)
        vertex_sum += vcnt
        triangle_sum += tcnt
        if leaf:
            leaf_set.append(cid)
        else:
            assert grps[refined][2] < depth, cid
        owner_members[owner].add(cid)
    assert leaf_set == list(range(lc))
    # 在 v4 中 leave/cluster 的 vertex/triangle 偏移按每 cluster 独立计算，
    # 但总池仍必须由各 cluster 区间严格拼满。
    assert vertex_sum == h["vertex_total"], (vertex_sum, h["vertex_total"])
    assert triangle_sum == h["triangle_total"], (triangle_sum, h["triangle_total"])

    # 成员表是 cluster id 的完整划分，且与 owner 一致
    assert len(members) == cc
    assert sorted(members) == list(range(cc)), (len(members), cc)
    for gid, (cr, ee, depth, moff, mcnt, gflags) in enumerate(grps):
        assert set(members[moff:moff + mcnt]) == owner_members[gid], gid

    # 索引合法性 + 局部索引范围
    for cid, (meta, desc) in enumerate(zip(metas, descs)):
        vo, to, bidx, packed = desc
        vcnt = packed & 0xFF
        tcnt = (packed >> 8) & 0xFF
        table = vpool[vo:vo + vcnt]
        assert all(v < vertex_count for v in table), cid
        if not is_dgf:
            for t in range(to, to + tcnt):
                assert all(i < vcnt for i in tpool[t]), (cid, t)

    # 叶子精确覆盖源三角形（R5：保留绕序；循环旋转等价）
    if expected is not None:
        if is_dgf:
            # DGF 拓扑压缩块不在 Python 侧展开；此处确保叶三角形总数守恒，
            # 具体拓扑/顶点位置由 GLTFConvert 的 C++ DGFLib 回读测试与 GPU 解码对拍负责。
            assert sum((descs[cid][3] >> 8) & 0xFF for cid in leaf_set) == len(expected) // 3
            if dgf_raw is not None:
                assert sum(bh["num_triangles"] for bh in block_headers) == h["triangle_total"]
        else:
            def tri_key(a, b, c):
                return min((a, b, c), (b, c, a), (c, a, b))

            got = []
            for cid in leaf_set:
                vo, to, bidx, packed = descs[cid]
                vcnt = packed & 0xFF
                tcnt = (packed >> 8) & 0xFF
                table = vpool[vo:vo + vcnt]
                for t in range(to, to + tcnt):
                    got.append(tri_key(*(table[i] for i in tpool[t])))
            src = [tri_key(expected[i], expected[i + 1], expected[i + 2])
                   for i in range(0, len(expected), 3)]
            assert collections.Counter(got) == collections.Counter(src), (len(got), len(src))
            assert sum((descs[cid][3] >> 8) & 0xFF for cid in leaf_set) == len(expected) // 3

    # 顶点/三角形池严格拼满（无重叠、无空洞、无零长）
    span_sets = [ (sorted((d[0], d[3] & 0xFF) for d in descs), h["vertex_total"], "vertices") ]
    if not is_dgf:
        span_sets.append((sorted((d[1], (d[3] >> 8) & 0xFF) for d in descs), h["triangle_total"], "triangles"))
    for spans, total, what in span_sets:
        cursor = 0
        for off, cnt in spans:
            assert cnt > 0 and off == cursor, (what, off, cursor, cnt)
            cursor += cnt
        assert cursor == total, (what, cursor, total)

    # 至少一个 cluster 达到 max_depth
    assert max(g[2] for g in grps) == h["max_depth"]
    return h


class CoverageHole(AssertionError):
    pass


def coarsest_cut_clusters(entries):
    """最粗合法 cut：所有 terminal 组的成员 cluster（= tri_lowest 的定义）"""
    groups_raw = entries["cluster_groups"]
    members_raw = entries["cluster_members"]
    grps = []
    for o in range(0, len(groups_raw), 48):
        g = struct.unpack_from("<4f4fiIII", groups_raw, o)
        grps.append((g[0:4], g[4:8], g[8], g[9], g[10], g[11]))
    members = struct.unpack(f"<{len(members_raw) // 4}I", members_raw)
    cut = []
    for cr, ee, depth, moff, mcnt, gflags in grps:
        if gflags & 1:
            cut.extend(members[moff:moff + mcnt])
    return cut


def assert_cut_covers(entries, vertices, cut_ids, tol_ratio=1e-4):
    """R1.4 覆盖冒烟：源表面顶点必须落在最粗 cut 的某个 cluster 球内。

    球是保守的（radius 已含累计误差），所以「不漏点」是必要条件；
    粗输出不完整时该区域会有点落空。容差只吸收浮点误差，不能吞掉缺失。
    """
    bounds_raw = entries["cluster_bounds"]
    bnds = [struct.unpack_from("<4f3fI", bounds_raw, o) for o in range(0, len(bounds_raw), 32)]
    xs = [v[0] for v in vertices]
    ys = [v[1] for v in vertices]
    zs = [v[2] for v in vertices]
    extent = ((max(xs) - min(xs)) ** 2 + (max(ys) - min(ys)) ** 2 + (max(zs) - min(zs)) ** 2) ** 0.5
    tol = max(1e-4, tol_ratio * extent)
    spheres = [(bnds[c][0], bnds[c][1], bnds[c][2], bnds[c][3] + tol) for c in cut_ids]
    uncovered = 0
    first = None
    for (x, y, z) in vertices:
        covered = False
        for (cx, cy, cz, r) in spheres:
            if (x - cx) ** 2 + (y - cy) ** 2 + (z - cz) ** 2 <= r * r:
                covered = True
                break
        if not covered:
            uncovered += 1
            if first is None:
                first = (x, y, z)
    if uncovered:
        raise CoverageHole("最粗 cut 未覆盖 %d 个源顶点（首个 %s，cut=%d 个 cluster）"
                           % (uncovered, first, len(spheres)))


def grid_mesh(n, height=lambda x, y: 0.35 * math.sin(x * 0.7) * math.cos(y * 0.9)):
    """带起伏的平面网格：简化误差可控，足以生成多层 Cluster DAG。"""
    verts = []
    for y in range(n + 1):
        for x in range(n + 1):
            verts.append((float(x), float(y), height(x, y)))

    def at(x, y):
        return y * (n + 1) + x

    idx = []
    for y in range(n):
        for x in range(n):
            v00, v10, v01, v11 = at(x, y), at(x + 1, y), at(x, y + 1), at(x + 1, y + 1)
            idx += [v00, v10, v11, v00, v11, v01]
    return verts, idx


def torus_mesh(R=1.0, r=0.35, nu=24, nv=12):
    """闭合环面：每条边恰好被两个三角形共享 ⇒ 无开放边、无退化三角形（R2 的 0 锁对照）。

    用环面而不是立方体：手写立方体会让部分角点在导入后重合（退化三角形），
    那种输入本身就该被 deg= 统计并跳过，不适合当「闭合网格 0 锁」的对照。
    """
    verts, idx = [], []
    for i in range(nu):
        cu, su = math.cos(2 * math.pi * i / nu), math.sin(2 * math.pi * i / nu)
        for j in range(nv):
            cv, sv = math.cos(2 * math.pi * j / nv), math.sin(2 * math.pi * j / nv)
            verts.append(((R + r * cv) * cu, (R + r * cv) * su, r * sv))
    for i in range(nu):
        for j in range(nv):
            a = i * nv + j
            b = ((i + 1) % nu) * nv + j
            c = ((i + 1) % nu) * nv + (j + 1) % nv
            d = i * nv + (j + 1) % nv
            idx += [a, b, c, a, c, d]
    return verts, idx


def seam_grid_mesh(n):
    """开放网格 + 边界环顶点复制：导出后会含退化三角形（§6.24 误报的真实来源）。

    显式用原顶点和同位置的副本构造一个三角形 ⇒
    零面积三角形被 meshopt 剔除，只被它引用的边随之消失。
    """
    W = n + 1
    verts = [(float(x), float(y), 0.0) for y in range(W) for x in range(W)]
    dup = {}
    for y in range(W):
        for x in range(W):
            if x in (0, n) or y in (0, n):
                dup[y * W + x] = len(verts)
                verts.append((float(x), float(y), 0.0))

    def ref(i):
        return dup.get(i, i)

    idx = []
    for y in range(n):
        for x in range(n):
            v00 = y * W + x
            v10, v01, v11 = v00 + 1, v00 + W, v00 + W + 1
            idx += [ref(v00), ref(v10), ref(v11), ref(v00), ref(v11), ref(v01)]
    idx += [0, dup[0], W + 2]
    return verts, idx


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", required=True, type=pathlib.Path)
    args = parser.parse_args()
    vertices = [(float(i), float(i % 2), 0.0) for i in range(210)]
    cases = [
        ("u8", list(range(210)), 5121, 4, list(range(210)), True, 3, []),
        ("u16", [0, 1, 2, 3, 4, 5], 5123, 4, [0, 1, 2, 3, 4, 5], True, 3, []),
        ("u32", [0, 1, 2], 5125, 4, [0, 1, 2], True, 3, []),
        ("nonindexed", None, 5123, 4, list(range(210)), True, 3, []),
        ("nonindexed_strip", None, 5123, 5,
         [x for j in range(2, 210) for x in (j - (1 if j % 2 else 2),
                                                j - (2 if j % 2 else 1), j)], True, 3, []),
        ("nonindexed_fan", None, 5123, 6,
         [x for j in range(2, 210) for x in (0, j - 1, j)], True, 3, []),
        ("strip", [0, 1, 2, 3], 5123, 5, [0, 1, 2, 2, 1, 3], True, 3, []),
        ("fan", [0, 1, 2, 3], 5123, 6, [0, 1, 2, 0, 2, 3], True, 3, []),
        ("degenerate", [0, 0, 1], 5123, 4, [0, 0, 1], True, 3, []),
        ("lines", [0, 1], 5123, 1, [0, 1], False, 1, []),
        ("disabled", [0, 1, 2], 5123, 4, [0, 1, 2], False, 3, ["--no-meshlet"]),
        ("disabled_strip", [0, 1, 2, 3], 5123, 5, [0, 1, 2, 3], False, 4, ["--no-meshlet"]),
        ("invalid", [0, 1, 255], 5123, 4, None, False, 3, []),
        ("invalid_disabled", [0, 1, 255], 5123, 4, None, False, 3, ["--no-meshlet"]),
        ("bad_count", [0, 1, 2, 3], 5123, 4, None, False, 3, []),
        ("line_loop", [0, 1, 2], 5123, 2, None, False, 0, []),
    ]
    env = dict(os.environ, OMP_NUM_THREADS="1")
    with tempfile.TemporaryDirectory(prefix="gltf-meshlet-") as directory:
        root = pathlib.Path(directory)
        for name, indices, component, mode, expected, meshlets, topology, flags in cases:
            src = root / (name + ".gltf")
            output = root / (name + "-out")
            write_gltf(src, vertices, indices, component, mode)
            run = subprocess.run([str(args.exe.resolve()), "--no-images", *flags, str(src), str(output)],
                                 capture_output=True, text=True, errors="replace", timeout=60, env=env)
            if expected is None:
                assert run.returncode != 0, f"{name}: invalid input succeeded"
                assert "Conversion failed" in run.stderr, f"{name}: {run.stderr}"
                if name.startswith("invalid"):
                    assert "index exceeds POSITION count" in run.stderr
                if name == "line_loop":
                    assert "unsupported primitive topology" in run.stderr
                print(f"{name}: rejected")
                continue
            assert run.returncode == 0, f"{name}: {run.stdout}\n{run.stderr}"
            geometries = list(output.rglob("*.geometry"))
            assert len(geometries) == 1, f"{name}: {geometries}"
            entries = pack_entries(geometries[0])
            verify_geometry(entries, expected, meshlets, topology)
            if name == "u8":
                assert len(entries["cluster_descriptors"]) > 16
            print(f"{name}: passed")

        # ---- Cluster DAG（contract 第 3/5/6 节）----
        grid_verts, grid_idx = grid_mesh(32)
        grid_src = root / "grid.gltf"
        write_gltf(grid_src, grid_verts, grid_idx, 5123, 4)

        def convert(out_name, flags):
            out = root / out_name
            run = subprocess.run([str(args.exe.resolve()), "--no-images", *flags,
                                  str(grid_src), str(out)],
                                 capture_output=True, text=True, errors="replace",
                                 timeout=180, env=env)
            assert run.returncode == 0, f"{out_name}: {run.stdout}\n{run.stderr}"
            geometries = list(out.rglob("*.geometry"))
            assert len(geometries) == 1, f"{out_name}: {geometries}"
            return pack_entries(geometries[0]), run.stdout + run.stderr

        def report(text):
            line = next((l for l in text.splitlines() if "[ClusterLOD]" in l), None)
            assert line, f"缺少 ClusterLOD 构建报告：{text[-400:]}"
            fields = dict(tok.split("=", 1) for tok in line.split() if "=" in tok)
            raw = fields.get("derr", "")
            fields["derr"] = [] if raw in ("", "-") else [float(v) for v in raw.split("/") if v]
            return fields

        # 默认（不启用 LOD）：单层 leaf-only DAG，v5 GPU-Native Standard 布局
        entries, _ = convert("grid-leafonly", ["--no-cluster-lod"])
        assert struct.unpack_from("<H", entries["GeometryHeader"], 0)[0] == 5
        head = verify_cluster_dag(entries, len(grid_verts), grid_idx)
        assert head["flags"] == 0
        assert head["max_depth"] == 0 and head["cluster_count"] == head["leaf_count"]
        leaf_grps = [struct.unpack_from("<4f4fiIII", entries["cluster_groups"], o)
                     for o in range(0, len(entries["cluster_groups"]), 48)]
        assert all((g[11] & 1) and g[4] == FLT_MAX for g in leaf_grps), "leaf-only 组必须全部 terminal"
        print("lod_leafonly: passed")

        # DGF 模式：1 Cluster = 1 个 128B DGF 块，cluster_header.format_version=3, flags bit0=1
        entries, _ = convert("grid-dgf-leafonly", ["--no-cluster-lod", "--dgf"])
        assert struct.unpack_from("<H", entries["GeometryHeader"], 0)[0] == 5
        dgf_head = verify_cluster_dag(entries, len(grid_verts), grid_idx)
        assert dgf_head["flags"] == 1 and dgf_head["max_cluster_triangles"] == 64, dgf_head
        assert "cluster_dgf_blocks" in entries and "cluster_triangles" not in entries
        print("dgf_leafonly: passed clusters=%s" % dgf_head["cluster_count"])

        # 量化退化保护：小三角形与大跨度几何共存时，DGF 精度不足必须逐几何回退 Standard。
        quantized_vertices = [
            (0.0, 0.0, 0.0), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0),
            (0.1, 0.1, 0.0), (0.10000001, 0.1, 0.0), (0.1, 0.10000001, 0.0),
        ]
        quantized_indices = [0, 1, 2, 3, 4, 5]
        quantized_src = root / "quantization-loss.gltf"
        write_gltf(quantized_src, quantized_vertices, quantized_indices, 5123, 4)
        quantized_out = root / "quantization-loss-out"
        run = subprocess.run([str(args.exe.resolve()), "--no-images", "--no-cluster-lod",
                              "--dgf", str(quantized_src), str(quantized_out)],
                             capture_output=True, text=True, errors="replace", timeout=120, env=env)
        assert run.returncode == 0, run.stdout + run.stderr
        quantized_geometries = list(quantized_out.rglob("*.geometry"))
        assert len(quantized_geometries) == 1, quantized_geometries
        quantized_entries = pack_entries(quantized_geometries[0])
        quantized_head = verify_cluster_dag(
            quantized_entries, len(quantized_vertices), quantized_indices)
        assert quantized_head["flags"] == 0, quantized_head
        assert "cluster_dgf_blocks" not in quantized_entries
        assert "cluster_triangles" in quantized_entries
        assert "falling back to Standard geometry" in run.stderr, run.stderr
        print("dgf_quantization_fallback: passed")

        # DGF + 多层 Cluster LOD：粗层也必须是 1:1 单块
        entries, out = convert("grid-dgf-lod", ["--cluster-lod", "--lod-max-depth=auto",
                                               "--lod-error=auto", "--lod-reduction=0.5", "--dgf"])
        dgf_lod_head = verify_cluster_dag(entries, len(grid_verts), grid_idx)
        assert dgf_lod_head["max_depth"] >= 1, dgf_lod_head
        if dgf_lod_head["flags"] == 1:
            assert "cluster_dgf_blocks" in entries and "cluster_triangles" not in entries
        else:
            assert dgf_lod_head["flags"] == 0, dgf_lod_head
            assert "falling back to Standard geometry" in out, out
        print("dgf_lod_build: passed levels=%s clusters=%s format=%s"
              % (report(out)["levels"], dgf_lod_head["cluster_count"],
                 "DGF" if dgf_lod_head["flags"] == 1 else "Standard fallback"))

        # 启用 LOD（自动深度 + 自动误差）：多层 DAG，且无离线裁剪
        entries, out = convert("grid-lod", ["--cluster-lod", "--lod-max-depth=auto",
                                           "--lod-error=auto", "--lod-reduction=0.5"])
        head = verify_cluster_dag(entries, len(grid_verts), grid_idx, check_bounds=True)
        stats = report(out)
        assert int(stats["levels"]) >= 2, stats
        assert stats["dropped"] == "0/0", stats
        assert head["max_depth"] >= 1 and head["cluster_count"] > head["leaf_count"], head
        assert stats["derr"], stats
        print("lod_build: passed levels=%s clusters=%s groups=%s derr=%s"
              % (stats["levels"], stats["clusters"], stats["groups"], stats["derr"]))

        # R1.4：最粗 cut 必须覆盖源表面（球是保守的，漏点是缺面的必要条件）；
        # 再用「去掉一个 cut cluster」验证这个检查确实能发现缺失，而不是恒真。
        cut_ids = coarsest_cut_clusters(entries)
        assert cut_ids, "最粗 cut 为空"
        # 导入时已从 glTF Y-up 转到模型 Z-up；覆盖检查必须与包围球同空间。
        grid_local = list(struct.iter_unpack("<3f", entries["POSITION"]))
        assert_cut_covers(entries, grid_local, cut_ids)
        # 敏感性：cut 之外的点必须被报出来，否则这个检查恒真
        saw_hole = False
        try:
            assert_cut_covers(entries, grid_local + [(1e6, 1e6, 1e6)], cut_ids)
        except CoverageHole:
            saw_hole = True
        assert saw_hole, "覆盖检查对远离 cut 的点不敏感（检查失效）"
        print("lod_coverage: passed cut_clusters=%s (缺失检测有效)" % len(cut_ids))

        # 显式 lod_error 低于首层跃变误差：离线裁剪生效，仍须产出合法 DAG
        trim = max(stats["derr"][0] * 0.5, 1e-6)
        entries, out = convert("grid-lod-trim", ["--cluster-lod", "--lod-max-depth=auto",
                                                  "--lod-error=%g" % trim])
        head = verify_cluster_dag(entries, len(grid_verts), grid_idx)
        stats_trim = report(out)
        assert int(stats_trim["dropped"].split("/")[0]) > 0, stats_trim
        assert int(stats_trim["clusters"]) < int(stats["clusters"]), (stats_trim, stats)
        print("lod_trim: passed dropped=%s" % stats_trim["dropped"])

        # 深度 0 = 仅叶：即使 --cluster-lod 打开也不构建粗层（三端一致的显式语义）
        entries, out = convert("grid-depth0", ["--cluster-lod", "--lod-max-depth=0"])
        head0 = verify_cluster_dag(entries, len(grid_verts), grid_idx)
        assert head0["max_depth"] == 0 and head0["cluster_count"] == head0["leaf_count"], head0
        print("lod_depth0_leafonly: passed")

        # 构建粗层却不给误差预算：必须失败，不回退到"默认自动"
        run = subprocess.run([str(args.exe.resolve()), "--no-images", "--cluster-lod",
                              "--lod-max-depth=4", str(grid_src), str(root / "grid-noerr")],
                             capture_output=True, text=True, errors="replace", timeout=60, env=env)
        assert run.returncode != 0 and "lod_error must be set when building coarser levels" in run.stderr, run.stderr
        print("lod_error_required: rejected")

        # 误差值非法（0 既不是预算也不是显式的 auto）
        run = subprocess.run([str(args.exe.resolve()), "--no-images", "--cluster-lod",
                              "--lod-max-depth=4", "--lod-error=0",
                              str(grid_src), str(root / "grid-err0")],
                             capture_output=True, text=True, errors="replace", timeout=60, env=env)
        assert run.returncode != 0 and "lod_error must be" in run.stderr, run.stderr
        print("lod_error_zero: rejected")

        # 深度上限：超过上限的层必须被整体撤销（R1 闭包），不得出现「假叶」
        entries, out = convert("grid-lod-depth1", ["--cluster-lod", "--lod-max-depth=1", "--lod-error=auto"])
        head1 = verify_cluster_dag(entries, len(grid_verts), grid_idx)
        stats1 = report(out)
        assert head1["max_depth"] <= 1, head1
        assert head1["cluster_count"] > head1["leaf_count"], head1
        assert stats1["dropped"] != "0/0", stats1
        # 混合深度最粗 cut 也必须覆盖源表面（裁剪后的 DAG 是真实的混合 cut）
        cut1 = coarsest_cut_clusters(entries)
        assert len(cut1) > 1, cut1
        assert_cut_covers(entries, grid_local, cut1)
        print("lod_depthcap: passed levels=%s max_depth=%s dropped=%s cut_clusters=%s"
              % (stats1["levels"], head1["max_depth"], stats1["dropped"], len(cut1)))

        # R1 反例：一侧近乎平坦、另一侧起伏的 96×96 网格（review §0.3 的原始参数）。
        # 修复前该配置会让某个生产组的粗输出只保留一部分（2/5），运行时用不完整粗层替代细层 ⇒ 缺面；
        # 现在构建期保证「要么全保留、要么全撤销」，转换必须成功且通过全部结构校验。
        ridge_verts, ridge_idx = grid_mesh(
            96, lambda x, y: (0.02 if x < 48 else 1.0) * math.sin(0.71 * x) * math.cos(0.91 * y))
        ridge_src = root / "ridge.gltf"
        write_gltf(ridge_src, ridge_verts, ridge_idx, 5123, 4)
        out = root / "ridge-lod"
        run = subprocess.run([str(args.exe.resolve()), "--no-images", "--cluster-lod",
                              "--lod-max-depth=auto", "--lod-error=0.00546071865",
                              "--lod-group-size=8", str(ridge_src), str(out)],
                             capture_output=True, text=True, errors="replace", timeout=240, env=env)
        assert run.returncode == 0, run.stdout + run.stderr
        rgeoms = list(out.rglob("*.geometry"))
        assert len(rgeoms) == 1, rgeoms
        rentries = pack_entries(rgeoms[0])
        rhead = verify_cluster_dag(rentries, len(ridge_verts), ridge_idx)
        assert rhead["cluster_count"] >= rhead["leaf_count"], rhead
        rstats = report(run.stdout + run.stderr)
        print("lod_replacement_closure: passed levels=%s clusters=%s groups=%s dropped=%s"
              % (rstats["levels"], rhead["cluster_count"], rhead["group_count"], rstats["dropped"]))

        # R2：开放边锁。32×32 网格的开放边界恰为 4*32 个顶点，必须全部锁死
        # （同位置的属性接缝重复顶点也会被锁，故取 >=；bopen 按位置去重仍是 4*32）
        entries, out = convert("grid-lod-lock", ["--cluster-lod", "--lod-max-depth=auto", "--lod-error=auto"])
        stats_lock = report(out)
        assert int(stats_lock["locked"]) >= 4 * 32, stats_lock["locked"]
        # R2 后续（§6.24）：边界链对拍必须真的跑过——开放边数 = 4*32，且至少覆盖到粗层组
        assert int(stats_lock["bopen"]) == 4 * 32, stats_lock["bopen"]
        assert int(stats_lock["bchain"]) >= 1, stats_lock["bchain"]
        assert int(stats_lock["bmiss"]) == 0, stats_lock["bmiss"]
        # 闭合网格没有开放边 ⇒ 锁数量为 0（用环面：真闭合、无退化三角形）
        torus_v, torus_i = torus_mesh()
        closed_src = root / "torus.gltf"
        write_gltf(closed_src, torus_v, torus_i, 5123, 4)
        closed_out = root / "torus-lod"
        run = subprocess.run([str(args.exe.resolve()), "--no-images", "--cluster-lod",
                              "--lod-max-depth=auto", "--lod-error=auto",
                              str(closed_src), str(closed_out)],
                             capture_output=True, text=True, errors="replace", timeout=120, env=env)
        assert run.returncode == 0, run.stdout + run.stderr
        closed_stats = report(run.stdout + run.stderr)
        assert int(closed_stats["locked"]) == 0
        assert int(closed_stats["deg"]) == 0, closed_stats
        # 闭合网格没有开放边 ⇒ 无可对拍，bchain 必须为 0（对拍不空转，也不假绿）
        assert int(closed_stats["bopen"]) == 0 and int(closed_stats["bchain"]) == 0, closed_stats
        assert int(closed_stats["bmiss"]) == 0, closed_stats
        print("lod_boundary_lock: passed open=%s closed=0 bchain=%s"
              % (stats_lock["locked"], stats_lock["bchain"]))

        # R2 加固（§6.24，按需开启）：--lod-boundary-lock=triangles 把含被锁边的三角形
        # 三个角点全部锁定 ⇒ 被锁边在每层都由构造成立。判据：同一输入下锁得更多、
        # 最粗层三角形数不减（不为它假装有压缩率），且 bmiss 仍为 0。
        run = subprocess.run([str(args.exe.resolve()), "--no-images", "--cluster-lod",
                              "--lod-max-depth=auto", "--lod-error=auto",
                              "--lod-boundary-lock=triangles", str(grid_src), str(root / "grid-lod-tri")],
                             capture_output=True, text=True, errors="replace", timeout=300, env=env)
        assert run.returncode == 0, run.stdout + run.stderr
        tri_stats = report(run.stdout + run.stderr)
        assert int(tri_stats["locked"]) > int(stats_lock["locked"]), (tri_stats["locked"], stats_lock["locked"])
        assert int(tri_stats["bopen"]) == int(stats_lock["bopen"]), tri_stats["bopen"]
        assert int(tri_stats["bmiss"]) == 0, tri_stats
        assert int(tri_stats["tri_lowest"]) >= int(stats_lock["tri_lowest"]), tri_stats
        print("lod_boundary_lock_triangles: passed locked=%s (edges=%s) tri_lowest=%s (edges=%s)"
              % (tri_stats["locked"], stats_lock["locked"],
                 tri_stats["tri_lowest"], stats_lock["tri_lowest"]))

        # R2 反例（§6.24 的真实根因）：带接缝的开放网格在导出后含**零面积三角形**
        # （同位置双顶点出现在同一个三角形里）——meshopt 会剔除它们，只被它引用的边随之消失。
        # 这类边不是边界，不能参与边链对拍；默认（error）模式下必须能转换成功。
        seam_v, seam_i = seam_grid_mesh(24)
        seam_src = root / "seam_grid.gltf"
        write_gltf(seam_src, seam_v, seam_i, 5123, 4)
        run = subprocess.run([str(args.exe.resolve()), "--no-images", "--cluster-lod",
                              "--lod-max-depth=auto", "--lod-error=auto", "--lod-reduction=0.5",
                              str(seam_src), str(root / "seam-lod")],
                             capture_output=True, text=True, errors="replace", timeout=240, env=env)
        assert run.returncode == 0, run.stdout + run.stderr
        seam_stats = report(run.stdout + run.stderr)
        assert int(seam_stats["deg"]) == 1, seam_stats
        assert int(seam_stats["bmiss"]) == 0, seam_stats        # 且它们不再被当成边界缺口
        assert int(seam_stats["bchain"]) >= 1, seam_stats       # 对拍确实跑过（不空转）
        print("lod_degenerate_seam: passed deg=%s bopen=%s bchain=%s"
              % (seam_stats["deg"], seam_stats["bopen"], seam_stats["bchain"]))

        # 参数越界必须整体失败
        run = subprocess.run([str(args.exe.resolve()), "--no-images", "--cluster-lod",
                              "--lod-reduction=0.9", str(grid_src), str(root / "grid-bad")],
                             capture_output=True, text=True, errors="replace", timeout=60, env=env)
        assert run.returncode != 0 and "lod_reduction must be in (0, 0.8)" in run.stderr, run.stderr
        print("lod_bad_reduction: rejected")

        run = subprocess.run([str(args.exe.resolve()), "--no-images", "--lod-boundary-lock=chained",
                              str(grid_src), str(root / "grid-bad-lock")],
                             capture_output=True, text=True, errors="replace", timeout=60, env=env)
        assert run.returncode != 0 and "expected --lod-boundary-lock=triangles|edges" in run.stderr, run.stderr
        print("lod_bad_boundary_lock: rejected")

        for name in ("short_view", "nonfinite"):
            src = root / (name + ".gltf")
            write_gltf(src, vertices, [0, 1, 2], 5123, 4)
            doc = json.loads(src.read_text(encoding="utf-8"))
            if name == "short_view":
                doc["bufferViews"][0]["byteLength"] -= 1
            else:
                data = bytearray(base64.b64decode(doc["buffers"][0]["uri"].split(",", 1)[1]))
                struct.pack_into("<I", data, 0, 0x7fc00000)
                doc["buffers"][0]["uri"] = "data:application/octet-stream;base64," + base64.b64encode(data).decode()
            src.write_text(json.dumps(doc), encoding="utf-8")
            run = subprocess.run([str(args.exe.resolve()), "--no-images", str(src), str(root / (name + "-out"))],
                                 capture_output=True, text=True, errors="replace", timeout=60, env=env)
            assert run.returncode != 0 and "Conversion failed" in run.stderr, f"{name}: {run.stderr}"
            print(f"{name}: rejected")


if __name__ == "__main__":
    main()
