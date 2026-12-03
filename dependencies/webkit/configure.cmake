cmake_minimum_required(VERSION 3.25)

if(NOT KOBALT_WEBKIT_TARGET MATCHES "^(native|fw4)$")
    message(FATAL_ERROR "Use configure-native.cmake or configure-fw4.cmake")
endif()

if(NOT KOBALT_WEBKIT_BUILD_IMAGE)
    message(FATAL_ERROR "Pass the pinned tools image in KOBALT_WEBKIT_BUILD_IMAGE")
endif()
if(KOBALT_WEBKIT_SCREEN_PAGE_MARGINS_EXPERIMENT)
    message(FATAL_ERROR "Screen @page proof is excluded from production WebKit builds")
endif()

get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
include("${root}/dependencies/cache.cmake")
kobalt_dependency_cache_root("${root}" "$ENV{KOBALT_DEPENDENCY_CACHE}" cache)
if(NOT DEFINED KOBALT_WEBKIT_OPTIMIZATION)
    if(KOBALT_WEBKIT_TARGET STREQUAL "fw4" AND KOBALT_WEBKIT_MINIMAL)
        set(KOBALT_WEBKIT_OPTIMIZATION 2)
    else()
        set(KOBALT_WEBKIT_OPTIMIZATION 1)
    endif()
endif()
if(NOT KOBALT_WEBKIT_OPTIMIZATION MATCHES "^[123]$")
    message(FATAL_ERROR "KOBALT_WEBKIT_OPTIMIZATION must be 1, 2 or 3")
endif()
set(release_flags "-O${KOBALT_WEBKIT_OPTIMIZATION} -DNDEBUG")
if(NOT IS_ABSOLUTE "${KOBALT_WEBKIT_OUTPUT}")
    message(FATAL_ERROR "Pass an absolute KOBALT_WEBKIT_OUTPUT")
endif()
if(KOBALT_WEBKIT_TARGET STREQUAL "fw4")
    if(NOT IS_ABSOLUTE "${KOBALT_WEBKIT_TOOLCHAIN}" OR
       NOT EXISTS "${KOBALT_WEBKIT_TOOLCHAIN}/bin/arm-kobov4-linux-gnueabihf-g++")
        message(FATAL_ERROR "Pass the verified arm-kobov4-linux-gnueabihf toolchain directory")
    endif()
    if(NOT KOBALT_WEBKIT_PREFIXES)
        message(FATAL_ERROR "Pass installed FW4 dependencies in KOBALT_WEBKIT_PREFIXES")
    endif()
endif()
set(hyphen_output "${KOBALT_WEBKIT_OUTPUT}/hyphen-${KOBALT_WEBKIT_TARGET}.txt")
execute_process(COMMAND "${CMAKE_COMMAND}"
    "-DKOBALT_WEBKIT_TARGET=${KOBALT_WEBKIT_TARGET}"
    "-DKOBALT_WEBKIT_BUILD_IMAGE=${KOBALT_WEBKIT_BUILD_IMAGE}"
    "-DKOBALT_WEBKIT_TOOLCHAIN=${KOBALT_WEBKIT_TOOLCHAIN}"
    "-DKOBALT_WEBKIT_HYPHEN_ARCHIVE=${KOBALT_WEBKIT_HYPHEN_ARCHIVE}"
    "-DKOBALT_WEBKIT_OUTPUT_FILE=${hyphen_output}"
    -P "${CMAKE_CURRENT_LIST_DIR}/build-hyphen.cmake" COMMAND_ERROR_IS_FATAL ANY)
file(STRINGS "${hyphen_output}" hyphen_entry LIMIT_COUNT 1)
list(APPEND KOBALT_WEBKIT_PREFIXES "${hyphen_entry}/install")
foreach(prefix IN LISTS KOBALT_WEBKIT_PREFIXES)
    if(NOT IS_ABSOLUTE "${prefix}" OR NOT IS_DIRECTORY "${prefix}/lib/pkgconfig")
        message(FATAL_ERROR "Missing dependency prefix: ${prefix}")
    endif()
    list(APPEND pkg_config_paths "${prefix}/lib/pkgconfig")
