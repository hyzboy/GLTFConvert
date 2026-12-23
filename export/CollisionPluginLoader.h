#pragma once

#include "collision/CollisionPluginApi.h"

namespace exporters
{
    // 运行时加载碰撞凸包分解插件(扫描可执行文件/Core DLL 同目录下的
    // GLTFConvertCollision*.dll，或 GLTFCONVERT_COLLISION_PLUGIN_DIR 指定目录)。
    // short_name 可为 nullptr(取第一个有效插件)或如 "vhacd"。
    // 返回的 provider 生命周期与进程相同；找不到返回 nullptr。
    const GLTFConvertCollisionProvider *GetCollisionPlugin(const char *short_name = nullptr);
}
