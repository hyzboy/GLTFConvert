#!/usr/bin/env python3
"""Exercise glTF conversion and inspect the resulting Geometry MiniPack."""

import argparse
import base64
import collections
import json
import os
import pathlib
import struct
import subprocess
import tempfile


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
    _, primitive, vertices, stride, count, _, _ = struct.unpack("<HBIBIBB", entries["GeometryHeader"])
    assert primitive == topology
    if expected is not None:
        assert stride == 4 and count == len(expected)
        assert list(struct.unpack(f"<{count}I", entries["indices"])) == expected
    names = {"meshlets", "meshlet_vertices", "meshlet_triangles", "meshlet_bounds"}
    if not meshlets:
        assert not names.intersection(entries)
        return
    assert names.issubset(entries)
    desc, mapping, triangles, bounds = (entries[name] for name in
        ("meshlets", "meshlet_vertices", "meshlet_triangles", "meshlet_bounds"))
    assert len(desc) % 16 == 0 and len(bounds) == len(desc) // 16 * 48
    assert len(mapping) % 4 == 0 and len(triangles) % 3 == 0
    vertex_map = struct.unpack(f"<{len(mapping) // 4}I", mapping)
    reconstructed = []
    for offset in range(0, len(desc), 16):
        vo, to, vc, tc, _, _ = struct.unpack_from("<IIBBHI", desc, offset)
        assert 0 < vc <= 64 and 0 < tc <= 124
        assert vo + vc <= len(vertex_map) and (to + tc) * 3 <= len(triangles)
        assert all(v < vertices for v in vertex_map[vo:vo + vc])
        for t in range(to, to + tc):
            local = triangles[t * 3:t * 3 + 3]
            assert all(i < vc for i in local)
            reconstructed.append(tuple(vertex_map[vo + i] for i in local))
    expected_triangles = [tuple(expected[i:i + 3]) for i in range(0, len(expected), 3)]
    assert collections.Counter(reconstructed) == collections.Counter(expected_triangles)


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
                assert len(entries["meshlets"]) > 16
            print(f"{name}: passed")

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
