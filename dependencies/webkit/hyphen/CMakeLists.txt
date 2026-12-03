cmake_minimum_required(VERSION 3.25)
project(kobalt_webkit_hyphen LANGUAGES C)
include(FetchContent)
FetchContent_Declare(hyphen
    URL "${KOBALT_HYPHEN_ARCHIVE}" URL_HASH "SHA256=${KOBALT_HYPHEN_SHA256}"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_DIR "${KOBALT_HYPHEN_ENTRY}/sources/hyphen"
    SOURCE_SUBDIR kobalt-no-project)
FetchContent_MakeAvailable(hyphen)
add_library(hyphen STATIC "${hyphen_SOURCE_DIR}/hyphen.c" "${hyphen_SOURCE_DIR}/hnjalloc.c")
set_target_properties(hyphen PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(hyphen PUBLIC "${hyphen_SOURCE_DIR}")
set(prefix "${KOBALT_HYPHEN_ENTRY}/install")
install(TARGETS hyphen ARCHIVE DESTINATION "${prefix}/lib")
install(FILES "${hyphen_SOURCE_DIR}/hyphen.h" DESTINATION "${prefix}/include")
install(FILES "${hyphen_SOURCE_DIR}/hyph_en_US.dic" DESTINATION "${prefix}/share/hyphen")
install(FILES "${hyphen_SOURCE_DIR}/COPYING.LGPL" "${hyphen_SOURCE_DIR}/COPYING.MPL"
    "${hyphen_SOURCE_DIR}/README_hyph_en_US.txt" "${hyphen_SOURCE_DIR}/ushyphmax.tex"
    DESTINATION "${prefix}/share/licenses/hyphen")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/hyphen.pc"
    "prefix=${prefix}\nlibdir=\${prefix}/lib\nincludedir=\${prefix}/include\n\nName: hyphen\nDescription: Hyphenation library\nVersion: 2.8.10\nLibs: -L\${libdir} -lhyphen\nCflags: -I\${includedir}\n")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/hyphen.pc" DESTINATION "${prefix}/lib/pkgconfig")
add_custom_target(stage-hyphen ALL
    COMMAND "${CMAKE_COMMAND}" --install "${CMAKE_CURRENT_BINARY_DIR}" DEPENDS hyphen)
