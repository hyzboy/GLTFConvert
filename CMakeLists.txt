cmake_minimum_required(VERSION 3.16)

project(GLTFConvert)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
string(REPLACE "/interface" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")

find_package(fastgltf QUIET)
find_package(nlohmann_json REQUIRED)
find_package(Vulkan REQUIRED)

set(GLTF_VULKAN_SDK_DIR "" CACHE PATH "Vulkan SDK root directory used by GLTFConvert")
if(NOT GLTF_VULKAN_SDK_DIR AND DEFINED ENV{VULKAN_SDK})
    set(GLTF_VULKAN_SDK_DIR "$ENV{VULKAN_SDK}")
endif()

set(GLTF_GLM_INCLUDE_DIR "")
foreach(_gltf_vulkan_sdk_include_dir Include include)
    if(EXISTS "${GLTF_VULKAN_SDK_DIR}/${_gltf_vulkan_sdk_include_dir}/glm/glm.hpp")
        set(GLTF_GLM_INCLUDE_DIR "${GLTF_VULKAN_SDK_DIR}/${_gltf_vulkan_sdk_include_dir}")
        break()
    endif()
endforeach()

if(NOT GLTF_GLM_INCLUDE_DIR)
    message(FATAL_ERROR
        "GLM was not found in the Vulkan SDK. "
        "Set VULKAN_SDK or GLTF_VULKAN_SDK_DIR to a valid Vulkan SDK root."
    )
endif()

message(STATUS "Using Vulkan SDK GLM: ${GLTF_GLM_INCLUDE_DIR}")

option(USE_STATIC_CRT "Use static C runtime (MSVC: /MT, others: -static-libgcc -static-libstdc++)" OFF)

find_path(MINIPACK_WRITER NAMES mini_pack_builder.h PATHS "${CMAKE_CURRENT_SOURCE_DIR}/../MiniPack")

if(TARGET minipack_writer)
    message(STATUS "Using existing minipack_writer target")
else()
    add_library(minipack_writer STATIC IMPORTED GLOBAL)
    set_target_properties(minipack_writer PROPERTIES
        IMPORTED_LOCATION_DEBUG         "${MINIPACK_WRITER}/Debug/minipack_writer.lib"
        IMPORTED_LOCATION_RELEASE       "${MINIPACK_WRITER}/Release/minipack_writer.lib"
        IMPORTED_LOCATION_RELWITHDEBINFO "${MINIPACK_WRITER}/RelWithDebInfo/minipack_writer.lib"
        IMPORTED_LOCATION_MINSIZEREL    "${MINIPACK_WRITER}/MinSizeRel/minipack_writer.lib"
        INTERFACE_INCLUDE_DIRECTORIES   "${MINIPACK_WRITER}"
    )
endif()

include_directories(${CMAKE_CURRENT_SOURCE_DIR})

# ── AMD DGF-SDK（3rdpty/DGF-SDK）──
# 只编译 DGFLib + DGFBaker；不 add_subdirectory(DGF-SDK) 以避免其 external/meshoptimizer
# 与 GLTFConvert 自用的 meshoptimizer target 重名，也不构建 samples/DGFTester。
set(ULRE_DGF_SDK_DIR "" CACHE PATH "DGF-SDK root directory used by GLTFConvert")
if(NOT ULRE_DGF_SDK_DIR)
    if(ULRE_3RDPTY_ROOT_PATH AND EXISTS "${ULRE_3RDPTY_ROOT_PATH}/DGF-SDK/DGFLib/DGF.cpp")
        set(ULRE_DGF_SDK_DIR "${ULRE_3RDPTY_ROOT_PATH}/DGF-SDK")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../../3rdpty/DGF-SDK/DGFLib/DGF.cpp")
        set(ULRE_DGF_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../3rdpty/DGF-SDK")
    endif()
endif()
if(NOT EXISTS "${ULRE_DGF_SDK_DIR}/DGFLib/DGF.cpp")
    message(FATAL_ERROR "DGF-SDK not found at ULRE_DGF_SDK_DIR='${ULRE_DGF_SDK_DIR}'. Set -DULRE_DGF_SDK_DIR=... to the 3rdpty/DGF-SDK checkout.")
endif()
message(STATUS "Using DGF-SDK: ${ULRE_DGF_SDK_DIR}")

add_library(DGFLib STATIC
    "${ULRE_DGF_SDK_DIR}/DGFLib/DGF.h"
    "${ULRE_DGF_SDK_DIR}/DGFLib/DGF.cpp"
)
target_include_directories(DGFLib PUBLIC "${ULRE_DGF_SDK_DIR}/DGFLib")
set_target_properties(DGFLib PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

add_library(DGFBaker STATIC
    "${ULRE_DGF_SDK_DIR}/DGFBaker/include/DGFBaker.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/include/DGFS.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/Utils.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/ClusterBuilder.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/ClusterBuilder.cpp"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/Cluster.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/Quantization.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/Quantization.cpp"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/QuantizationTest.cpp"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/HPG24BlockPacker.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/HPG24BlockPacker.cpp"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/DebugOutput.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/DebugOutput.cpp"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/AdjacencyGraph.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/StripGeneration.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/StripGeneration.cpp"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/MaterialCompression.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/DGFBaker.cpp"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/SAHBlockPacker.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/SAHBlockPacker.cpp"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/SIMD.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/Threading.h"
    "${ULRE_DGF_SDK_DIR}/DGFBaker/source/DGFS.cpp"
)
target_include_directories(DGFBaker PUBLIC
    "${ULRE_DGF_SDK_DIR}/DGFBaker/include"
    "${ULRE_DGF_SDK_DIR}/DGFLib"
)
target_link_libraries(DGFBaker PUBLIC DGFLib)
set_target_properties(DGFBaker PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

set(MESHOPT_BUILD_DEMO OFF CACHE BOOL "" FORCE)
set(MESHOPT_BUILD_GLTFPACK OFF CACHE BOOL "" FORCE)
set(MESHOPT_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(meshoptimizer)

set(MATH_FILES  math/AABB.h
                math/BoundingVolumes.h
                math/BoundingVolumes.cpp
                math/BoundingSphere.h
                math/BoundingSphere.cpp
                math/TRS.h
                math/TRS.cpp
                math/NodeTransform.h
                math/OBB.cpp
                math/OBB.h)
SOURCE_GROUP("Math" FILES ${MATH_FILES})

set(COMMON_FILES    common/IndexType.h
                    common/VertexAttrib.h
                    common/VkFormat.cpp
                    common/VkFormat.h
                    common/PrimitiveType.h
                    common/GeometryAttribute.h
                    common/FastGLTFConversions.h
                    common/FastGLTFConversions.cpp
                    common/VertexCompression.h)
SOURCE_GROUP("Common" FILES ${COMMON_FILES})

set(GLTF_FILES
    gltf/GLTFGeometry.h
    gltf/GLTFPrimitive.h
    gltf/GLTFMaterial.h
    gltf/GLTFMesh.h
    gltf/GLTFNode.h
    gltf/GLTFScene.h
    gltf/GLTFModel.h
    gltf/GLTFImage.h
    gltf/GLTFTexture.h
    gltf/GLTFSampler.h
    gltf/ToNodeTransform.h
    gltf/ToNodeTransform.cpp
    gltf/ConvertSettings.h
)
SOURCE_GROUP("gltf" FILES ${GLTF_FILES})

set(GLTF_IMPORT_FILES
    gltf/import/GLTFImportMaterials.cpp
    gltf/import/GLTFImportPrimitives.cpp
    gltf/import/GLTFImportMeshes.cpp
    gltf/import/GLTFImportNodes.cpp
    gltf/import/GLTFImportScenes.cpp
    gltf/import/GLTFImportImages.cpp
    gltf/import/GLTFImportTextures.cpp
    gltf/import/GLTFImportSamplers.cpp
    gltf/import/GLTFOrientationPrimitives.cpp
    gltf/import/GLTFExtensions.cpp
    gltf/import/GLTFExtensions.h
    gltf/import/GLTFImporter.cpp
    gltf/import/GLTFImportSkinAnim.cpp
    gltf/import/GLTFImportSimpleCollision.cpp
    gltf/import/GLTFImporter.h
    gltf/import/GLTF2Pure.cpp
    gltf/import/SamplerMapping.cpp
    gltf/import/SamplerMapping.h
)
SOURCE_GROUP("gltf\\import" FILES ${GLTF_IMPORT_FILES})



set(CONVERT_FILES
    gltf/convert/UniqueGeometryMapping.h
    gltf/convert/CopyMaterials.cpp
    gltf/convert/CopyScenes.cpp
    gltf/convert/CopyNodes.cpp
    gltf/convert/GeometryMapping.cpp
    gltf/convert/CreateGeometry.cpp
    gltf/convert/BuildPrimitives.cpp
    gltf/convert/BuildMeshes.cpp
    gltf/convert/ComputeMeshBounds.cpp
)
SOURCE_GROUP("gltf\\convert" FILES ${CONVERT_FILES})

set(PURE_GEOM_FILES
    pure/BoundsIndex.h
    pure/GeometryIndicesMeta.h
    pure/Geometry.h
    pure/Meshlet.h
    pure/Material.h
    pure/PBRMaterial.h
    pure/PBRMaterial.cpp
    pure/Mesh.h
    pure/Node.h
    pure/Primitive.h
    pure/Scene.h
    pure/Model.h
    pure/Image.h
    pure/Texture.h
    pure/Sampler.h
)
SOURCE_GROUP("pure" FILES ${PURE_GEOM_FILES})

set(MODEL_EXPORT_INTERNAL_FILES
    export/ModelExportNames.h
    export/ModelExportNames.cpp
    export/ModelExportNodes.h
    export/ModelExportNodes.cpp
    export/ModelExportMaterials.h
    export/ModelExportMaterials.cpp
    export/ModelExportPrimitives.h
    export/ModelExportPrimitives.cpp
    export/ModelExportGeometries.h
    export/ModelExportGeometries.cpp
    export/ModelExportComputeBounds.h
    export/ModelExportComputeBounds.cpp
    export/ModelExportCollect.h
    export/ModelExportCollect.cpp
    export/ModelExportTransforms.h
    export/ModelExportTransforms.cpp
    export/ModelExportBounds.h
    export/ModelExportBounds.cpp
    export/ModelExportLists.h
    export/ModelExportLists.cpp
    export/ModelExportCollectTextures.h
    export/ModelExportCollectTextures.cpp
)
SOURCE_GROUP("export\\ModelBuildInternalsFine" FILES ${MODEL_EXPORT_INTERNAL_FILES})

set(EXPORT_FILES
    export/BoundingVolumesJson.h
    export/BoundingVolumesJson.cpp
    export/ExportGeometry.cpp
    export/ExportGeometries.cpp
    export/ExportProxies.cpp
    export/ExportProxies.h
    export/ExportCollision.cpp
    export/ExportCollision.h
    collision/CollisionPluginBridge.h
    export/ExportSkinAnim.cpp
    export/ExportSkinAnim.h
    export/ExportPureModel.cpp
    export/ExportImages.cpp
    export/ExportImages.h
    export/ModelExportBuild.cpp
    export/ModelExportToml.cpp
    export/NativeMaterialExport.cpp
    export/NativeMaterialExport.h
    export/MeshExporter.cpp
    export/MeshExporter.h
    export/ExportFileNames.h
    export/ExportFileNames.cpp
    export/ImageMime.cpp
    export/ImageMime.h
    export/ImageUsage.cpp
    export/ImageUsage.h
    export/SanitizeName.cpp
    export/SanitizeName.h
    export/SamplerStrings.cpp
    export/SamplerStrings.h
    export/ModelExportData.h
    ${MODEL_EXPORT_INTERNAL_FILES}
)
SOURCE_GROUP("export" FILES ${EXPORT_FILES})

set(LOD_FILES
    pure/ClusterLod.h
    lod/clusterlod.h
    lod/ClusterLodImpl.cpp
    lod/ClusterLodBuild.h
    lod/ClusterLodBuild.cpp
    lod/ClusterLodValidate.h
    lod/ClusterLodValidate.cpp
    lod/ClusterLodOracle.h
    lod/ClusterLodOracle.cpp
    dgf/DgfClusterCodec.h
    dgf/DgfClusterCodec.cpp
)
SOURCE_GROUP("lod" FILES ${LOD_FILES})

set(CORE_FILES
    ${MATH_FILES}
    ${COMMON_FILES}
    ${PURE_GEOM_FILES}
    ${EXPORT_FILES}
    ${GLTF_FILES}
    ${GLTF_IMPORT_FILES}
    ${CONVERT_FILES}
    ${LOD_FILES}
    TexConv.h
    TexConv.cpp
    include/GLTFConvertCore.h
    core/GLTFConvertCore.cpp
)

add_library(GLTFConvertCore SHARED ${CORE_FILES})
add_library(PureModel ALIAS GLTFConvertCore)
set_target_properties(GLTFConvertCore PROPERTIES CXX_SCAN_FOR_MODULES OFF)

target_compile_definitions(GLTFConvertCore PRIVATE
    GLTFCONVERT_EXPORTS
    GLM_FORCE_DEFAULT_ALIGNED_GENTYPES
    GLM_FORCE_INTRINSICS
    NOMINMAX
)

if(ULRE_GLTF_CONFIG_FILE)
    file(TO_CMAKE_PATH "${ULRE_GLTF_CONFIG_FILE}" _gltf_config_file)
    message(STATUS "GLTFConvert runtime configuration: ${_gltf_config_file}")
    target_compile_definitions(GLTFConvertCore PRIVATE
        "GLTF_CONFIG_FILE=\"${_gltf_config_file}\""
    )
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../TexConv/external/stb/stb_image.h")
    target_include_directories(GLTFConvertCore PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../TexConv/external/stb")
endif()

target_include_directories(GLTFConvertCore PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/meshoptimizer/src"
    "${GLTF_GLM_INCLUDE_DIR}"
    "$<TARGET_PROPERTY:CMCore,INTERFACE_INCLUDE_DIRECTORIES>"
)

if (MINIPACK_WRITER)
    message(STATUS "Found mini_pack_writer.h: ${MINIPACK_WRITER}")
    target_include_directories(GLTFConvertCore PRIVATE "${MINIPACK_WRITER}")
else()
    message(FATAL_ERROR "mini_pack_writer.h not found. Please ensure the MiniPack library is available.")
endif()

target_link_libraries(GLTFConvertCore PRIVATE
    fastgltf::fastgltf
    nlohmann_json::nlohmann_json
    meshoptimizer
    minipack_writer
    DGFBaker
    GLTFConvertCollisionBridge
)

# CMCore may use a different CRT from fastgltf. Keep its ownership inside this
# bridge and exchange only borrowed C data with the converter and plugin.
add_library(GLTFConvertCollisionBridge SHARED collision/CollisionPluginBridge.cpp)
target_include_directories(GLTFConvertCollisionBridge PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(GLTFConvertCollisionBridge PRIVATE GLTF_COLLISION_BRIDGE_EXPORTS NOMINMAX)
target_link_libraries(GLTFConvertCollisionBridge PRIVATE CMCore)
if(MSVC AND USE_STATIC_CRT)
    set_property(TARGET GLTFConvertCollisionBridge PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# ── CMCore Collision plugin ──
set(COLLISION_PLUGIN_VHACD_TARGET GLTFConvertCollisionVHACD)
add_library(GLTFConvertCollisionVHACD SHARED
    collision/CollisionPluginApi.h
    collision/vhacd/VHACDPlugin.cpp
)
target_include_directories(GLTFConvertCollisionVHACD PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/collision"
)
target_compile_definitions(GLTFConvertCollisionVHACD PRIVATE NOMINMAX)
set_target_properties(GLTFConvertCollisionVHACD PROPERTIES
    OUTPUT_NAME "CMP.Collision.VHACD"
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    FOLDER "${GLTFCONVERT_FOLDER}"
)
target_link_libraries(GLTFConvertCollisionVHACD PRIVATE CMCoreType)
if (MSVC)
    set_property(TARGET GLTFConvertCollisionVHACD PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

add_executable(GLTFConvert
    cli/main.cpp
)
add_dependencies(GLTFConvert GLTFConvertCollisionVHACD)
add_custom_command(TARGET GLTFConvert POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:GLTFConvertCollisionVHACD>"
            "$<TARGET_FILE_DIR:GLTFConvert>/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:GLTFConvertCollisionBridge>"
            "$<TARGET_FILE_DIR:GLTFConvert>/"
    COMMENT "Deploy collision decomposer plugin next to GLTFConvert"
)

target_compile_definitions(GLTFConvert PRIVATE
    NOMINMAX
)

target_include_directories(GLTFConvert PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}"   # pure/ClusterLod.h：LOD 深度/误差哨兵值的唯一来源
)

target_link_libraries(GLTFConvert PRIVATE
    GLTFConvertCore
)

# ── Cluster DAG 手工用例单元测试（阶段 B 的 B8/B9，见 check/test_clusterlod.cpp）──
# oracle 与 validator 只依赖 pure/*.h + STL，因此直接编译这两个 TU，
# 不链接 GLTFConvertCore（避免为测试导出 lod:: 符号）。
add_executable(GLTFConvertClusterLodTest EXCLUDE_FROM_ALL
    check/test_clusterlod.cpp
    lod/ClusterLodOracle.cpp
    lod/ClusterLodValidate.cpp
)
target_compile_definitions(GLTFConvertClusterLodTest PRIVATE NOMINMAX)
target_include_directories(GLTFConvertClusterLodTest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(GLTFConvertClusterLodTest PRIVATE cxx_std_17)
set_target_properties(GLTFConvertClusterLodTest PROPERTIES FOLDER "CM/Tools/Model")

add_custom_target(GLTFConvertClusterLodCheck
    COMMAND "$<TARGET_FILE:GLTFConvertClusterLodTest>"
    DEPENDS GLTFConvertClusterLodTest
    COMMENT "运行 Cluster DAG 手工用例单元测试（cut 语义 + §6 校验规则）"
    VERBATIM)
set_target_properties(GLTFConvertClusterLodCheck PROPERTIES FOLDER "CM/Tools/Model")

# ── 变换链检查（节点局部变换 + Y-up→Z-up，见 check/verify_transform_chain.py）──
# 脚本本身是独立的（只用 Python stdlib + 一个 GLTFConvert.exe），下面只是两种接入方式：
#
#   1) 自定义目标（推荐；VS 解决方案里可见，无需 ctest）：
#        cmake --build build --config Debug --target GLTFConvertTransformCheck
#      注：**不要**依赖根级 ctest —— ULRE 根没有调用 enable_testing()，根目录的
#      `ctest` 看不到任何测试（既有状态，src/ecs 下的 add_test 同样如此）。
#   2) ctest（需打开选项，且要在本目录跑）：
#        cmake -DGLTF_BUILD_TRANSFORM_CHECK=ON ...
#        ctest --test-dir build/src/Tools/GLTFConvert -C Debug -R GLTFConvertTransformChain
find_package(Python3 COMPONENTS Interpreter QUIET)

if(Python3_Interpreter_FOUND)
    add_custom_target(GLTFConvertCollisionPluginCheck
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/check/verify_collision_plugin.py"
                --bridge "$<TARGET_FILE:GLTFConvertCollisionBridge>"
                --plugin-dir "$<TARGET_FILE_DIR:GLTFConvertCollisionVHACD>"
                --core "$<TARGET_FILE:GLTFConvertCore>"
        DEPENDS GLTFConvertCore GLTFConvertCollisionBridge GLTFConvertCollisionVHACD
        VERBATIM)
    add_custom_target(GLTFConvertMeshletCheck
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/check/verify_meshlets.py"
                --exe "$<TARGET_FILE:GLTFConvert>"
        DEPENDS GLTFConvert
        VERBATIM)
    set_target_properties(GLTFConvertMeshletCheck PROPERTIES FOLDER "${GLTFCONVERT_FOLDER}")

    add_custom_target(GLTFConvertTransformCheck
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/check/verify_transform_chain.py"
                --exe "$<TARGET_FILE:GLTFConvert>" --quick
        DEPENDS GLTFConvert
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        COMMENT "检查节点局部变换与 Y-up→Z-up 转换（M' = R·M_raw·R⁻¹）"
        VERBATIM)
    set_target_properties(GLTFConvertTransformCheck PROPERTIES FOLDER "${GLTFCONVERT_FOLDER}")

    option(GLTF_BUILD_TRANSFORM_CHECK "Register check/verify_transform_chain.py as a ctest test" OFF)
    if(GLTF_BUILD_TRANSFORM_CHECK)
        enable_testing()
        add_test(NAME GLTFConvertTransformChain
                 COMMAND ${Python3_EXECUTABLE}
                         "${CMAKE_CURRENT_SOURCE_DIR}/check/verify_transform_chain.py"
                         --exe "$<TARGET_FILE:GLTFConvert>" --quick)
        set_tests_properties(GLTFConvertTransformChain PROPERTIES LABELS "gltf;transform")
        message(STATUS "GLTFConvert transform-chain check registered (ctest -R GLTFConvertTransformChain)")
    endif()
else()
    message(STATUS "Python3 未找到：跳过 GLTFConvertTransformCheck 目标（仍可直接用 python 运行该脚本）")
endif()

# FBX SDK support and FBXConvert target removed per project configuration.
# To re-enable FBX support, restore the original detection and target creation logic.

if (MSVC)
    # vcpkg 的 fastgltf/Qt 按动态 CRT 构建；若本模块跟随全局 USE_STATIC_CRT=ON 使用 /MT，
    # 库分配的对象会由另一套堆释放（mismatched-free，崩溃于 'Loading model'）。
    # 本工具树不参与引擎静态 CRT 发布，统一固定为动态 CRT，与 vcpkg 三元组保持一致。
    if(USE_STATIC_CRT)
        message(STATUS "GLTFConvert: overriding USE_STATIC_CRT=ON with dynamic CRT (/MD) to match vcpkg fastgltf")
    endif()
    set(GLTF_DYNAMIC_CRT "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    set_property(TARGET GLTFConvertCore PROPERTY MSVC_RUNTIME_LIBRARY "${GLTF_DYNAMIC_CRT}")
    set_property(TARGET GLTFConvert PROPERTY MSVC_RUNTIME_LIBRARY "${GLTF_DYNAMIC_CRT}")
    set_property(TARGET GLTFConvertClusterLodTest PROPERTY MSVC_RUNTIME_LIBRARY "${GLTF_DYNAMIC_CRT}")
    set_property(TARGET meshoptimizer PROPERTY MSVC_RUNTIME_LIBRARY "${GLTF_DYNAMIC_CRT}")
    set_property(TARGET DGFLib PROPERTY MSVC_RUNTIME_LIBRARY "${GLTF_DYNAMIC_CRT}")
    set_property(TARGET DGFBaker PROPERTY MSVC_RUNTIME_LIBRARY "${GLTF_DYNAMIC_CRT}")
    if(TARGET minipack_writer)
        set_property(TARGET minipack_writer PROPERTY MSVC_RUNTIME_LIBRARY "${GLTF_DYNAMIC_CRT}")
    endif()
endif()

add_subdirectory(gui)

set(GLTFCONVERT_FOLDER "CM/Tools/Model")
foreach(_t GLTFConvertCore GLTFConvert GLTFConvertQt)
    if(TARGET ${_t})
        set_target_properties(${_t} PROPERTIES FOLDER "${GLTFCONVERT_FOLDER}")
    endif()
endforeach()

target_compile_options(GLTFConvertCore PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/arch:AVX2 /fp:fast /openmp:llvm>
    $<$<AND:$<CXX_COMPILER_ID:MSVC>,$<CONFIG:Debug>>:/Zi /Od /RTC1>
    $<$<AND:$<CXX_COMPILER_ID:MSVC>,$<CONFIG:Release>>:/O2 /Oi /Ot>
    $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>>:-mavx2 -O3 -ffast-math -fopenmp>
)

target_compile_options(GLTFConvert PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/arch:AVX2 /fp:fast /openmp:llvm>
    $<$<AND:$<CXX_COMPILER_ID:MSVC>,$<CONFIG:Debug>>:/Zi /Od /RTC1>
    $<$<AND:$<CXX_COMPILER_ID:MSVC>,$<CONFIG:Release>>:/O2 /Oi /Ot>
    $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>>:-mavx2 -O3 -ffast-math -fopenmp>
)

if (CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    if(USE_STATIC_CRT)
        message(STATUS "Requesting static libgcc/libstdc++ on non-MSVC toolchains")
        set(CMAKE_EXE_LINKER_FLAGS    "${CMAKE_EXE_LINKER_FLAGS} -static-libgcc -static-libstdc++")
        set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -static-libgcc -static-libstdc++")
        set(CMAKE_MODULE_LINKER_FLAGS "${CMAKE_MODULE_LINKER_FLAGS} -static-libgcc -static-libstdc++")
    else()
        message(STATUS "Using dynamic runtime on non-MSVC toolchains")
    endif()
endif()

if (Vulkan_FOUND)
    if (DEFINED Vulkan_INCLUDE_DIRS)
        include_directories(${Vulkan_INCLUDE_DIRS})
    elseif (TARGET Vulkan::Vulkan)
        get_target_property(_vulkan_includes Vulkan::Vulkan INTERFACE_INCLUDE_DIRECTORIES)
        if(_vulkan_includes)
            include_directories(${_vulkan_includes})
        endif()
    endif()
endif()
