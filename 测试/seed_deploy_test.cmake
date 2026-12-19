# 平台默认 Filter.json 部署/迁移回归。
# 只搭最小种子目录（Config 三份 Filter），不复制 skin/languages，避免测试变重。
# 覆盖：缺文件 → 平台种子；Windows 种子 → 迁移；用户改过 → 保持；macOS 平台同理。
cmake_minimum_required(VERSION 3.21)

foreach(_req SEED_ROOT WORK_ROOT DEPLOY_SCRIPT)
    if(NOT DEFINED ${_req})
        message(FATAL_ERROR "seed_deploy_test: 缺少 ${_req}")
    endif()
endforeach()

set(_seed "${WORK_ROOT}/seed")
set(_dest "${WORK_ROOT}/dest")
file(REMOVE_RECURSE "${WORK_ROOT}")
file(MAKE_DIRECTORY "${_seed}/Config" "${_dest}/Config")

foreach(_name Filter.json Filter.linux.json Filter.macos.json)
    if(NOT EXISTS "${SEED_ROOT}/Config/${_name}")
        message(FATAL_ERROR "seed_deploy_test: 缺种子 ${SEED_ROOT}/Config/${_name}")
    endif()
    file(COPY_FILE "${SEED_ROOT}/Config/${_name}" "${_seed}/Config/${_name}")
endforeach()
file(SHA256 "${_seed}/Config/Filter.linux.json" _linux_hash)
file(SHA256 "${_seed}/Config/Filter.macos.json" _macos_hash)

function(_deploy _platform)
    execute_process(
        COMMAND "${CMAKE_COMMAND}"
            "-DSEED_ROOT=${_seed}"
            "-DDEST_DIR=${_dest}"
            "-DPLATFORM=${_platform}"
            ${ARGN}
            -P "${DEPLOY_SCRIPT}"
        RESULT_VARIABLE _rc
        OUTPUT_VARIABLE _out
        ERROR_VARIABLE _err)
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "seed_deploy_test: ${_platform} 部署失败 rc=${_rc}\n${_out}\n${_err}")
    endif()
endfunction()

# 1) 目标缺 Filter.json：应落 Linux 平台种子，平台种子文件本身不能单独落盘。
_deploy(Linux)
if(NOT EXISTS "${_dest}/Config/Filter.json")
    message(FATAL_ERROR "seed_deploy_test: Linux 缺文件场景没有生成 Filter.json")
endif()
file(SHA256 "${_dest}/Config/Filter.json" _actual)
if(NOT "${_actual}" STREQUAL "${_linux_hash}")
    message(FATAL_ERROR "seed_deploy_test: Linux 缺文件场景没有采用 Filter.linux.json")
endif()
if(EXISTS "${_dest}/Config/Filter.linux.json")
    message(FATAL_ERROR "seed_deploy_test: 平台种子文件不应以原名落盘")
endif()

# 2) 目标仍是 Windows 种子：应一次性迁移到 Linux 平台种子。
file(COPY_FILE "${_seed}/Config/Filter.json" "${_dest}/Config/Filter.json")
_deploy(Linux)
file(SHA256 "${_dest}/Config/Filter.json" _actual)
if(NOT "${_actual}" STREQUAL "${_linux_hash}")
    message(FATAL_ERROR "seed_deploy_test: Windows 种子没有迁移到 Linux 默认")
endif()

# 3) 用户改过的 Filter.json：不能覆盖。
file(WRITE "${_dest}/Config/Filter.json" "user-custom-filter\n")
_deploy(Linux)
file(READ "${_dest}/Config/Filter.json" _actual_text)
if(NOT "${_actual_text}" STREQUAL "user-custom-filter\n")
    message(FATAL_ERROR "seed_deploy_test: 用户自定义 Filter.json 被覆盖")
endif()

# 4) macOS 选择：缺文件时应落 Filter.macos.json。
file(REMOVE "${_dest}/Config/Filter.json")
_deploy(Darwin)
file(SHA256 "${_dest}/Config/Filter.json" _actual)
if(NOT "${_actual}" STREQUAL "${_macos_hash}")
    message(FATAL_ERROR "seed_deploy_test: macOS 缺文件场景没有采用 Filter.macos.json")
endif()

# 5) 旧平台种子用 MD5 记录：应能识别并迁移（旧表里 SHA-256 与 MD5 混存）。
file(WRITE "${_dest}/Config/Filter.json" "legacy-platform-filter\n")
file(MD5 "${_dest}/Config/Filter.json" _legacy_md5)
_deploy(Linux "-DXJS_LEGACY_FILTER_HASHES=${_legacy_md5}")
file(SHA256 "${_dest}/Config/Filter.json" _actual)
if(NOT "${_actual}" STREQUAL "${_linux_hash}")
    message(FATAL_ERROR "seed_deploy_test: MD5 记录的旧平台种子没有迁移")
endif()

# 6) 平台种子缺失：必须构建失败，不能静默落 Windows Filter.json。
set(_seed_missing "${WORK_ROOT}/seed-missing")
set(_dest_missing "${WORK_ROOT}/dest-missing")
file(MAKE_DIRECTORY "${_seed_missing}/Config" "${_dest_missing}/Config")
file(COPY_FILE "${_seed}/Config/Filter.json" "${_seed_missing}/Config/Filter.json")
file(COPY_FILE "${_seed}/Config/Filter.macos.json" "${_seed_missing}/Config/Filter.macos.json")
execute_process(
    COMMAND "${CMAKE_COMMAND}"
        "-DSEED_ROOT=${_seed_missing}"
        "-DDEST_DIR=${_dest_missing}"
        "-DPLATFORM=Linux"
        -P "${DEPLOY_SCRIPT}"
    RESULT_VARIABLE _rc
    OUTPUT_VARIABLE _out
    ERROR_VARIABLE _err)
if(_rc EQUAL 0)
    message(FATAL_ERROR "seed_deploy_test: 缺 Filter.linux.json 时部署不应成功")
endif()
if(EXISTS "${_dest_missing}/Config/Filter.json")
    message(FATAL_ERROR "seed_deploy_test: 缺平台种子时不应落 Windows Filter.json")
endif()

message(STATUS "seed_deploy_test: OK")
