"""Exercise the CMCore collision plugin bridge in fresh processes."""

import argparse
import ctypes
import os
from pathlib import Path
import subprocess
import sys
import tempfile


class Params(ctypes.Structure):
    _fields_ = [(name, ctypes.c_uint32) for name in
                ("max_hulls", "resolution", "max_vertices", "reserved")]


class Hull(ctypes.Structure):
    _pack_ = 1
    _fields_ = [("vertices", ctypes.POINTER(ctypes.c_float)),
                ("vertex_count", ctypes.c_uint32),
                ("indices", ctypes.POINTER(ctypes.c_uint32)),
                ("index_count", ctypes.c_uint32),
                ("center", ctypes.c_float * 3)]


class Result(ctypes.Structure):
    _pack_ = 1
    _fields_ = [("hulls", ctypes.POINTER(Hull)), ("count", ctypes.c_uint32)]


CALLBACK = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.POINTER(Result), ctypes.c_void_p)
GET_INTERFACE = ctypes.CFUNCTYPE(ctypes.c_bool, ctypes.c_uint32, ctypes.c_void_p)


class PluginInterface(ctypes.Structure):
    _fields_ = [("close", ctypes.c_void_p), ("version", ctypes.c_void_p),
                ("intro", ctypes.c_void_p), ("get_interface", GET_INTERFACE),
                ("capability", ctypes.c_void_p)]


def child(bridge, plugin_dir, missing):
    if os.name == "nt":
        dll_dir = os.add_dll_directory(str(bridge.parent))
    library = ctypes.CDLL(str(bridge))
    decompose = library.GLTFDecomposeCollision
    decompose.argtypes = [ctypes.POINTER(ctypes.c_float), ctypes.c_uint32,
                          ctypes.POINTER(ctypes.c_uint32), ctypes.c_uint32,
                          ctypes.POINTER(Params), CALLBACK, ctypes.c_void_p]
    decompose.restype = ctypes.c_int
    vertices = (ctypes.c_float * 24)(
        -1, -1, -1, 1, -1, -1, 1, 1, -1, -1, 1, -1,
        -1, -1, 1, 1, -1, 1, 1, 1, 1, -1, 1, 1)
    indices = (ctypes.c_uint32 * 36)(
        0, 1, 2, 0, 2, 3, 4, 6, 5, 4, 7, 6,
        0, 4, 5, 0, 5, 1, 2, 6, 7, 2, 7, 3,
        0, 3, 7, 0, 7, 4, 1, 5, 6, 1, 6, 2)
    calls = []

    @CALLBACK
    def consume(result, _):
        if not result or not result.contents.count:
            return -1
        hull = result.contents.hulls[0]
        if not hull.vertices or not hull.indices or not hull.vertex_count or hull.index_count % 3:
            return -1
        calls.append(result.contents.count)
        return 0

    for max_hulls in (1, 16):
        params = Params(max_hulls, 100000 if max_hulls == 1 else 200000, 64, 0)
        status = decompose(vertices, 8, indices, 12, ctypes.byref(params), consume, None)
        if missing:
            assert status != 0 and not calls, "missing plugin was accepted"
        else:
            assert status == 0 and calls[-1] > 0, "plugin decomposition failed"
    if not missing:
        plugin_name = ("CMP.Collision.VHACD.dll" if os.name == "nt" else
                       "libCMP.Collision.VHACD.dylib" if sys.platform == "darwin" else
                       "libCMP.Collision.VHACD.so")
        plugin = ctypes.CDLL(str(plugin_dir / plugin_name))
        plugin.InitPlugIn.restype = ctypes.POINTER(PluginInterface)
        interface = plugin.InitPlugIn().contents
        provider = ctypes.c_void_p()
        assert not interface.get_interface(0, ctypes.byref(provider))
        assert not interface.get_interface(2, ctypes.byref(provider))
        assert interface.get_interface(1, ctypes.byref(provider)) and provider.value
    if os.name == "nt":
        dll_dir.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bridge", required=True, type=Path)
    parser.add_argument("--plugin-dir", required=True, type=Path)
    parser.add_argument("--core", type=Path)
    parser.add_argument("--child", choices=("present", "missing"))
    args = parser.parse_args()
    bridge = args.bridge.resolve()
    if args.child:
        child(bridge, args.plugin_dir.resolve(), args.child == "missing")
        return
    with tempfile.TemporaryDirectory() as work:
        for mode in ("present", "missing"):
            env = os.environ.copy()
            env["GLTFCONVERT_COLLISION_PLUGIN_DIR"] = str(args.plugin_dir.resolve() if mode == "present" else work)
            subprocess.run([sys.executable, str(Path(__file__).resolve()), "--bridge", str(bridge),
                            "--plugin-dir", str(args.plugin_dir.resolve()), "--child", mode],
                           cwd=work, env=env, check=True, timeout=120)
    if args.core:
        core = args.core.resolve()
        if os.name == "nt":
            dll_dir = os.add_dll_directory(str(core.parent))
        library = ctypes.CDLL(str(core))
        for symbol in ("GLTFConvert_InitDefaultOptions", "GLTFConvert_GetTexConvInfo",
                       "GLTFConvert_Process"):
            getattr(library, symbol)
        if os.name == "nt":
            dll_dir.close()
    print("Collision plugin checks passed")


if __name__ == "__main__":
    main()