endforeach()
list(JOIN pkg_config_paths ":" pkg_config_path)
file(READ "${CMAKE_CURRENT_LIST_DIR}/sources.json" sources)
string(JSON url GET "${sources}" wpewebkit url)
string(JSON hash GET "${sources}" wpewebkit sha256)
kobalt_dependency_archive("${cache}/downloads" wpewebkit "${url}" "${hash}" archive)

find_program(patch NAMES patch REQUIRED)
find_program(glib_compile_resources NAMES glib-compile-resources REQUIRED)
find_program(pkg_config NAMES pkg-config REQUIRED)
set(recipe "${CMAKE_CURRENT_LIST_DIR}")
set(identity "${hash};${KOBALT_WEBKIT_TARGET};${KOBALT_WEBKIT_TOOLCHAIN};${KOBALT_WEBKIT_PREFIXES};${KOBALT_WEBKIT_BUILD_IMAGE};${CMAKE_VERSION};${release_flags}")
# CMake also initializes the language flags from these environment values.
foreach(flags CC CXX CFLAGS CXXFLAGS)
    if(NOT "$ENV{${flags}}" STREQUAL "")
        string(APPEND identity ";${flags}=$ENV{${flags}}")
    endif()
endforeach()
set(minimal_options)
if(KOBALT_WEBKIT_TARGET STREQUAL "fw4" AND KOBALT_WEBKIT_MINIMAL)
    set(minimal_options
        -DENABLE_BUBBLEWRAP_SANDBOX=OFF
        -DENABLE_JIT=OFF -DENABLE_DFG_JIT=OFF -DENABLE_FTL_JIT=OFF
        -DENABLE_WEBASSEMBLY=OFF -DENABLE_C_LOOP=ON
        -DENABLE_SAMPLING_PROFILER=OFF)
    string(APPEND identity ";${minimal_options}")
endif()
# Both targets own exactly the same pagination behavior. Proof/profiling patches
# are intentionally absent, including the screen @page margin experiment.
set(patches lazy-wpe-egl no-libdrm-snapshot release-exec-path)
if(KOBALT_WEBKIT_TARGET STREQUAL "fw4")
    list(APPEND patches static-glib-exports pal-crypto-dependencies
        bubblewrap-memfd-fw4 xdgmime-private-symbols)
endif()
list(APPEND patches wpe-pagination-api wpe-pagination-invalidation-experiment
    wpe-pagination-background skia-installed-font-variations hyphenation-dictionary-path)
set(patch_inputs)
foreach(name IN LISTS patches)
    list(APPEND patch_inputs "patches/${name}.patch")
endforeach()
foreach(input configure.cmake fw4-toolchain.cmake headless-options.cmake ${patch_inputs} ../apply-patches.cmake)
    file(SHA256 "${recipe}/${input}" input_hash)
    string(APPEND identity ";${input_hash}")
endforeach()
string(SHA256 key "${identity}")
set(output "${KOBALT_WEBKIT_OUTPUT}/${key}")
file(MAKE_DIRECTORY "${output}")
file(LOCK "${output}/configure.lock" GUARD PROCESS)
if(NOT EXISTS "${output}/source-ready")
    file(REMOVE_RECURSE "${output}/wpewebkit-2.54.2")
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${output}")
    file(WRITE "${output}/patches.txt" "")
    foreach(name IN LISTS patches)
        file(APPEND "${output}/patches.txt" "${recipe}/patches/${name}.patch\n")
    endforeach()
    execute_process(COMMAND "${CMAKE_COMMAND}"
        "-DSOURCE=${output}/wpewebkit-2.54.2" "-DPATCH_EXECUTABLE=${patch}"
        "-DPATCH_LIST=${output}/patches.txt" -P "${root}/dependencies/apply-patches.cmake"
        COMMAND_ERROR_IS_FATAL ANY)
    file(TOUCH "${output}/source-ready")
endif()

file(WRITE "${output}/patches.sha256" "")
foreach(name IN LISTS patches)
    file(SHA256 "${recipe}/patches/${name}.patch" patch_hash)
    file(APPEND "${output}/patches.sha256" "${patch_hash}  ${name}.patch\n")
