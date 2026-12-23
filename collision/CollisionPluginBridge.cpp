#include "CollisionPluginBridge.h"

#include <hgl/plugin/PlugInManager.h>
#include <hgl/filesystem/FileSystem.h>
#include <hgl/log/Log.h>
#include <cstdlib>

extern "C" GLTF_COLLISION_BRIDGE_API int GLTFDecomposeCollision(
    const float *positions, uint32_t vertex_count,
    const uint32_t *indices, uint32_t triangle_count,
    const GLTFConvertConvexDecomposeParams *params,
    int (*consume)(const GLTFConvertConvexDecomposeResult *, void *), void *user)
{
    if (!consume)
        return -1;

    hgl::PlugInManager manager(OS_TEXT("Collision"));
    hgl::PlugIn *plugin = nullptr;
    #if HGL_OS == HGL_OS_Windows
    const os_char *pluginDir = _wgetenv(L"GLTFCONVERT_COLLISION_PLUGIN_DIR");
    #else
    const os_char *pluginDir = std::getenv("GLTFCONVERT_COLLISION_PLUGIN_DIR");
    #endif
    if (pluginDir && *pluginDir)
    {
        const hgl::OSString filename = hgl::OSString(HGL_PLUGIN_FRONTNAME)
                                     + OS_TEXT("Collision.VHACD") + HGL_PLUGIN_EXTNAME;
        const hgl::OSString path = hgl::filesystem::JoinPathWithFilename(hgl::OSString(pluginDir), filename);
        plugin = manager.LoadPlugin(OS_TEXT("VHACD"), path);
    }
    if (!plugin)
        plugin = manager.LoadPlugin(OS_TEXT("VHACD"));

    const GLTFConvertCollisionProvider *provider = nullptr;
    if (!plugin || !plugin->GetInterface(GLTFCONV_COLLISION_ABI_VERSION, &provider)
        || !provider || provider->abi_version != GLTFCONV_COLLISION_ABI_VERSION
        || !provider->DecomposeConvex || !provider->FreeResult)
    {
        GLogError(u8"Collision VHACD plugin is unavailable or has an incompatible interface");
        return -1;
    }

    GLTFConvertConvexDecomposeResult result{};
    const int status = provider->DecomposeConvex(positions, vertex_count, indices, triangle_count, params, &result);
    const int copied = status == 0 ? consume(&result, user) : -1;
    provider->FreeResult(&result);
    return copied;
}
