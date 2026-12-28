cmake_minimum_required(VERSION 3.24)

project(snailqt LANGUAGES CXX)
enable_language(C)   # md4c 第三方 Markdown 解析器以 C 源编译（AI 助手 Qt 面板仍用它转 HTML）

# ============================================================================
# 全局口径：C++20 / UTF-8 / 禁 RTTI / 零警告
# 与现有宿主同一套纪律（AGENTS.md「构建 / 运行 / 提交」）
# ============================================================================
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)

if(MSVC)
    add_compile_options(/utf-8 /GR- /W4)
    # 发版 Release 也生成 PDB（供私有符号归档还原线上崩溃栈）；/PDBALTPATH 只写文件名，
    # exe 的 RSDS 不暴露构建机目录。PDB 只进私有符号目录/CI 产物，绝不进安装包。
    add_compile_options("$<$<CONFIG:Release>:/Zi>")
    add_link_options("$<$<CONFIG:Release>:/DEBUG>" "$<$<CONFIG:Release>:/PDBALTPATH:%_PDB%>")
    # PDB 统一落到构建目录私有符号区；默认会跟着 RUNTIME_OUTPUT_DIRECTORY 写进 输出\Windows。
    set(CMAKE_PDB_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/symbols/Release")
else()
    add_compile_options(-Wall -Wextra -fno-rtti)
endif()

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Network)
qt_standard_project_setup()