endforeach()
file(WRITE "${output}/build-identity.txt"
    "key=${key}\ntarget=${KOBALT_WEBKIT_TARGET}\nsource=${hash}\nimage=${KOBALT_WEBKIT_BUILD_IMAGE}\nrelease_flags=${release_flags}\nhyphen=${hyphen_entry}\n")

set(target_options)
if(KOBALT_WEBKIT_TARGET STREQUAL "fw4")
    set(ENV{PKG_CONFIG_PATH} "")
    set(ENV{PKG_CONFIG_LIBDIR} "${pkg_config_path}")
    unset(ENV{PKG_CONFIG_SYSROOT_DIR})
    # WPE Find modules select archives but omit some private pkg-config libraries.
    execute_process(COMMAND "${pkg_config}" --libs --static
        gio-unix-2.0 gmodule-2.0 libsoup-3.0 fontconfig freetype2 harfbuzz-icu
        OUTPUT_VARIABLE static_libraries OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    # WebKit probes for -latomic and later links it by name. Put only the
    # verified toolchain archive in this search directory so it wins over the DSO.
    execute_process(COMMAND "${KOBALT_WEBKIT_TOOLCHAIN}/bin/arm-kobov4-linux-gnueabihf-g++"
        -print-file-name=libatomic.a OUTPUT_VARIABLE atomic_archive
        OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    if(NOT IS_ABSOLUTE "${atomic_archive}" OR NOT EXISTS "${atomic_archive}")
        message(FATAL_ERROR "The FW4 toolchain must provide a static libatomic archive")
    endif()
    set(static_compiler_lib "${output}/compiler-lib")
    file(MAKE_DIRECTORY "${static_compiler_lib}")
    file(CREATE_LINK "${atomic_archive}" "${static_compiler_lib}/libatomic.a" SYMBOLIC)
    set(compiler_link_flags "-static-libstdc++ -static-libgcc -L${static_compiler_lib}")
    string(REPLACE ";" "\\;" target_prefixes "${KOBALT_WEBKIT_PREFIXES}")
    list(APPEND target_options
        "-DCMAKE_TOOLCHAIN_FILE=${recipe}/fw4-toolchain.cmake"
        "-DKOBALT_WEBKIT_TOOLCHAIN=${KOBALT_WEBKIT_TOOLCHAIN}"
        "-DKOBALT_WEBKIT_PREFIX=${target_prefixes}"
        "-DCMAKE_CXX_STANDARD_LIBRARIES=-Wl,--start-group ${static_libraries} -Wl,--end-group"
        "-DCMAKE_SHARED_LINKER_FLAGS=${compiler_link_flags}"
        "-DCMAKE_MODULE_LINKER_FLAGS=${compiler_link_flags}"
        "-DCMAKE_EXE_LINKER_FLAGS=${compiler_link_flags}")
elseif(KOBALT_WEBKIT_PREFIXES)
    set(ENV{PKG_CONFIG_PATH} "${pkg_config_path}")
endif()
message(STATUS "${KOBALT_WEBKIT_TARGET} WPE configure output: ${output}")
execute_process(COMMAND "${CMAKE_COMMAND}" -G Ninja
    -S "${output}/wpewebkit-2.54.2" -B "${output}/build"
    -C "${recipe}/headless-options.cmake"
    "-DCMAKE_PREFIX_PATH=${KOBALT_WEBKIT_PREFIXES}"
    "-DCMAKE_INSTALL_PREFIX=${output}/install"
    "-DGLIB_COMPILE_RESOURCES_EXECUTABLE=${glib_compile_resources}"
    "-DCMAKE_C_FLAGS_RELEASE=${release_flags}"
    "-DCMAKE_CXX_FLAGS_RELEASE=${release_flags}"
    -DBWRAP_EXECUTABLE=/usr/bin/bwrap -DDBUS_PROXY_EXECUTABLE=/usr/bin/xdg-dbus-proxy
    ${target_options} ${minimal_options}
    COMMAND_ERROR_IS_FATAL ANY)
