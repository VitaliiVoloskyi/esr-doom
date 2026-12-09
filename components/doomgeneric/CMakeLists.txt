# doomgeneric engine (GPL v2+), https://github.com/ozkl/doomgeneric
# Local changes are marked "esr-doom" in the sources; see ../../PATCHES.md.
file(GLOB engine_srcs ${CMAKE_CURRENT_LIST_DIR}/src/*.c)

idf_component_register(
    SRCS ${engine_srcs}
    INCLUDE_DIRS src
    LDFRAGMENTS linker.lf
    REQUIRES fatfs esr
)

target_compile_definitions(${COMPONENT_LIB} PUBLIC
    CMAP256 DOOMGENERIC_RESX=320 DOOMGENERIC_RESY=200
    DG_MEMORY_WAD DG_FAST_VIDEOBUFFER DG_CONFIG_DIR="/data/" NORMALUNIX
    DG_ESR_RENDER)
# Upstream code: build it fast, don't turn its old-style warnings into errors.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -w)
