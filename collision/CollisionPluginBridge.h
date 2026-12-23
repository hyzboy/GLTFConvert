#pragma once

#include "CollisionPluginApi.h"

#if defined(_WIN32)
#ifdef GLTF_COLLISION_BRIDGE_EXPORTS
#define GLTF_COLLISION_BRIDGE_API __declspec(dllexport)
#else
#define GLTF_COLLISION_BRIDGE_API __declspec(dllimport)
#endif
#else
#define GLTF_COLLISION_BRIDGE_API __attribute__((visibility("default")))
#endif

extern "C" GLTF_COLLISION_BRIDGE_API int GLTFDecomposeCollision(
    const float *positions, uint32_t vertex_count,
    const uint32_t *indices, uint32_t triangle_count,
    const GLTFConvertConvexDecomposeParams *params,
    int (*consume)(const GLTFConvertConvexDecomposeResult *, void *), void *user);
