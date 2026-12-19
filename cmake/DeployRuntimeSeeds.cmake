# 把随包种子资源（skin / languages / Config）补到运行目录。
# skin/languages 是产品资产，每次构建保持与种子一致；
# Config 同时承载用户词典/设置，只在目标文件缺失时补，绝不覆盖用户改动。
# Filter.json 按平台取默认（Filter.<linux|macos>.json），旧安装若仍是
# Windows 种子或上一版平台种子原样则迁移一次；用户改过的内容不覆盖。用法：
#   cmake -DSEED_ROOT=<资源目录> -DDEST_DIR=<可执行同目录> [-DPLATFORM=Linux|Darwin] -P DeployRuntimeSeeds.cmake

if(NOT DEFINED SEED_ROOT OR NOT DEFINED DEST_DIR)
    message(FATAL_ERROR "DeployRuntimeSeeds: 需要 -DSEED_ROOT=<dir> -DDEST_DIR=<dir>")
endif()
if(NOT IS_DIRECTORY "${SEED_ROOT}")
    message(FATAL_ERROR "DeployRuntimeSeeds: 种子资源目录不存在: ${SEED_ROOT}")
endif()

set(_filter_platform "")
if(DEFINED PLATFORM)
    if(PLATFORM STREQUAL "Linux")
        set(_filter_platform "linux")
    elseif(PLATFORM STREQUAL "Darwin" OR PLATFORM STREQUAL "macOS")
        set(_filter_platform "macos")
    endif()
endif()

# 上一版平台种子（“快捷方式”仍为 LNK）的哈希：只用于一次性迁移到新默认，
# 用户编辑过的 Filter.json 哈希不在此列，保持原样。平台默认种子再改时，
# 把上一版哈希追加到对应平台列表。
set(_legacy_platform_filter_hashes "")
if(DEFINED XJS_LEGACY_FILTER_HASHES)
    # 回归测试注入已知旧种子哈希；正常运行不传，走下面的平台默认表。
    set(_legacy_platform_filter_hashes ${XJS_LEGACY_FILTER_HASHES})
elseif(_filter_platform STREQUAL "linux")
    list(APPEND _legacy_platform_filter_hashes
        "7540b69ef8a4b472f2b595675b1155ffa227d33d399e3ac6836b0684c91de9c0"
        "d3c8bceb97becc61ac2baf004fa016e1")
elseif(_filter_platform STREQUAL "macos")
    list(APPEND _legacy_platform_filter_hashes
        "166482f31679a49c3d977c44bf93ecacfb4e993627dbcc276370299f8a125577")
endif()

foreach(seed_name IN ITEMS skin languages Config)
    set(src_dir "${SEED_ROOT}/${seed_name}")
    if(NOT IS_DIRECTORY "${src_dir}")
        continue()
    endif()
    file(GLOB_RECURSE seed_files RELATIVE "${src_dir}" "${src_dir}/*")
    foreach(rel IN LISTS seed_files)
        set(src "${src_dir}/${rel}")
        if(IS_DIRECTORY "${src}")
            continue()
        endif()
        # 平台默认分类文件本身不直接落盘，按 Filter.json 的名字部署。
        if(seed_name STREQUAL "Config" AND rel MATCHES "^Filter\\.(linux|macos)\\.json$")
            continue()
        endif()
        if(seed_name STREQUAL "Config" AND rel STREQUAL "Filter.json" AND _filter_platform)
            set(src "${src_dir}/Filter.${_filter_platform}.json")
            # 平台默认种子缺失时不能静默落 Windows Filter.json：那会把 EXE/BAT/MSI
            # 带进 Linux/macOS 默认分类，是用户可见的错误配置。直接让构建失败。
            if(NOT EXISTS "${src}")
                message(FATAL_ERROR "DeployRuntimeSeeds: 缺少平台默认筛选配置 ${src}")
            endif()
        endif()
        set(dst "${DEST_DIR}/${seed_name}/${rel}")
        if(seed_name STREQUAL "Config" AND EXISTS "${dst}")
            # 旧安装迁移：目标仍是 Windows 种子或上一版平台种子原样才替换，
            # 用户保存过/改过的 Filter.json 保持原样。
            if(NOT rel STREQUAL "Filter.json" OR NOT _filter_platform)
                continue()
            endif()
            file(SHA256 "${dst}" _dst_hash)
            file(MD5 "${dst}" _dst_hash_md5)
            file(SHA256 "${src_dir}/Filter.json" _win_hash)
            list(FIND _legacy_platform_filter_hashes "${_dst_hash}" _legacy_idx)
            # 上一版种子列表里同时收过 SHA-256 与 MD5（早期记录方式不一致），
            # 两种都要认；用户改过的内容不在列表里，仍保持原样。
            if(_legacy_idx LESS 0)
                list(FIND _legacy_platform_filter_hashes "${_dst_hash_md5}" _legacy_idx)
            endif()
            set(_is_legacy_seed FALSE)
            if(_dst_hash STREQUAL _win_hash OR _legacy_idx GREATER -1)
                set(_is_legacy_seed TRUE)
            endif()
            if(NOT _is_legacy_seed)
                continue()
            endif()
        endif()
        get_filename_component(dst_dir "${dst}" DIRECTORY)
        file(MAKE_DIRECTORY "${dst_dir}")
        file(COPY_FILE "${src}" "${dst}" ONLY_IF_DIFFERENT)
    endforeach()
endforeach()
