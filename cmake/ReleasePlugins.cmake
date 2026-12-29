# 发布包插件白名单（三平台统一，2026-12-29 用户口径）。
# 发布包 plugins/ 允许自带这 8 个插件：批量重命名 / LUA 图表 / 文件类型统计 / AI 助手 /
# 媒体预览 / 常用位置 / 磁盘卷 / 快捷条件。
# 其余插件一律不准打包进发布包，用户需要时由插件商城在线安装。
set(XJS_RELEASE_PLUGIN_IDS
    batch-rename
    lua-chart
    type-stats
    ai-assistant
    media-preview
    common-places
    volumes
    quick-filters)

# 用法（stage 打包/压缩前瘦身 + 校验；VERIFY_ONLY=ON 时只校验不改文件）：
#   cmake -DSTAGE=<stage 根目录> -P cmake/ReleasePlugins.cmake
#   cmake -DSTAGE=<stage 根目录> -DVERIFY_ONLY=ON -P cmake/ReleasePlugins.cmake
# macOS 的 plugins 在 .app 内，用 PLUGINS_SUBDIR 指向它：
#   cmake -DSTAGE=<stage 根目录> -DPLUGINS_SUBDIR=snailqt.app/Contents/MacOS/plugins -P cmake/ReleasePlugins.cmake
# 也可直接传 PLUGINS_DIR=<plugins 目录>（优先于 STAGE + PLUGINS_SUBDIR）。

if(NOT DEFINED STAGE AND NOT DEFINED PLUGINS_DIR)
    message(FATAL_ERROR "ReleasePlugins: 需要 -DSTAGE=<stage 根目录> 或 -DPLUGINS_DIR=<plugins 目录>")
endif()
if(NOT DEFINED PLUGINS_SUBDIR OR PLUGINS_SUBDIR STREQUAL "")
    set(PLUGINS_SUBDIR "plugins")
endif()
if(NOT DEFINED PLUGINS_DIR)
    set(PLUGINS_DIR "${STAGE}/${PLUGINS_SUBDIR}")
endif()
if(NOT IS_DIRECTORY "${PLUGINS_DIR}")
    message(FATAL_ERROR "ReleasePlugins: 插件目录不存在: ${PLUGINS_DIR}")
endif()

set(_removed "")
set(_kept "")
file(GLOB _children LIST_DIRECTORIES true "${PLUGINS_DIR}/*")
foreach(_dir IN LISTS _children)
    if(NOT IS_DIRECTORY "${_dir}")
        continue()
    endif()
    get_filename_component(_name "${_dir}" NAME)
    list(FIND XJS_RELEASE_PLUGIN_IDS "${_name}" _idx)
    if(_idx LESS 0)
        if(NOT VERIFY_ONLY)
            file(REMOVE_RECURSE "${_dir}")
        endif()
        list(APPEND _removed "${_name}")
        continue()
    endif()
    # 插件运行期数据（启用表/脚本数据/WebView 缓存）不进发布包。
    foreach(_runtime IN ITEMS data webview2-data)
        if(EXISTS "${_dir}/${_runtime}")
            if(VERIFY_ONLY)
                message(FATAL_ERROR "ReleasePlugins: 插件目录残留运行期数据: ${_dir}/${_runtime}")
            endif()
            file(REMOVE_RECURSE "${_dir}/${_runtime}")
        endif()
    endforeach()
    list(APPEND _kept "${_name}")
endforeach()

list(SORT _kept)
list(SORT _removed)
if(VERIFY_ONLY)
    if(_removed)
        message(FATAL_ERROR "ReleasePlugins: 发布包含非白名单插件: ${_removed}")
    endif()
    message(STATUS "ReleasePlugins: 校验通过，插件: ${_kept}")
else()
    message(STATUS "ReleasePlugins: 保留插件: ${_kept}")
    if(_removed)
        message(STATUS "ReleasePlugins: 已剔除非白名单插件: ${_removed}")
    endif()
endif()