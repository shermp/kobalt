cmake_minimum_required(VERSION 3.22)
get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
if(NOT ARCH MATCHES "^(native|arm)$" OR NOT LABEL MATCHES "^[a-z0-9-]+$")
    message(FATAL_ERROR "Pass -DARCH=native|arm and a fresh -DLABEL=name")
endif()
include("${root}/platforms/load-lock.cmake")
kobalt_lock_evaluation("${root}")
kobalt_wait_for_builds("${root}")
find_program(engine NAMES podman docker REQUIRED)
set(cpus "$ENV{KOBALT_PERF_CPUS}")
if(NOT cpus)
    set(cpus "0-3")
endif()
execute_process(COMMAND "${engine}" run --rm --pull=never --network=none --userns=keep-id
    -v "${root}:/work:rw"
    -v "${root}/build/pag3/runtime/native/install:/dependency-cache/webkit-m0-native-b0ff50682b8215ee178a74943bdaf2648bdd9bd85d646406ee712343fb6b83ec/install:ro"
    -v /usr/bin/qemu-arm:/opt/pag3-qemu:ro -e PAG3_QEMU=/opt/pag3-qemu
    -e "KOBALT_PERF_CPUS=${cpus}" -e PAG3_PROFILE_FIXTURES -e PAG3_PROFILE_TRIALS
    -e PAG3_PROFILE_MODES -e PAG3_PROFILE_VARIANTS -e PAG3_PROFILE_SCENARIO
    -e PAG3_PROFILE_NATIVE_PREFIX -e PAG3_ARM_BUNDLE -e KOBALT_WPE_SKIP_ZERO_GAP_FILL -w /work 662599b1c68c
    taskset -c "${cpus}" bash platforms/webkit/pagination/run-profiling.sh "${LABEL}" "${ARCH}"
    WORKING_DIRECTORY "${root}" RESULT_VARIABLE status)
if(NOT status STREQUAL "0")
    message(FATAL_ERROR "Profiling failed: ${status}")
endif()
