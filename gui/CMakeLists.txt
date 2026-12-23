# GLTFConvertQt —— Qt6 Widgets GUI 外壳。
# 依赖 GLTFConvertCore (C API 动态库); Qt 经 vcpkg toolchain 解析。
# 找不到 Qt 时优雅跳过, 不影响 CLI 构建。

option(GLTFCONVERT_BUILD_GUI "构建 GLTFConvert Qt GUI 外壳" ON)

if(NOT GLTFCONVERT_BUILD_GUI)
    return()
endif()

find_package(Qt6 6.5 COMPONENTS Core Gui Widgets QUIET)

if(NOT Qt6_FOUND)
    message(STATUS "GLTFConvert: Qt6 not found -> GLTFConvertQt skipped (vcpkg install qtbase:x64-windows to enable)")
    return()
endif()

set(CMAKE_AUTOMOC ON)

add_executable(GLTFConvertQt WIN32
    src/main.cpp
    src/MainWindow.h
    src/MainWindow.cpp
    src/ConvertWorker.h
    src/ConvertWorker.cpp
)

target_include_directories(GLTFConvertQt PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/..   # pure/ClusterLod.h：GUI 与 CLI/核心共用同一组 LOD 哨兵值
)

target_compile_definitions(GLTFConvertQt PRIVATE
    QT_NO_KEYWORDS
    NOMINMAX
)

target_link_libraries(GLTFConvertQt
    PRIVATE
        GLTFConvertCore
        Qt6::Core Qt6::Gui Qt6::Widgets
)

if(TARGET GLTFConvertCollisionVHACD)
    add_dependencies(GLTFConvertQt GLTFConvertCollisionVHACD)
    add_custom_command(TARGET GLTFConvertQt POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:GLTFConvertCollisionVHACD>"
                "$<TARGET_FILE_DIR:GLTFConvertQt>/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:GLTFConvertCollisionBridge>"
                "$<TARGET_FILE_DIR:GLTFConvertQt>/"
        COMMENT "Deploy collision decomposer plugin next to GLTFConvertQt"
    )
endif()

set_target_properties(GLTFConvertQt PROPERTIES
    VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:GLTFConvertQt>"
)

if (MSVC)
    # 与 GLTFConvertCore 及 vcpkg x64-windows 的动态 CRT 保持一致（原值 MultiThreadedDLL..Debug 不是合法取值，会让 configure 失败）。
    # 注意：vcpkg 的 Qt6 只提供 Release(/MD) 运行库，GUI 建议用 RelWithDebInfo/Release 配置构建。
    set_property(TARGET GLTFConvertQt PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

# vcpkg applocal 只拷 bin 下的 DLL,不拷 plugins —— 平台插件自动部署
if(TARGET Qt6::QWindowsIntegrationPlugin)
    add_custom_command(TARGET GLTFConvertQt POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:GLTFConvertQt>/platforms"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:Qt6::QWindowsIntegrationPlugin>"
                "$<TARGET_FILE_DIR:GLTFConvertQt>/platforms/"
        COMMENT "Deploy Qt platform plugin (qwindows) for GLTFConvertQt"
    )
endif()
