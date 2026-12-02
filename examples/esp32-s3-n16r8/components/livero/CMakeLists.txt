# Wraps the livero repository as an ESP-IDF component without copying its sources.
# The repo keeps its own CMakeLists.txt for Linux/macOS; this file is only for ESP-IDF.

# Repo root, relative to this file: examples/esp32-s3-n16r8/components/livero -> ../../../..
# Override with: idf.py -DLIVERO_DIR=/path/to/livero build
if(NOT DEFINED LIVERO_DIR)
    get_filename_component(LIVERO_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
endif()

# Every C file under src/, minus the SIMD kernels: the ESP32-S3 is Xtensa,
# so neither the x86 SSE2 nor the ARM NEON files can compile here.
file(GLOB_RECURSE LIVERO_SRCS "${LIVERO_DIR}/src/*.c")
list(FILTER LIVERO_SRCS EXCLUDE REGEX ".*(/|_)(sse2|neon)\\.c$")

idf_component_register(
    SRCS ${LIVERO_SRCS}
    # include/ holds the public headers; src/ is needed because internal
    # headers are included as "helper/helper.h", "struct/row.h", and so on.
    INCLUDE_DIRS "${LIVERO_DIR}/include"
    PRIV_INCLUDE_DIRS "${LIVERO_DIR}/src"
)
