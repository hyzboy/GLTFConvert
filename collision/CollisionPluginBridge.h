#pragma once

#include "CollisionPluginApi.h"
#include <hgl/platform/Export.h>

#ifdef GLTF_COLLISION_BRIDGE_EXPORTS
    #define GLTF_COLLISION_BRIDGE_API HGL_API_EXPORT
#else
    #define GLTF_COLLISION_BRIDGE_API HGL_API_IMPORT
#endif

extern "C" GLTF_COLLISION_BRIDGE_API int GLTFDecomposeCollision(
    const float *positions, uint32_t vertex_count,
    const uint32_t *indices, uint32_t triangle_count,
    const GLTFConvertConvexDecomposeParams *params,
    int (*consume)(const GLTFConvertConvexDecomposeResult *, void *), void *user);