# 引擎目录（同一工作区默认指向兄弟仓库 ../xunjieso；独立克隆可用 -DXJS_ENGINE_DIR=<目录> 覆盖）：
# 头文件 xunjieso.h + Windows 的 lib/dll 就在这一层；Linux/macOS 走 build 产物
set(XJS_ENGINE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../xunjieso" CACHE PATH "引擎目录")
# 三平台运行时产物默认落工作区父级的 输出/<平台>/，便于按平台打包发布（2026-12-08 用户口径）；
# 独立克隆可用 -DXJS_OUTPUT_DIR=<目录> 改到仓库内或任意目录。
if(WIN32)
    set(XJS_OUTPUT_SUBDIR "Windows")
elseif(APPLE)
    set(XJS_OUTPUT_SUBDIR "macOS")
else()
    set(XJS_OUTPUT_SUBDIR "Linux")
endif()
set(XJS_OUTPUT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../输出/${XJS_OUTPUT_SUBDIR}"
    CACHE PATH "本平台运行时产物目录")
set(XJS_TBB_DIR "" CACHE PATH "TBB 库目录（Linux/macOS 引擎运行库）")
set(XJS_PCRE2_DIR "" CACHE PATH "PCRE2 库目录（Linux/macOS 引擎运行库）")
# 随包种子资源：随仓库内置在 资源/种子，CMake 缓存始终指向仓库内副本。
set(XJS_SEED_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/资源/种子" CACHE PATH "skin/languages/Config 种子资源目录" FORCE)
if(NOT EXISTS "${XJS_SEED_ROOT}/skin/skin-nvidia.css")
    message(FATAL_ERROR "找不到随包种子资源: ${XJS_SEED_ROOT}/skin/skin-nvidia.css")
endif()

# ---------------------------------------------------------------------------
# 源文件：四层目录，三平台共用；平台专属只放 平台/<平台>/
# ---------------------------------------------------------------------------
file(GLOB_RECURSE CORE_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/核心/*.cpp")
file(GLOB_RECURSE APP_SRCS  CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/应用/*.cpp")
file(GLOB_RECURSE UI_SRCS   CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/界面/*.cpp")
file(GLOB_RECURSE GFX_SRCS  CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/绘图/*.cpp")
# 平台目录分两层：平台/ 是共用的 Qt 宿主（主窗/引擎/配置），平台/<平台>/ 才是平台壳
file(GLOB HOST_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/平台/*.cpp")

if(WIN32)
    set(XJS_PLAT_DIR win)
elseif(APPLE)
    set(XJS_PLAT_DIR mac)
else()
    set(XJS_PLAT_DIR linux)
endif()
file(GLOB_RECURSE PLAT_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/平台/${XJS_PLAT_DIR}/*.cpp")
set(PLAT_MM_SRCS "")
if(APPLE)
    # NSApplicationDelegate 的 reopen 钩子只能用 Objective-C++ 写。
    enable_language(OBJCXX)
    file(GLOB_RECURSE PLAT_MM_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/平台/${XJS_PLAT_DIR}/*.mm")
endif()

# ---------------------------------------------------------------------------
# 第 5 批边界起点：核心层先落成独立静态库。
# 核心目录当前不反向 include 界面/平台/插件；把这条边界固化到构建图，
# 后续再拆 应用/界面/平台 时才有可校验的依赖方向。
# ---------------------------------------------------------------------------
add_library(xjs_core STATIC ${CORE_SRCS})
# 官方插件验签：内置公有领域 TweetNaCl（Ed25519），不引入 OpenSSL 运行库依赖。
target_sources(xjs_core PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/tweetnacl/tweetnacl.c")
target_include_directories(xjs_core PUBLIC
    核心
 "${XJS_ENGINE_DIR}"
)
target_link_libraries(xjs_core PUBLIC Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network)

add_library(xjs_app STATIC ${APP_SRCS})
target_include_directories(xjs_app PUBLIC
    应用
    核心
    "${XJS_ENGINE_DIR}"
)
target_link_libraries(xjs_app PUBLIC xjs_core Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network)

# 界面层静态库：目录内已无平台宿主/插件实现头 include；平台实现只在 exe 与端口适配器里。
add_library(xjs_ui STATIC ${UI_SRCS})
target_include_directories(xjs_ui PUBLIC
    界面
    核心
    应用
    绘图
    "${XJS_ENGINE_DIR}"
)
target_link_libraries(xjs_ui PUBLIC xjs_app xjs_core Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network)

# 最小核心回归：不启动 Qt GUI 事件循环，只跑核心/应用的纯函数与文件存储。
# 列布局 JSON 编解码已归核心，ProfileStore 不再需要链界面层。
enable_testing()
add_executable(qt_core_tests 测试/qt_core_tests.cpp)
target_link_libraries(qt_core_tests PRIVATE xjs_app)
add_test(NAME Qt核心测试 COMMAND qt_core_tests)
# 平台默认 Filter.json 的部署/迁移回归（不依赖 GUI）：Windows/macOS 也跑同一份脚本。
add_test(NAME Qt种子部署测试 COMMAND ${CMAKE_COMMAND}
    "-DSEED_ROOT=${XJS_SEED_ROOT}"
    "-DWORK_ROOT=${CMAKE_CURRENT_BINARY_DIR}/seed_deploy_test"
    "-DDEPLOY_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/cmake/DeployRuntimeSeeds.cmake"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/测试/seed_deploy_test.cmake")

# qt_add_executable: Windows 下自动按 GUI 子系统（WIN32_EXECUTABLE）出包并链
# Qt6::EntryPoint，避免双击 exe 时先弹一个控制台黑框；Linux/macOS 行为不变。
qt_add_executable(snailqt WIN32
    ${GFX_SRCS} ${HOST_SRCS} ${PLAT_SRCS} ${PLAT_MM_SRCS}
)

# 多配置生成器必须逐配置指定，否则 VS 会追加 Release\ 子目录；三平台统一落 输出/<平台>/。
set_target_properties(snailqt PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${XJS_OUTPUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${XJS_OUTPUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${XJS_OUTPUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${XJS_OUTPUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${XJS_OUTPUT_DIR}")

# 软件版本唯一来源 = 构建时刻（年.月.日.小时，如 2026.12.21.21）。
# 不再手维护版本号：每次构建由 snailqt_build_version 重算，C++ 读生成的 xjs_build_version.h，
# Windows 的 VERSIONINFO 与 macOS 的 Info.plist 同步同一份版本。
# 时刻统一按北京时间（UTC+8）取，三平台构建机时区不同也不会让版本号漂移。
set(XJS_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(XJS_VERSION_HEADER "${XJS_GEN_DIR}/xjs_build_version.h")
file(MAKE_DIRECTORY "${XJS_GEN_DIR}")
set(_xjs_ver_args "-DXJS_VERSION_HEADER=${XJS_VERSION_HEADER}")
if(WIN32)
    set(XJS_APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/资源/snailsearch.ico")
    if(NOT EXISTS "${XJS_APP_ICON}")
        message(FATAL_ERROR "找不到应用图标: ${XJS_APP_ICON}")
    endif()
    set(XJS_VERSION_RC "${XJS_GEN_DIR}/snailqt_version.rc")
    set_source_files_properties("${XJS_VERSION_RC}" PROPERTIES GENERATED TRUE)
    list(APPEND _xjs_ver_args
        "-DXJS_VERSION_RC=${XJS_VERSION_RC}"
        "-DXJS_VERSION_TEMPLATE=${CMAKE_CURRENT_SOURCE_DIR}/资源/win/snailqt_version.rc.in"
        "-DXJS_APP_ICON=${XJS_APP_ICON}")
endif()
add_custom_target(snailqt_build_version
    COMMAND ${CMAKE_COMMAND} ${_xjs_ver_args}
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildVersion.cmake"
    COMMENT "计算构建版本号（编译时刻 年.月.日.小时）"
    VERBATIM)
add_dependencies(snailqt snailqt_build_version)
target_include_directories(snailqt PRIVATE "${XJS_GEN_DIR}")
if(WIN32)
    target_sources(snailqt PRIVATE "${XJS_VERSION_RC}")
endif()

if(APPLE)
    # macOS 必须是 .app bundle：CFBundleIdentifier / CFBundleURLTypes 才能让
    # LaunchServices 注册 snailsearch://，QFileOpenEvent 才有机会送达。
    set_source_files_properties(
        "${CMAKE_CURRENT_SOURCE_DIR}/资源/mac/snailsearch.icns"
        PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(snailqt PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/资源/mac/snailsearch.icns")
    string(TIMESTAMP XJS_BUNDLE_VERSION_INITIAL "%Y.%m.%d.%H")
    set_target_properties(snailqt PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_BUNDLE_NAME "蜗牛快搜"
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.snailquicksearch.snailqt"
        MACOSX_BUNDLE_BUNDLE_VERSION "${XJS_BUNDLE_VERSION_INITIAL}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${XJS_BUNDLE_VERSION_INITIAL}"
        MACOSX_BUNDLE_ICON_FILE "snailsearch.icns"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/资源/mac/Info.plist.in"
    )
    # 开发/打包机上把 Qt 框架与插件塞进 .app；找不到 macdeployqt 就保持
    # 普通 bundle（仍可配 Qt 环境变量运行），不让配置期失败。
    get_target_property(_qt_qmake Qt6::qmake IMPORTED_LOCATION)
    if(_qt_qmake)
        get_filename_component(_qt_bin "${_qt_qmake}" DIRECTORY)
        find_program(MACDEPLOYQT_EXECUTABLE NAMES macdeployqt HINTS "${_qt_bin}" NO_CACHE)
        if(MACDEPLOYQT_EXECUTABLE)
            # Qt 6.8 的 macdeployqt 不再接受 -no-codesign（直接报 Unknown argument，默认走 ad-hoc 签名），
            # 所以这里只传包目录与 -always-overwrite。
            add_custom_command(TARGET snailqt POST_BUILD
                COMMAND "${MACDEPLOYQT_EXECUTABLE}" "$<TARGET_BUNDLE_DIR:snailqt>" -always-overwrite
                COMMENT "macdeployqt: 部署 Qt 框架与插件"
                VERBATIM)
        endif()
    endif()
    # 链接时 CMake 会用配置期版本重写 Info.plist；这里同步成构建期生成头里的同一份版本号。
    add_custom_command(TARGET snailqt POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            "-DXJS_PATCH_PLIST=$<TARGET_BUNDLE_DIR:snailqt>/Contents/Info.plist"
            "-DXJS_VERSION_HEADER=${XJS_VERSION_HEADER}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildVersion.cmake"
        COMMENT "同步 Info.plist 版本号为构建版本号"
        VERBATIM)
endif()

target_include_directories(snailqt PRIVATE
    核心
    应用
    界面
    绘图
    平台
    "${CMAKE_CURRENT_SOURCE_DIR}/平台/${XJS_PLAT_DIR}"
    "${XJS_ENGINE_DIR}"
)

target_link_libraries(snailqt PRIVATE xjs_ui xjs_app xjs_core Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network)

# ---------------------------------------------------------------------------
# 引擎链接：Windows 用导入库 + 运行期 DLL 拷贝；Linux/macOS 找构建产物里的共享库
# 找不到就 **配置期报错**（不许静默降级成"没有引擎也能编"）
# ---------------------------------------------------------------------------
if(WIN32)
    set(XJS_ENGINE_LIB "${XJS_ENGINE_DIR}/xunjieso.lib")
    if(NOT EXISTS "${XJS_ENGINE_LIB}")
        message(FATAL_ERROR "找不到引擎导入库: ${XJS_ENGINE_LIB}")
    endif()
    target_link_libraries(snailqt PRIVATE "${XJS_ENGINE_LIB}" advapi32 dwmapi shell32 propsys ole32 windowsapp)
    add_custom_command(TARGET snailqt POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${XJS_ENGINE_DIR}/xunjieso.dll" "$<TARGET_FILE_DIR:snailqt>/xunjieso.dll"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/资源/snailsearch.ico" "$<TARGET_FILE_DIR:snailqt>/snailsearch.ico"
        COMMENT "拷贝引擎 DLL 与窗口图标到输出目录")

    # VC 运行库随包（app-local）：snailqt.exe 与 Qt6*.dll 都链动态 CRT，windeployqt 只部署
    # Qt 自己的 DLL，不带 MSVCP140 / VCRUNTIME140 这一组；目标机没装「VC++ 2015-2022 运行库」
    # 时双击直接报「找不到 MSVCP140.dll，无法继续执行代码」。微软允许把这组 redist DLL 与
    # 程序同目录分发，这里从 VS 安装目录的 Redist 拷一份到输出目录，输出目录即可直接打包。
    # 做成每次构建都对齐的独立目标（不是 POST_BUILD）：输出目录被清空而 exe 没重链时也要补回来。
    string(REGEX REPLACE "/VC/Tools/MSVC/.*$" "/VC/Redist/MSVC"
        XJS_VC_REDIST_ROOT "${CMAKE_CXX_COMPILER}")
    file(GLOB XJS_VC_CRT_DIRS "${XJS_VC_REDIST_ROOT}/[0-9]*/x64/Microsoft.VC*.CRT")
    list(SORT XJS_VC_CRT_DIRS)
    list(LENGTH XJS_VC_CRT_DIRS _xjs_crt_n)
    if(_xjs_crt_n EQUAL 0)
        message(FATAL_ERROR
            "找不到 VS 的 VC 运行库 redist 目录（期望 ${XJS_VC_REDIST_ROOT}/<版本号>/x64/Microsoft.VC*.CRT）："
            "输出目录必须随包携带 MSVCP140/VCRUNTIME140 等 DLL，否则没装 VC++ 运行库的机器无法启动")
    endif()
    math(EXPR _xjs_crt_last "${_xjs_crt_n} - 1")
    list(GET XJS_VC_CRT_DIRS ${_xjs_crt_last} XJS_VC_CRT_DIR)   # 版本号目录按名称排序，取最新一份
    file(GLOB XJS_VC_CRT_DLLS "${XJS_VC_CRT_DIR}/*.dll")
    add_custom_target(snailqt_vc_runtime ALL
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${XJS_VC_CRT_DLLS} "$<TARGET_FILE_DIR:snailqt>/"
        DEPENDS snailqt
        COMMENT "补齐 VC 运行库（MSVCP140/VCRUNTIME140 等）到输出目录"
        VERBATIM)
else()
    # 引擎目标的 PREFIX 为空：Linux 产物是 xunjieso.so、macOS 是 xunjieso.dylib（没有 lib 前缀）。
    # find_library(NAMES xunjieso) 只会按平台惯例找 libxunjieso.so / libxunjieso.dylib，找不到去前缀的产物，
    # 所以带后缀的文件名直接列进 NAMES（同时保留带 lib 前缀的写法，兼容旧产物）。
    find_library(XJS_ENGINE_LIB NAMES xunjieso.so xunjieso.dylib libxunjieso.so libxunjieso.dylib xunjieso
        PATHS
            "${XJS_ENGINE_DIR}/build/linux-x64/Release"
            "${XJS_ENGINE_DIR}/build/linux-x64"
            "${XJS_ENGINE_DIR}/build/macos-universal/Release"
            "${XJS_ENGINE_DIR}/build/macos-universal"
            "${XJS_ENGINE_DIR}/build/macos-arm64/Release"
            "${XJS_ENGINE_DIR}/build/macos-arm64"
            "${XJS_ENGINE_DIR}/build/macos-x64/Release"
            "${XJS_ENGINE_DIR}/build/macos-x64"
            "${XJS_ENGINE_DIR}")
    if(NOT XJS_ENGINE_LIB)
        message(FATAL_ERROR
            "找不到 xunjieso 共享库：请先构建引擎（xunjieso/build/<平台>-<arch>/Release）"
            "或用 -DXJS_ENGINE_DIR=<目录> 指定")
    endif()
    target_link_libraries(snailqt PRIVATE "${XJS_ENGINE_LIB}")
    if(UNIX AND NOT APPLE)
        find_package(X11 REQUIRED)
        find_package(Qt6 REQUIRED COMPONENTS DBus)
        # Ubuntu 的 libtbb-dev 装在 /usr/lib/<多架构目录>，find_file 不搜多架构库目录会漏；
        # 改用 find_library 按常规库路径查找（tbb → libtbb.so / libtbb.dylib；带后缀名兼容只有运行时 .so.12 的环境）。
        find_library(XJS_TBB_LIB NAMES tbb libtbb.so.12 libtbb.so libtbb.dylib
            HINTS "${XJS_TBB_DIR}" "${XJS_ENGINE_DIR}" "${XJS_ENGINE_DIR}/..")
        if(NOT XJS_TBB_LIB)
            message(FATAL_ERROR "找不到 TBB：引擎 libxunjieso 依赖 tbb，请用 -DXJS_TBB_DIR=<目录> 指定")
        endif()
        target_link_libraries(snailqt PRIVATE xcb X11::X11 Qt6::DBus "${XJS_TBB_LIB}")
    elseif(APPLE)
        # 全局快捷键走 Carbon RegisterEventHotKey（X09）；URL 协议走
        # LaunchServices（LSSetDefaultHandlerForURLScheme），归 ApplicationServices。
        # 引擎同样依赖 TBB；Homebrew/随包目录都可，找不到只告警（静态链接引擎不需要）。
        find_file(XJS_TBB_LIB NAMES libtbb.dylib libtbb.12.dylib
            HINTS "${XJS_TBB_DIR}" "${XJS_ENGINE_DIR}" "${XJS_ENGINE_DIR}/..")
        find_file(XJS_PCRE2_LIB NAMES libpcre2-8.0.dylib libpcre2-8.dylib
            HINTS "${XJS_PCRE2_DIR}" "${XJS_TBB_DIR}" "${XJS_ENGINE_DIR}" "${XJS_ENGINE_DIR}/..")
        if(XJS_TBB_LIB)
            target_link_libraries(snailqt PRIVATE "-framework Carbon" "-framework ApplicationServices" "${XJS_TBB_LIB}")
        else()
            message(WARNING "未找到 TBB：macOS 引擎若动态依赖 tbb 会链接失败，可用 -DXJS_TBB_DIR=<目录> 指定")
            target_link_libraries(snailqt PRIVATE "-framework Carbon" "-framework ApplicationServices")
        endif()
        # macdeployqt 不会自动带引擎/TBB/PCRE2 这类自定义 dylib；CMake 默认 bundle
        # rpath 是 @executable_path/../Frameworks，拷进去后才能随 .app 启动。
        add_custom_command(TARGET snailqt POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:snailqt>/Contents/Frameworks"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${XJS_ENGINE_LIB}" "$<TARGET_BUNDLE_DIR:snailqt>/Contents/Frameworks/"
            COMMENT "拷贝引擎 dylib 到 .app/Contents/Frameworks")
        if(XJS_TBB_LIB)
            add_custom_command(TARGET snailqt POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${XJS_TBB_LIB}" "$<TARGET_BUNDLE_DIR:snailqt>/Contents/Frameworks/"
                COMMENT "拷贝 TBB dylib 到 .app/Contents/Frameworks")
        endif()
        if(XJS_PCRE2_LIB)
            add_custom_command(TARGET snailqt POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${XJS_PCRE2_LIB}" "$<TARGET_BUNDLE_DIR:snailqt>/Contents/Frameworks/"
                COMMENT "拷贝 PCRE2 dylib 到 .app/Contents/Frameworks")
        endif()
    endif()
    add_custom_command(TARGET snailqt POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/资源/snailsearch.ico" "$<TARGET_FILE_DIR:snailqt>/snailsearch.ico"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/资源/snailsearch.png" "$<TARGET_FILE_DIR:snailqt>/snailsearch.png"
        COMMENT "拷贝窗口/托盘图标到输出目录")
endif()

# 许可与第三方声明随包：输出目录就是打包目录，构建时一并补齐（源文档不在的测试机跳过）。
set(XJS_DOC_DEPLOY_COMMANDS)
foreach(_doc IN ITEMS
        LICENSE.md THIRD-PARTY-NOTICES.md
        快速上手.md 搜索条件说明.md 搜索模式简介.md 快捷键说明.md 鼠标与排查.md URL协议简介.md 插件开发指南.md)
    set(_doc_src "${CMAKE_CURRENT_SOURCE_DIR}/文档/${_doc}")
    if(EXISTS "${_doc_src}")
        list(APPEND XJS_DOC_DEPLOY_COMMANDS
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${_doc_src}" "$<TARGET_FILE_DIR:snailqt>/${_doc}")
    endif()
endforeach()

# 种子资源每个构建都对齐一次（不是 POST_BUILD：只改语言/皮肤而不重链时
# POST_BUILD 不会跑）。Windows 也部署到 输出/Windows，让输出目录直接可打包。
# 脚本内部对 skin/languages 用 ONLY_IF_DIFFERENT，
# Config 只在缺失时补；旧的 Windows 默认 Filter.json 会按平台迁移，用户改过的不覆盖。
add_custom_target(snailqt_runtime_seeds ALL
    COMMAND ${CMAKE_COMMAND}
        "-DSEED_ROOT=${XJS_SEED_ROOT}"
        "-DDEST_DIR=$<TARGET_FILE_DIR:snailqt>"
        "-DPLATFORM=${CMAKE_SYSTEM_NAME}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/DeployRuntimeSeeds.cmake"
    ${XJS_DOC_DEPLOY_COMMANDS}
    DEPENDS snailqt
    COMMENT "补齐 skin/languages/Config 种子与许可文档"
    VERBATIM)

# ---------------------------------------------------------------------------
# MCP 服务插件：三平台用同一份协议/操作表编译（Windows .dll、Linux .so、macOS .dylib）。
# 不再引用参照实现的预编译 PE DLL；Windows 与 Linux 的差异只留在源码的平台分支。
# stdio 桥三平台都从同一份 mcp_stdio.cpp 编译：Windows 走 WinHTTP，
# 非 Windows 走随包 httplib；回包统一压成单行，避免缩进 JSON 破坏 stdio 协议。
# ---------------------------------------------------------------------------
set(MCP_SERVICE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/插件/mcp-service")
set(MCP_SERVICE_INCLUDES
    "${MCP_SERVICE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/核心"
    "${XJS_ENGINE_DIR}"
)

if(WIN32)
    add_library(mcp-service SHARED
        "${MCP_SERVICE_DIR}/api_mcp.cpp"
        "${MCP_SERVICE_DIR}/api_ops.cpp"
        "${MCP_SERVICE_DIR}/api_gif.cpp"
        "${MCP_SERVICE_DIR}/api_mask.cpp"
        "${MCP_SERVICE_DIR}/mcp_service.cpp"
    )
    target_include_directories(mcp-service PRIVATE ${MCP_SERVICE_INCLUDES})
    target_compile_definitions(mcp-service PRIVATE
        XJS_MCP_PLUGIN=1 WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_link_libraries(mcp-service PRIVATE
        user32 gdi32 gdiplus ole32 ws2_32 "${XJS_ENGINE_LIB}")
    set_target_properties(mcp-service PROPERTIES
        OUTPUT_NAME "mcp-service"
        PREFIX ""
        MSVC_RUNTIME_LIBRARY "MultiThreaded"
        LIBRARY_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:snailqt>/plugins/mcp-service"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins/mcp-service"
    )

    add_executable(mcp-stdio "${MCP_SERVICE_DIR}/mcp_stdio.cpp")
    target_include_directories(mcp-stdio PRIVATE "${MCP_SERVICE_DIR}")
    target_link_libraries(mcp-stdio PRIVATE winhttp)
    set_target_properties(mcp-stdio PROPERTIES
        OUTPUT_NAME "mcp-stdio"
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:snailqt>/plugins/mcp-service"
    )
else()
    find_package(PNG REQUIRED)
    add_library(mcp-service SHARED
        "${MCP_SERVICE_DIR}/api_mcp.cpp"
        "${MCP_SERVICE_DIR}/api_ops.cpp"
        "${MCP_SERVICE_DIR}/api_gif_posix.cpp"
        "${MCP_SERVICE_DIR}/api_mask.cpp"
        "${MCP_SERVICE_DIR}/mcp_service.cpp"
        "${MCP_SERVICE_DIR}/xjs_png_io.cpp"
    )
    target_include_directories(mcp-service PRIVATE ${MCP_SERVICE_INCLUDES})
    target_compile_definitions(mcp-service PRIVATE XJS_MCP_PLUGIN=1)
    target_link_libraries(mcp-service PRIVATE Qt6::Core Qt6::Gui "${XJS_ENGINE_LIB}" PNG::PNG)
    set_target_properties(mcp-service PROPERTIES
        OUTPUT_NAME "mcp-service"
        PREFIX ""
        LIBRARY_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:snailqt>/plugins/mcp-service"
    )

    # stdio 桥的非 Windows 版：只依赖 C++ 标准库与随包 httplib。
    find_package(Threads REQUIRED)
    add_executable(mcp-stdio "${MCP_SERVICE_DIR}/mcp_stdio.cpp")
    target_include_directories(mcp-stdio PRIVATE "${MCP_SERVICE_DIR}")
    target_link_libraries(mcp-stdio PRIVATE Threads::Threads)
    set_target_properties(mcp-stdio PROPERTIES
        OUTPUT_NAME "mcp-stdio"
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:snailqt>/plugins/mcp-service"
    )
endif()

add_custom_command(TARGET mcp-service POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "$<TARGET_FILE_DIR:snailqt>/plugins/mcp-service"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:mcp-service>"
        "$<TARGET_FILE_DIR:snailqt>/plugins/mcp-service/$<TARGET_FILE_NAME:mcp-service>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${MCP_SERVICE_DIR}/manifest.json"
        "$<TARGET_FILE_DIR:snailqt>/plugins/mcp-service/manifest.json"
    COMMENT "部署 mcp-service 插件与清单到插件目录")

# ---------------------------------------------------------------------------
# 跨平台 library 插件：面板/侧栏/搜索链只依赖 SDK 与引擎 C ABI，不依赖 Win32
# 窗口句柄。公共兼容头只补 UTF 转换/_wcsicmp/导出宏；Windows 仍用真 windows.h。
# ---------------------------------------------------------------------------
set(XJS_PLUGIN_COMMON "${CMAKE_CURRENT_SOURCE_DIR}/插件/公共")

function(xjs_add_portable_plugin plugin_id plugin_source)
    add_library(${plugin_id} SHARED "${plugin_source}")
    target_include_directories(${plugin_id} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/核心"
        "${XJS_ENGINE_DIR}"
        "${XJS_PLUGIN_COMMON}")
    target_link_libraries(${plugin_id} PRIVATE "${XJS_ENGINE_LIB}")
    if(WIN32)
        target_link_libraries(${plugin_id} PRIVATE user32)
    endif()
    set_target_properties(${plugin_id} PROPERTIES
        OUTPUT_NAME "${plugin_id}"
        PREFIX ""
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:snailqt>/plugins/${plugin_id}"
        LIBRARY_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:snailqt>/plugins/${plugin_id}"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins/${plugin_id}")
    add_custom_command(TARGET ${plugin_id} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "$<TARGET_FILE_DIR:snailqt>/plugins/${plugin_id}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:${plugin_id}>"
            "$<TARGET_FILE_DIR:snailqt>/plugins/${plugin_id}/$<TARGET_FILE_NAME:${plugin_id}>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/插件/${plugin_id}/manifest.json"
            "$<TARGET_FILE_DIR:snailqt>/plugins/${plugin_id}/manifest.json"
        COMMENT "部署 ${plugin_id} 插件与清单到插件目录")
endfunction()

function(xjs_add_static_plugin plugin_id)
    add_custom_command(TARGET snailqt POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "$<TARGET_FILE_DIR:snailqt>/plugins/${plugin_id}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/插件/${plugin_id}/manifest.json"
            "$<TARGET_FILE_DIR:snailqt>/plugins/${plugin_id}/manifest.json"
        COMMENT "部署 ${plugin_id} 声明式插件清单到插件目录")
endfunction()

xjs_add_portable_plugin(quick-filters "${CMAKE_CURRENT_SOURCE_DIR}/插件/quick-filters/quick_filters.cpp")
xjs_add_portable_plugin(saved-searches "${CMAKE_CURRENT_SOURCE_DIR}/插件/saved-searches/saved_searches.cpp")
xjs_add_portable_plugin(volumes "${CMAKE_CURRENT_SOURCE_DIR}/插件/volumes/volumes.cpp")
xjs_add_portable_plugin(common-places "${CMAKE_CURRENT_SOURCE_DIR}/插件/common-places/common_places.cpp")
xjs_add_portable_plugin(type-stats "${CMAKE_CURRENT_SOURCE_DIR}/插件/type-stats/type_stats.cpp")
xjs_add_portable_plugin(space-map "${CMAKE_CURRENT_SOURCE_DIR}/插件/space-map/space_map.cpp")
xjs_add_portable_plugin(sql-generator "${CMAKE_CURRENT_SOURCE_DIR}/插件/sql-generator/sql_generator.cpp")
xjs_add_portable_plugin(batch-rename "${CMAKE_CURRENT_SOURCE_DIR}/插件/batch-rename/batch_rename.cpp")
target_sources(batch-rename PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/插件/batch-rename/nl_rename.cpp")

# Lua 图表插件（跨平台）：内嵌 Lua 5.4.7（third_party/lua），脚本统计 + list.paint 列表绘制。
# 纯 C 可移植，不依赖 Qt/Win32 界面；绘制函数由宿主经 list.paint 的 ops 交给插件。
set(LUA_CHART_DIR "${CMAKE_CURRENT_SOURCE_DIR}/插件/lua-chart")
file(GLOB LUA_THIRD_SRCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lua/*.c")
# Lua 解释器核静态库：插件与种子语法检查测试共用一份（POSITION_INDEPENDENT_CODE 供 DLL 链接）
add_library(lua54_embed STATIC ${LUA_THIRD_SRCS})
target_include_directories(lua54_embed PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lua")
set_target_properties(lua54_embed PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    # Lua 官方源码按 C89 风格写，不参与宿主 /W4 口径（第三方件只压该组源文件）。
    target_compile_options(lua54_embed PRIVATE /W0)
endif()
if(NOT MSVC)
    target_link_libraries(lua54_embed PUBLIC ${CMAKE_DL_LIBS} m)
endif()

# 内置种子脚本外置在 scripts/*.lua（方便直接阅读/维护），构建时原样嵌入 DLL
set(LUA_CHART_SEED_NAMES
    统计面板.lua 时间线.lua 文件卡片.lua 目录透视.lua 大小分布.lua 文件表格.lua
    搜索语法速查.lua API参考.lua 极光驾驶舱.lua 琥珀编目.lua 琉璃画廊.lua 家庭媒体库.lua
    地图空间.lua)
set(LUA_CHART_SEED_FILES "")
foreach(name IN LISTS LUA_CHART_SEED_NAMES)
    list(APPEND LUA_CHART_SEED_FILES "${LUA_CHART_DIR}/scripts/${name}")
endforeach()
string(REPLACE ";" "|" LUA_CHART_SEED_NAMES_PIPE "${LUA_CHART_SEED_NAMES}")
set(LUA_CHART_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/lua-chart-gen")
file(MAKE_DIRECTORY "${LUA_CHART_GEN_DIR}")
add_custom_command(
    OUTPUT "${LUA_CHART_GEN_DIR}/lua_chart_seeds_gen.h"
    COMMAND ${CMAKE_COMMAND} -DSEED_DIR=${LUA_CHART_DIR}/scripts
            -DSEED_NAMES=${LUA_CHART_SEED_NAMES_PIPE}
            -DOUT=${LUA_CHART_GEN_DIR}/lua_chart_seeds_gen.h
            -P ${LUA_CHART_DIR}/embed_seeds.cmake
    DEPENDS ${LUA_CHART_SEED_FILES} "${LUA_CHART_DIR}/embed_seeds.cmake"
    COMMENT "嵌入 lua-chart 内置种子脚本"
    VERBATIM)

add_custom_target(lua_chart_seeds_gen DEPENDS "${LUA_CHART_GEN_DIR}/lua_chart_seeds_gen.h")

xjs_add_portable_plugin(lua-chart "${LUA_CHART_DIR}/lua_chart.cpp")
target_sources(lua-chart PRIVATE "${LUA_CHART_DIR}/lua_vm.cpp")
add_dependencies(lua-chart lua_chart_seeds_gen)
target_include_directories(lua-chart PRIVATE "${LUA_CHART_GEN_DIR}")
target_link_libraries(lua-chart PRIVATE lua54_embed)

# 种子脚本语法检查（只 luaL_loadbuffer 编译不执行）：ctest -R Lua种子语法检查
add_executable(lua_seeds_syntax_test 测试/lua_seeds_syntax_test.cpp)
target_link_libraries(lua_seeds_syntax_test PRIVATE lua54_embed)
add_test(NAME Lua种子语法检查 COMMAND lua_seeds_syntax_test ${LUA_CHART_SEED_FILES})

# 媒体预览插件（跨平台）：预览面板内播放视频/音频。Windows 走系统 Media Foundation，
# Linux/macOS 走系统 ffmpeg/ffplay/ffprobe；原生 Qt 控件挂宿主 panel.widget 容器。
set(MEDIA_PREVIEW_DIR "${CMAKE_CURRENT_SOURCE_DIR}/插件/media-preview")
xjs_add_portable_plugin(media-preview "${MEDIA_PREVIEW_DIR}/media_preview.cpp")
target_link_libraries(media-preview PRIVATE Qt6::Widgets Qt6::Gui Qt6::Core)
if(WIN32)
    target_sources(media-preview PRIVATE "${MEDIA_PREVIEW_DIR}/media_backend_win.cpp")
    target_link_libraries(media-preview PRIVATE
        mfplat mfuuid mfreadwrite ole32 oleaut32 windowscodecs shlwapi dxgi)
else()
    target_sources(media-preview PRIVATE "${MEDIA_PREVIEW_DIR}/media_backend_ffmpeg.cpp")
endif()
xjs_add_static_plugin(side-groups)

# 磁盘活动插件（仅 Windows）：ETW Kernel-File 实时 I/O 统计（进程/目录/文件排行）
# + 引擎只读状态查询；纯内存统计、不落盘。窗口为 Qt 原生标题栏自绘内容。
if(WIN32)
    xjs_add_portable_plugin(disk-activity "${CMAKE_CURRENT_SOURCE_DIR}/插件/disk-activity/disk_activity.cpp")
    target_link_libraries(disk-activity PRIVATE Qt6::Widgets Qt6::Gui tdh advapi32 shell32)
    add_custom_command(TARGET disk-activity POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/插件/disk-activity/icon.png"
            "$<TARGET_FILE_DIR:snailqt>/plugins/disk-activity/icon.png"
        COMMENT "部署 disk-activity 图标")
endif()

# ---------------------------------------------------------------------------
# AI 助手（第一方插件）：原生 Qt 面板，无浏览器运行时依赖。
# 源码位于 插件/ai-assistant/，由 CMake 直接编译；
# 第三方 md4c / WinToast 头位于 third_party/。
# 由本目标用宿主同一套 Qt 与同一 CRT 编译，避免跨模块 QWidget/CRT 边界。
# 三端统一（Windows / Linux / macOS）：HTTP 走 Qt Network，文件/外壳/消息投递走 ai_platform；
# Windows 额外启用 WinToast 系统通知。
# ---------------------------------------------------------------------------
set(AI_PLUGIN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/插件/ai-assistant")
set(XJS_THIRD_PARTY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
set(AI_PLUGIN_SRCS
    "${AI_PLUGIN_DIR}/ai_core.cpp"
    "${AI_PLUGIN_DIR}/ai_agent.cpp"
    "${AI_PLUGIN_DIR}/ai_session.cpp"
    "${AI_PLUGIN_DIR}/ai_bridge.cpp"
    "${AI_PLUGIN_DIR}/ai_plugin.cpp"
    "${AI_PLUGIN_DIR}/ai_file.cpp"
    "${AI_PLUGIN_DIR}/ai_net.cpp"
    "${AI_PLUGIN_DIR}/ai_panel_qt.cpp"
    "${AI_PLUGIN_DIR}/ai_mermaid.cpp"
    "${AI_PLUGIN_DIR}/ai_http.cpp"
    "${AI_PLUGIN_DIR}/ai_platform.cpp"
    "${XJS_THIRD_PARTY_DIR}/md4c/md4c.c")
if(WIN32)
    list(APPEND AI_PLUGIN_SRCS "${XJS_THIRD_PARTY_DIR}/WinToast/wintoastlib.cpp")
endif()
add_library(ai-assistant SHARED ${AI_PLUGIN_SRCS})
target_include_directories(ai-assistant PRIVATE
    "${AI_PLUGIN_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/核心"
    "${XJS_ENGINE_DIR}"
    "${XJS_PLUGIN_COMMON}"
    "${XJS_THIRD_PARTY_DIR}/md4c")
if(WIN32)
    target_include_directories(ai-assistant PRIVATE "${XJS_THIRD_PARTY_DIR}/WinToast")
endif()
target_compile_definitions(ai-assistant PRIVATE AI_QT_PANEL=1)
target_link_libraries(ai-assistant PRIVATE
    Qt6::Widgets Qt6::Gui Qt6::Core Qt6::Network
    "${XJS_ENGINE_LIB}")
if(WIN32)
    target_link_libraries(ai-assistant PRIVATE
        user32 gdi32 shell32 advapi32 ole32 oleaut32 uuid
        windowscodecs propsys runtimeobject)
endif()
set_target_properties(ai-assistant PROPERTIES
    OUTPUT_NAME "ai-assistant"
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:snailqt>/plugins/ai-assistant"
    LIBRARY_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:snailqt>/plugins/ai-assistant"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins/ai-assistant")
add_custom_command(TARGET ai-assistant POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "$<TARGET_FILE_DIR:snailqt>/plugins/ai-assistant"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:ai-assistant>"
        "$<TARGET_FILE_DIR:snailqt>/plugins/ai-assistant/$<TARGET_FILE_NAME:ai-assistant>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${AI_PLUGIN_DIR}/manifest.json"
        "$<TARGET_FILE_DIR:snailqt>/plugins/ai-assistant/manifest.json"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${AI_PLUGIN_DIR}/icon.png"
        "$<TARGET_FILE_DIR:snailqt>/plugins/ai-assistant/icon.png"
    COMMENT "部署 AI 助手 Qt 面板插件与清单到插件目录")

# ---------------------------------------------------------------------------
# everything兼容服务插件：Win32 原生 DLL，源码随仓库放在 插件/everything-bridge/，由 CMake 直接编译。
# ---------------------------------------------------------------------------
if(WIN32)
    set(COMPAT_BRIDGE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/插件/everything-bridge")
    add_library(everything-bridge SHARED
        "${COMPAT_BRIDGE_DIR}/ev_service.cpp"
        "${COMPAT_BRIDGE_DIR}/ev_translate.cpp"
        "${COMPAT_BRIDGE_DIR}/ev_pipe.cpp")
    target_include_directories(everything-bridge PRIVATE
        "${COMPAT_BRIDGE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/核心"
        "${XJS_ENGINE_DIR}")
    target_compile_definitions(everything-bridge PRIVATE
        WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
    target_link_libraries(everything-bridge PRIVATE
        "${XJS_ENGINE_LIB}" user32 shell32 ole32 advapi32)
    set_target_properties(everything-bridge PROPERTIES
        OUTPUT_NAME "everything-bridge"
        PREFIX ""
        SUFFIX ".dll"
        MSVC_RUNTIME_LIBRARY "MultiThreaded"
        RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:snailqt>/plugins/everything-bridge"
        LIBRARY_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:snailqt>/plugins/everything-bridge"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins/everything-bridge")
    add_custom_command(TARGET everything-bridge POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "$<TARGET_FILE_DIR:snailqt>/plugins/everything-bridge"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:everything-bridge>"
            "$<TARGET_FILE_DIR:snailqt>/plugins/everything-bridge/$<TARGET_FILE_NAME:everything-bridge>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${COMPAT_BRIDGE_DIR}/manifest.json"
            "$<TARGET_FILE_DIR:snailqt>/plugins/everything-bridge/manifest.json"
        COMMENT "部署 everything兼容服务插件与清单到插件目录")
endif()

# 空间地图是窗口型插件 (清单 类型=app): 自建无边框窗口 + QPainter 全自绘,
# 数据直连引擎, 评估上报走 QNetworkAccessManager。
target_link_libraries(space-map PRIVATE Qt6::Widgets Qt6::Gui Qt6::Network)
target_link_libraries(sql-generator PRIVATE Qt6::Widgets Qt6::Gui)
target_link_libraries(batch-rename PRIVATE Qt6::Widgets Qt6::Gui)
add_custom_command(TARGET space-map POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/插件/space-map/icon.png"
        "$<TARGET_FILE_DIR:snailqt>/plugins/space-map/icon.png"
    COMMENT "部署 space-map 图标")
add_custom_command(TARGET sql-generator POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/插件/sql-generator/icon.png"
        "$<TARGET_FILE_DIR:snailqt>/plugins/sql-generator/icon.png"
    COMMENT "部署 sql-generator 图标")

# 宿主目标显式依赖全部运行期插件：`--target snailqt --clean-first` 时不能只重建 exe，
# 否则 plugins/ 下的 .so/.dll 会被清掉而宿主仍能启动，表现为“扫描到清单但加载 0 个”。
add_dependencies(snailqt
    mcp-service mcp-stdio
    quick-filters saved-searches volumes common-places type-stats space-map sql-generator batch-rename media-preview
    ai-assistant)
if(WIN32)
    add_dependencies(snailqt everything-bridge disk-activity)
endif()

# 这两个插件使用 QtCore/QtGui 的跨平台能力（QStorageInfo / QStandardPaths / QDesktopServices），
# 不再在源码里按平台分支调用 Win32/POSIX API。
foreach(_qt_plugin IN ITEMS volumes common-places)
    target_link_libraries(${_qt_plugin} PRIVATE Qt6::Core Qt6::Gui)
endforeach()
