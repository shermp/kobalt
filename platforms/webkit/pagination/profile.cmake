cmake_minimum_required(VERSION 3.22)
get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
if(NOT ARCH MATCHES "^(native|arm|target)$" OR NOT LABEL MATCHES "^[a-z0-9-]+$")
    message(FATAL_ERROR "Pass -DARCH=native|arm|target and a fresh -DLABEL=name")
endif()
include("${root}/platforms/load-lock.cmake")
kobalt_lock_evaluation("${root}")
kobalt_wait_for_builds("${root}")
find_program(engine NAMES podman docker REQUIRED)
set(cpus "$ENV{KOBALT_PERF_CPUS}")
if(NOT cpus)
    set(cpus "0-3")
endif()
if(ARCH STREQUAL "target")
    if(NOT CONTAINER MATCHES "^[a-zA-Z0-9_-]+$" OR NOT STAGE MATCHES "^/mnt/onboard/[a-zA-Z0-9/_.-]+$")
        message(FATAL_ERROR "Pass the owned running CONTAINER and its absolute STAGE")
    endif()
    execute_process(COMMAND "${engine}" exec "${CONTAINER}" stat -c "%u:%g" "${STAGE}"
        OUTPUT_VARIABLE owner OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    if(NOT owner MATCHES "^[0-9]+:[0-9]+$")
        message(FATAL_ERROR "Cannot determine payload ownership")
    endif()
    execute_process(COMMAND "${engine}" exec --user "${owner}"
        -e KOBALT_WPE_PROBE_TRANSITIONS -e PAG3_PERFORMANCE_TRIALS -e PAG3_PERFORMANCE_LAYOUTS
        -e PAG3_PERFORMANCE_FIXTURES -e PAG3_PERFORMANCE_VARIANTS -e PAG3_PERFORMANCE_PROBE
        "${CONTAINER}" taskset -c "${cpus}" sh "${STAGE}/run-performance.sh" "${STAGE}" "${STAGE}/${LABEL}"
        WORKING_DIRECTORY "${root}" RESULT_VARIABLE status)
else()
    execute_process(COMMAND "${engine}" run --rm --pull=never --network=none --userns=keep-id
        -v "${root}:/work:rw"
        -v "${root}/build/pag3/runtime/native/install:/dependency-cache/webkit-m0-native-b0ff50682b8215ee178a74943bdaf2648bdd9bd85d646406ee712343fb6b83ec/install:ro"
        -v /usr/bin/qemu-arm:/opt/pag3-qemu:ro -e PAG3_QEMU=/opt/pag3-qemu
        -e "KOBALT_PERF_CPUS=${cpus}" -e PAG3_PROFILE_FIXTURES -e PAG3_PROFILE_TRIALS
        -e PAG3_PROFILE_MODES -e PAG3_PROFILE_VARIANTS -e PAG3_PROFILE_SCENARIO -e PAG3_PROFILE_PROBE
        -e KOBALT_WPE_PROBE_TRANSITIONS -e PAG3_RENDERER_ROOT -e FONTCONFIG_FILE -e PAG3_PROFILE_NATIVE_PREFIX -e PAG3_PROFILE_STAGE -e PAG3_PROFILE_FIXTURE_ROOT
        -e KOBALT_WPE_SPREAD_PAGES -e KOBALT_WPE_SPREAD_GAP
        -e KOBALT_WPE_PROBE_COLUMNS -e KOBALT_WPE_PROBE_GAP
        -e KOBALT_WPE_PROBE_LANDSCAPE -e KOBALT_WPE_PROBE_LAYOUT_SEQUENCE -e PAG3_ARM_BUNDLE -e KOBALT_WPE_SKIP_ZERO_GAP_FILL -w /work 662599b1c68c
        taskset -c "${cpus}" bash platforms/webkit/pagination/run-profiling.sh "${LABEL}" "${ARCH}"
        WORKING_DIRECTORY "${root}" RESULT_VARIABLE status)
endif()
if(NOT status STREQUAL "0")
    message(FATAL_ERROR "Profiling failed: ${status}")
endif()
