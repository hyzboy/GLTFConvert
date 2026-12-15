#!/usr/bin/env python3
"""Validate GLTFConvert extended asset chunks:
  .geometry  skin_meta/skin_joints/skin_weights, morph_meta/morph_target_*
  .skeleton  SkeletonHeader/SkeletonParents/SkeletonBindTRS/SkeletonInverseBind
  .anim      AnimationHeader/channel_*_meta/_times/_values
"""
import struct
import sys

MAGIC_SKEL = 0x4C454B53  # 'SKEL'
MAGIC_ANIM = 0x4D494E41  # 'ANIM'


def parse_minipack(path):
    data = open(path, "rb").read()
    if data[:8] != b"MiniPack":
        raise ValueError("not a MiniPack file")
    (info_size, version, count) = struct.unpack_from("<III", data, 8)
    pos = 20
    name_lens = list(data[pos:pos + count])
    pos += count
    names = []
    for l in name_lens:
        names.append(data[pos:pos + l].decode("ascii", "replace"))
        pos += l + 1
    offsets = struct.unpack_from("<%dI" % count, data, pos)
    pos += count * 4
    lengths = struct.unpack_from("<%dI" % count, data, pos)
    pos += count * 4
    data_start = 12 + info_size
    entries = {}
    for i, n in enumerate(names):
        entries[n] = data[data_start + offsets[i]: data_start + offsets[i] + lengths[i]]
    return entries


def check_geometry(entries, path):
    ok = True
    if "skin_meta" in entries:
        vc, jpv, wfmt = struct.unpack_from("<III", entries["skin_meta"], 0)
        if jpv != 4:
            print(f"[FAIL] {path}: skin_meta joints_per_vertex={jpv} != 4"); ok = False
        joints = struct.unpack_from("<%dH" % (vc * jpv), entries["skin_joints"], 0)
        weights = struct.unpack_from("<%df" % (vc * jpv), entries["skin_weights"], 0)
        bad = 0
        for v in range(vc):
            s = sum(weights[v * jpv:(v + 1) * jpv])
            if abs(s - 1.0) > 1e-3:
                bad += 1
        if bad:
            print(f"[FAIL] {path}: {bad} vertices with non-normalized skin weights"); ok = False
        else:
            print(f"[PASS] {path}: skin vc={vc} joints/weights normalized")
    if "morph_meta" in entries:
        buf = entries["morph_meta"]
        tcount, vc = struct.unpack_from("<II", buf, 0)
        off = 8
        for t in range(tcount):
            flags = buf[off]; off += 1
            pc, nc, tc, weight = struct.unpack_from("<IIIf", buf, off); off += 16
            if flags & 1 and pc != vc * 3:
                print(f"[FAIL] {path}: morph target {t} positions count {pc} != {vc*3}"); ok = False
            if flags & 2 and nc != vc * 3:
                print(f"[FAIL] {path}: morph target {t} normals count {nc} != {vc*3}"); ok = False
            if flags & 4 and tc == 0:
                print(f"[FAIL] {path}: morph target {t} tangent flag set but empty"); ok = False
        if ok:
            print(f"[PASS] {path}: morph targets={tcount} vc={vc}")
    return ok


def check_skeleton(entries, path):
    ok = True
    magic, ver, jc, root = struct.unpack_from("<IIII", entries["SkeletonHeader"], 0)
    if magic != MAGIC_SKEL or ver != 1 or jc == 0:
        print(f"[FAIL] {path}: bad SkeletonHeader magic/ver/joints"); return False
    parents = struct.unpack_from("<%di" % jc, entries["SkeletonParents"], 0)
    bind = struct.unpack_from("<%df" % (jc * 10), entries["SkeletonBindTRS"], 0)
    ibm = struct.unpack_from("<%df" % (jc * 16), entries["SkeletonInverseBind"], 0)
    for j in range(jc):
        x, y, z, w = bind[j * 10 + 3: j * 10 + 7]
        if abs(x * x + y * y + z * z + w * w - 1.0) > 1e-3:
            print(f"[FAIL] {path}: joint {j} bind quaternion not unit"); ok = False
        if parents[j] >= j or parents[j] < -1:
            print(f"[FAIL] {path}: joint {j} parent {parents[j]} invalid"); ok = False
    if ok:
        print(f"[PASS] {path}: joints={jc} parents/bind/ibm ok")
    return ok


def check_anim(entries, path):
    ok = True
    magic, ver, cc, _ = struct.unpack_from("<IIII", entries["AnimationHeader"], 0)
    if magic != MAGIC_ANIM or ver not in (1, 2):
        print(f"[FAIL] {path}: bad AnimationHeader magic/ver"); return False
    meta_size = 28 if ver >= 2 else 20
    for ci in range(cc):
        prefix = f"channel_{ci}"
        meta = entries[prefix + "_meta"]
        if len(meta) != meta_size:
            print(f"[FAIL] {path}: {prefix} meta size {len(meta)} != {meta_size}"); ok = False; continue
        if ver >= 2:
            node, path_id, interp, tc, vc, stride, targets = struct.unpack_from("<iIIIIII", meta, 0)
        else:
            node, path_id, interp, tc, vc = struct.unpack_from("<iIIII", meta, 0)
            stride = vc // tc if tc else 0
            targets = 0
        times = struct.unpack_from("<%df" % tc, entries[prefix + "_times"], 0)
        values = struct.unpack_from("<%df" % vc, entries[prefix + "_values"], 0)
        if any(times[i] > times[i + 1] for i in range(tc - 1)):
            print(f"[FAIL] {path}: {prefix} times not monotonic"); ok = False
        if tc > 0 and stride != vc // tc:
            print(f"[FAIL] {path}: {prefix} stride {stride} != values/times ({vc}/{tc})"); ok = False
        if path_id == 3 and ver >= 2 and targets > 0:
            expected = targets * (3 if interp == 2 else 1)
            if stride != expected:
                print(f"[FAIL] {path}: {prefix} weights stride {stride} != {expected}"); ok = False
            if tc * stride != vc:
                print(f"[FAIL] {path}: {prefix} weights value count {vc} != times*stride ({tc}*{stride})"); ok = False
    if ok:
        print(f"[PASS] {path}: anim channels={cc} ver={ver}")
    return ok


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    all_ok = True
    for path in argv[1:]:
        entries = parse_minipack(path)
        if "SkeletonHeader" in entries:
            all_ok = check_skeleton(entries, path) and all_ok
        elif "AnimationHeader" in entries:
            all_ok = check_anim(entries, path) and all_ok
        elif "GeometryHeader" in entries or "skin_meta" in entries or "morph_meta" in entries:
            all_ok = check_geometry(entries, path) and all_ok
        else:
            print(f"[SKIP] {path}: unrecognized pack entries")
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
